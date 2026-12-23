// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QByteArray>
#include <QBitArray>
#include <QList>

// One frame in flight per viewer. The TLS session provisions a fresh key
// before any UDP. Each fragment (including repair data) is authenticated.
class VideoDatagrams
{
public:
  static constexpr int maxSize = 256 * 1024;
  static QByteArray random(int length);
  static QList<QByteArray> split(const QByteArray &key, quint64 id, const QByteArray &frame);
  QByteArray accept(const QByteArray &key, quint64 expected, const QByteArray &packet);
  void reset() { *this = {}; }

private:
  QByteArray m_frame;
  QBitArray m_have;
  QList<QByteArray> m_repair;
  int m_remaining = 0;
};
