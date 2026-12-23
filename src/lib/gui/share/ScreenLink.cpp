// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenLink.h"
#include "VideoCodec.h"
#include <QNetworkDatagram>
#include "ShareQuality.h"
#include <QFile>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslKey>
#include <QtEndian>
#include <utility>

namespace {
constexpr int maxFrame = ShareQuality::maxBytes + 1;
const QByteArray videoProtocol("deskconnect-screen/5");
const QByteArray captureProtocol("deskconnect-screen/4");
const QByteArray relativeProtocol("deskconnect-screen/3");
const QByteArray highResolutionProtocol("deskconnect-screen/2");
} // namespace

bool ScreenLink::supportsVideo() const
{
  return m_authenticated && m_socket && m_socket->sslConfiguration().nextNegotiatedProtocol() == videoProtocol;
}

bool ScreenLink::supportsHighResolution() const
{
  return supportsRelativeMouse() || (m_authenticated && m_socket &&
      m_socket->sslConfiguration().nextNegotiatedProtocol() == highResolutionProtocol);
}

bool ScreenLink::supportsRelativeMouse() const
{
  return supportsGameCapture() || (m_authenticated && m_socket &&
      m_socket->sslConfiguration().nextNegotiatedProtocol() == relativeProtocol);
}

bool ScreenLink::supportsGameCapture() const
{
  return supportsVideo() || (m_authenticated && m_socket &&
      m_socket->sslConfiguration().nextNegotiatedProtocol() == captureProtocol);
}

bool ScreenLink::start(const QJsonObject &route, const QString &pem, bool share)
{
  if (active())
    return false;
  const QHostAddress local(route["local"].toString());
  m_remote = QHostAddress(route["ip"].toString());
  m_pin = route["pin"].toString().toLatin1();
  auto lan = [](QHostAddress address) {
    return address.protocol() == QAbstractSocket::IPv4Protocol && !address.isLoopback() &&
           (address.isPrivateUse() || address.isLinkLocal());
  };
  QFile file(pem);
  if (!lan(local) || !lan(m_remote) || m_pin.size() != 64 || !file.open(QIODevice::ReadOnly))
    return false;
  const auto bytes = file.readAll();
  const auto certs = QSslCertificate::fromData(bytes);
  const QSslKey key(bytes, QSsl::Rsa);
  if (key.isNull() || certs.isEmpty())
    return false;
  m_tls = QSslConfiguration::defaultConfiguration();
  // Legacy viewers require the exact View/1 hello and reject unknown messages.
  // Negotiate the larger JPEG bounds without changing that wire format.
  QList<QByteArray> protocols{captureProtocol, relativeProtocol, highResolutionProtocol};
  if (VideoCodec::available() && !qEnvironmentVariableIsSet("DC_SHARE_JPEG"))
    protocols.prepend(videoProtocol);
  m_tls.setAllowedNextProtocols(protocols);
  m_tls.setLocalCertificate(certs.first());
  m_tls.setPrivateKey(key);
  m_tls.setProtocol(QSsl::TlsV1_2OrLater);
  m_tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
  m_share = share;
  m_timeout.setSingleShot(true);
  m_timeout.disconnect(this);
  connect(&m_timeout, &QTimer::timeout, this, [this] {
    if (m_group && !m_peers.isEmpty())
      close();
    else
      fail(tr("屏幕会话超时"));
  });
  if (share) {
    setProxy(QNetworkProxy::NoProxy);
    if (!listen(local, port))
      return false;
    m_timeout.start(60000);
  } else {
    auto *socket = new QSslSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    if (!socket->bind(local, 0)) {
      socket->deleteLater();
      return false;
    }
    attach(socket);
    socket->connectToHostEncrypted(m_remote.toString(), port);
  }
  return true;
}

void ScreenLink::incomingConnection(qintptr fd)
{
  auto *s = new QSslSocket(this);
  if (!s->setSocketDescriptor(fd) || m_socket || !isListening() || (!m_group && s->peerAddress() != m_remote)) {
    s->abort();
    s->deleteLater();
    return;
  }
  if (m_group) {
    acceptViewer(s);
    return;
  }
  close();
  attach(s);
  s->startServerEncryption();
}

bool ScreenLink::matches() const
{
  if (!m_socket || m_socket->peerAddress() != m_remote)
    return false;
  const auto pin = m_socket->peerCertificate().digest(QCryptographicHash::Sha256).toHex();
  return m_pins.isEmpty() ? pin == m_pin : m_pins.contains(pin);
}

void ScreenLink::attach(QSslSocket *s)
{
  m_socket = s;
  m_timeout.setSingleShot(true);
  m_retry.setSingleShot(true);
  connect(&m_retry, &QTimer::timeout, this, &ScreenLink::repair, Qt::UniqueConnection);
  connect(&m_udp, &QUdpSocket::readyRead, this, &ScreenLink::readDatagrams, Qt::UniqueConnection);
  m_udp.setProxy(QNetworkProxy::NoProxy);
  s->setSslConfiguration(m_tls);
  s->setReadBufferSize(m_share ? 65536 : maxFrame + 4);
  m_timeout.start(10000);
  connect(s, &QSslSocket::sslErrors, this, [this, s](const QList<QSslError> &errors) {
    if (m_socket != s || !matches())
      return;
    for (const auto &e : errors)
      if (e.error() != QSslError::SelfSignedCertificate && e.error() != QSslError::HostNameMismatch)
        return;
    s->ignoreSslErrors(errors);
  });
  connect(s, &QSslSocket::encrypted, this, [this, s] {
    if (!matches()) {
      fail(tr("设备证书与当前连接不一致"));
      return;
    }
    m_authenticated = true;
    s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    if (!m_share)
      send('H', "DeskConnect/View/1");
    read();
  });
  connect(s, &QSslSocket::readyRead, this, &ScreenLink::read);
  connect(s, &QSslSocket::disconnected, this, [this] { fail(tr("屏幕共享已结束")); });
  connect(s, &QSslSocket::errorOccurred, this, [this, s](QAbstractSocket::SocketError error) {
    if (m_authenticated && error == QAbstractSocket::RemoteHostClosedError)
      fail(tr("对方已结束屏幕共享"));
    else
      fail(tr("屏幕连接失败，请确认对方已开始共享，TCP 24809 可用。") + s->errorString());
  });
}

void ScreenLink::read()
{
  while (m_authenticated && m_socket && m_socket->bytesAvailable() >= 4) {
    const auto header = m_socket->peek(4);
    if (header.size() != 4)
      return;
    const auto size = qFromBigEndian<quint32>(header.constData());
    if (!size || size > (m_share ? 64u : unsigned(maxFrame))) {
      fail(tr("屏幕数据长度无效"));
      return;
    }
    if (m_socket->bytesAvailable() < size + 4)
      return;
    m_socket->read(4);
    auto message = m_socket->read(size);
    if (message.size() != size) {
      fail(tr("屏幕数据不完整"));
      return;
    }
    m_timeout.start(15000);
    if (!m_share && message.at(0) == 'N')
      m_lastVideoUdp = false;
    if (m_share && !m_hello && message != "HDeskConnect/View/1") {
      fail(tr("屏幕握手无效"));
      return;
    }
    if (m_share && message == "HDeskConnect/View/1" && !m_hello) {
      m_hello = true;
      if (supportsVideo())
        offerVideo();
      if (m_authenticated)
        Q_EMIT ready();
    } else {
      const auto payload = message.mid(1);
      if (!supportsVideo() || !videoControl(message.at(0), payload))
        Q_EMIT packet(message.at(0), payload);
    }
  }
}

void ScreenLink::send(char type, const QByteArray &data)
{
  if (!m_authenticated || !m_socket)
    return;
  // Never let a slow receiver grow a backlog of frames or stale input.
  const auto pending = m_socket->bytesToWrite() + m_socket->encryptedBytesToWrite();
  if (data.size() >= maxFrame || pending > (m_share ? maxFrame + 4096 : 65536)) {
    fail(tr("屏幕连接拥塞，已停止"));
    return;
  }
  QByteArray header(5, type);
  qToBigEndian<quint32>(quint32(data.size() + 1), header.data());
  const auto message = header + data;
  if (m_socket->write(message) != message.size())
    fail(tr("屏幕发送失败"));
}

void ScreenLink::stop()
{
  m_timeout.stop();
  close();
  for (auto *peer : std::exchange(m_peers, QSet<ScreenLink *>{})) {
    peer->disconnect(this);
    peer->stop();
    peer->deleteLater();
  }
  m_audience = {};
  m_group = m_hello = m_udpReady = m_lastVideoUdp = false;
  m_udp.abort();
  m_retry.stop();
  m_assembly.reset();
  m_retryFrame.clear();
  m_challenge.clear();
  m_key.clear();
  m_sequence = m_port = m_repairs = 0;
  m_authenticated = false;
  if (auto *s = std::exchange(m_socket, nullptr)) {
    s->disconnect(this);
    s->abort();
    s->deleteLater();
  }
}

void ScreenLink::fail(const QString &reason)
{
  stop();
  Q_EMIT ended(reason);
}

// Opt-in read-only room. Freeze the list at start, then only remove identities.
// Neither a new keyboard connection nor an IP address alone grants access.
void ScreenLink::allowAudience(const QJsonObject &routes)
{
  m_group = true;
  m_audience = routes;
}

void ScreenLink::pruneAudience(const QJsonObject &routes)
{
  for (const auto &name : m_audience.keys())
    if (routes.value(name) != m_audience.value(name))
      m_audience.remove(name);
  const auto peers = m_peers;
  for (auto *peer : peers) {
    QSet<QByteArray> valid;
    for (const auto entry : std::as_const(m_audience)) {
      auto route = entry.toObject();
      if (QHostAddress(route["ip"].toString()) == peer->m_remote)
        valid.insert(route["pin"].toString().toLatin1());
    }
    peer->m_pins.intersect(valid);
    if (peer->m_pins.isEmpty() || (peer->m_authenticated && !peer->matches()))
      peer->fail(tr("设备已断开"));
  }
  if (m_audience.isEmpty() && m_group)
    fail(tr("共享设备已断开"));
}

void ScreenLink::acceptViewer(QSslSocket *s)
{
  QSet<QByteArray> pins;
  for (const auto entry : std::as_const(m_audience)) {
    const auto route = entry.toObject();
    if (QHostAddress(route["ip"].toString()) == s->peerAddress() &&
        QHostAddress(route["local"].toString()) == s->localAddress())
      pins.insert(route["pin"].toString().toLatin1());
  }
  if (pins.isEmpty() || m_peers.size() >= 8) {
    s->abort();
    s->deleteLater();
    return;
  }
  auto *peer = new ScreenLink(this);
  s->setParent(peer);
  m_peers.insert(peer);
  peer->m_tls = m_tls;
  peer->m_share = true;
  peer->m_remote = s->peerAddress();
  peer->m_pins = pins;
  connect(&peer->m_timeout, &QTimer::timeout, peer, [peer] { peer->fail(tr("观看超时")); });
  connect(peer, &ScreenLink::ready, this, [this, peer] {
    peer->m_pin = peer->m_socket->peerCertificate().digest(QCryptographicHash::Sha256).toHex();
    for (auto *other : std::as_const(m_peers)) {
      if (other != peer && other->m_pin == peer->m_pin) {
        peer->fail(tr("设备已在观看"));
        return;
      }
    }
    Q_EMIT joined(peer);
  });
  connect(peer, &ScreenLink::ended, this, [this, peer] {
    m_peers.remove(peer);
    peer->deleteLater();
    Q_EMIT departed(peer);
    if (m_group && !isListening() && m_peers.isEmpty())
      fail(tr("观看已结束"));
  });
  peer->attach(s);
  s->startServerEncryption();
}

void ScreenLink::offerVideo()
{
  if (qEnvironmentVariableIsSet("DC_SHARE_TCP") || !m_udp.bind(m_socket->localAddress(), 0))
    return;
  m_key = VideoDatagrams::random(32);
  if (m_key.size() == 32)
    send('I', m_key);
}

bool ScreenLink::videoControl(char type, const QByteArray &data)
{
  if (!m_share && type == 'I' && data.size() == 32 && m_key.isEmpty()) {
    m_key = data;
    if (!qEnvironmentVariableIsSet("DC_SHARE_TCP") && m_udp.bind(m_socket->localAddress(), 0)) {
      m_udp.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 1024 * 1024);
      QByteArray reply(2, 0);
      qToBigEndian<quint16>(m_udp.localPort(), reply.data());
      send('Y', reply);
    }
    return true;
  }
  if (m_share && type == 'Y' && data.size() == 2 && !m_port && !m_key.isEmpty()) {
    m_port = qFromBigEndian<quint16>(data.constData());
    if (m_port >= 1024) {
      m_challenge = VideoDatagrams::random(16);
      for (const auto &probe : VideoDatagrams::split(m_key, 0, m_challenge))
        m_udp.writeDatagram(probe, m_remote, m_port);
    }
    return true;
  }
  if (m_share && type == 'P' && !m_challenge.isEmpty() && data == m_challenge) {
    m_challenge.clear();
    m_udpReady = true;
    qInfo("Screen video: UDP probe confirmed over TLS");
    return true;
  }
  if (!m_share && type == 'T' && data.size() > 8 && data.size() <= VideoDatagrams::maxSize + 8) {
    if (qFromBigEndian<quint64>(data.constData()) == m_sequence + 1)
      m_lastVideoUdp = false;
    deliver(qFromBigEndian<quint64>(data.constData()), data.mid(8));
    return true;
  }
  if (m_share && (type == 'A' || type == 'X') && data.isEmpty()) {
    if (m_retry.isActive())
      m_repairs = 0;
    m_retry.stop();
    m_retryFrame.clear();
  }
  return false;
}

void ScreenLink::sendVideo(const QByteArray &frame)
{
  if (!m_udpReady || frame.size() > VideoDatagrams::maxSize) {
    send('N', frame);
    return;
  }
  m_retryFrame = frame;
  const auto packets = VideoDatagrams::split(m_key, ++m_sequence, frame);
  if (packets.isEmpty()) {
    repair();
    return;
  }
  for (const auto &p : packets)
    if (m_udp.writeDatagram(p, m_remote, m_port) != p.size()) {
      repair();
      return;
    }
  m_retry.start(65);
}

void ScreenLink::repair()
{
  if (m_retryFrame.isEmpty())
    return;
  if (++m_repairs >= 2) {
    m_udpReady = false;
    qInfo("Screen video: repeated late UDP acknowledgements, switching to TLS");
  }
  QByteArray header(8, 0);
  qToBigEndian<quint64>(m_sequence, header.data());
  send('T', header + m_retryFrame);
}

void ScreenLink::deliver(quint64 id, const QByteArray &bytes)
{
  if (id != m_sequence + 1 || !m_authenticated || !m_udpReady)
    return;
  m_assembly.reset();
  m_sequence = id;
  m_timeout.start(15000);
  Q_EMIT packet('N', bytes);
}

void ScreenLink::readDatagrams()
{
  int budget = 320;
  while (m_udp.hasPendingDatagrams()) {
    if (--budget == 0) {
      QTimer::singleShot(1, this, &ScreenLink::readDatagrams);
      return;
    }
    const auto datagram = m_udp.receiveDatagram(1200);
    if (m_share || !m_authenticated || m_key.isEmpty() || datagram.senderAddress() != m_remote)
      continue;
    const auto id = m_udpReady ? m_sequence + 1 : 0;
    const auto frame = m_assembly.accept(m_key, id, datagram.data());
    if (frame.isEmpty())
      continue;
    if (!m_udpReady && frame.size() == 16) {
      m_udpReady = true;
      send('P', frame);
    } else {
      m_lastVideoUdp = true;
      deliver(id, frame);
    }
  }
}
