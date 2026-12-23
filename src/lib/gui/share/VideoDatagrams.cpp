// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "VideoDatagrams.h"
#include <QtEndian>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <memory>

namespace {
constexpr int block = 1152, group = 8, header = 16, tag = 16;

// IV = frame sequence || shard index, never reused with the same session key.
// A retry always uses the reliable TLS channel.
bool protect(const QByteArray &key, QByteArray &packet, bool encrypt)
{
  if (key.size() != 32 || packet.size() < header + tag + 1 || packet.size() > header + tag + block)
    return false;
  std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  auto *p = reinterpret_cast<unsigned char *>(packet.data());
  auto *k = reinterpret_cast<const unsigned char *>(key.constData());
  const int n = int(packet.size()) - header - tag;
  int len = 0;
  if (!ctx || EVP_CipherInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, k, p, encrypt) != 1 ||
      EVP_CipherUpdate(ctx.get(), nullptr, &len, p, header) != 1 ||
      EVP_CipherUpdate(ctx.get(), p + header, &len, p + header, n) != 1 || len != n)
    return false;
  auto *mac = p + header + n;
  if (!encrypt && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, tag, mac) != 1)
    return false;
  if (EVP_CipherFinal_ex(ctx.get(), mac, &len) != 1 || len)
    return false;
  return !encrypt || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, tag, mac) == 1;
}
void accumulate(QByteArray &parity, const QByteArray &frame, int offset)
{
  auto *p = parity.data();
  const int count = qMin(block, int(frame.size()) - offset);
  for (int j = 0; j < count; ++j)
    p[j] ^= frame.at(offset + j);
}
}

QByteArray VideoDatagrams::random(int length)
{
  QByteArray bytes(length, 0);
  return RAND_bytes(reinterpret_cast<unsigned char *>(bytes.data()), length) == 1 ? bytes : QByteArray();
}

QList<QByteArray> VideoDatagrams::split(const QByteArray &key, quint64 id, const QByteArray &frame)
{
  if (frame.isEmpty() || frame.size() > maxSize)
    return {};
  const int count = (int(frame.size()) + block - 1) / block;
  QList<QByteArray> result;
  auto append = [&](int index, const QByteArray &bytes) {
    QByteArray packet(header + bytes.size() + tag, 0);
    qToBigEndian<quint64>(id, packet.data());
    qToBigEndian<quint32>(index, packet.data() + 8);
    qToBigEndian<quint32>(frame.size(), packet.data() + 12);
    memcpy(packet.data() + header, bytes.constData(), bytes.size());
    if (!protect(key, packet, true))
      return false;
    result.append(packet);
    return true;
  };
  for (int i = 0; i < count; i += group) {
    QByteArray parity(block, 0);
    const int end = qMin(count, i + group);
    for (int j = i; j < end; ++j) {
      if (!append(j, frame.mid(j * block, block)))
        return {};
      accumulate(parity, frame, j * block);
    }
    if (end > i + 1 && !append(count + i / group, parity))
      return {};
  }
  return result;
}

QByteArray VideoDatagrams::accept(const QByteArray &key, quint64 expected, const QByteArray &packet)
{
  if (packet.size() <= header + tag || packet.size() > header + tag + block ||
      qFromBigEndian<quint64>(packet.constData()) != expected)
    return {};
  auto bytes = packet;
  if (!protect(key, bytes, false))
    return {};
  const auto size = qFromBigEndian<quint32>(bytes.constData() + 12);
  const auto index = qFromBigEndian<quint32>(bytes.constData() + 8);
  if (!size || size > maxSize || (!m_frame.isEmpty() && m_frame.size() != size))
    return {};
  const int count = (int(size) + block - 1) / block;
  const int groups = (count + group - 1) / group;
  if (index >= unsigned(count + groups))
    return {};
  const int i = int(index);
  const int n = i == count - 1 ? int(size) - i * block : block;
  if (bytes.size() != header + tag + n)
    return {};
  if (m_frame.isEmpty()) {
    m_frame.resize(size);
    m_have.resize(count);
    m_repair.resize(groups);
    m_remaining = count;
  }
  const int g = i >= count ? i - count : i / group;
  if (i >= count) {
    m_repair[g] = bytes.mid(header, block);
  } else if (!m_have.testBit(i)) {
    memcpy(m_frame.data() + i * block, bytes.constData() + header, n);
    m_have.setBit(i);
    --m_remaining;
  }
  if (m_remaining && !m_repair.at(g).isEmpty()) {
    int missing = -1;
    for (int j = g * group; j < qMin(count, (g + 1) * group); ++j) {
      if (!m_have.testBit(j)) {
        if (missing >= 0)
          return {};
        missing = j;
      }
    }
    if (missing >= 0) {
      auto parity = m_repair.at(g);
      for (int j = g * group; j < qMin(count, (g + 1) * group); ++j)
        if (j != missing)
          accumulate(parity, m_frame, j * block);
      memcpy(m_frame.data() + missing * block, parity.constData(), qMin(block, int(size) - missing * block));
      m_have.setBit(missing);
      --m_remaining;
    }
  }
  if (m_remaining)
    return {};
  const auto result = m_frame;
  reset();
  return result;
}
