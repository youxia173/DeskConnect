// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenLink.h"
#include "ShareQuality.h"
#include <QFile>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslKey>
#include <QtEndian>
#include <utility>

namespace {
constexpr int maxFrame = ShareQuality::maxBytes + 1;
const QByteArray captureProtocol("deskconnect-screen/4");
const QByteArray relativeProtocol("deskconnect-screen/3");
const QByteArray highResolutionProtocol("deskconnect-screen/2");
} // namespace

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
  return m_authenticated && m_socket && m_socket->sslConfiguration().nextNegotiatedProtocol() == captureProtocol;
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
  m_tls.setAllowedNextProtocols({captureProtocol, relativeProtocol, highResolutionProtocol});
  m_tls.setLocalCertificate(certs.first());
  m_tls.setPrivateKey(key);
  m_tls.setProtocol(QSsl::TlsV1_2OrLater);
  m_tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
  m_share = share;
  m_timeout.setSingleShot(true);
  m_timeout.disconnect(this);
  connect(&m_timeout, &QTimer::timeout, this, [this] { fail(tr("屏幕会话超时")); });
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
  if (!s->setSocketDescriptor(fd) || m_socket || !isListening() || s->peerAddress() != m_remote) {
    s->abort();
    s->deleteLater();
    return;
  }
  close();
  attach(s);
  s->startServerEncryption();
}

bool ScreenLink::matches() const
{
  return m_socket && m_socket->peerAddress() == m_remote &&
         m_socket->peerCertificate().digest(QCryptographicHash::Sha256).toHex() == m_pin;
}

void ScreenLink::attach(QSslSocket *s)
{
  m_socket = s;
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
    if (m_share && message == "HDeskConnect/View/1")
      Q_EMIT ready();
    else
      Q_EMIT packet(message.at(0), message.mid(1));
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
