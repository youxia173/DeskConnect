// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "WebStream.h"
#include "WebViewer.h"
#include "ShareQuality.h"
#include <QNetworkProxy>
#include <QTimer>
#include <QUuid>
#include <QtEndian>

namespace {
const QByteArray headers = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                           "Referrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\nConnection: close\r\n";
constexpr int maxRequest = 8192;
} // namespace

WebStream::WebStream(QObject *parent) : QTcpServer(parent)
{
  setProxy(QNetworkProxy::NoProxy);
  connect(this, &QTcpServer::newConnection, this, [this] {
    while (hasPendingConnections()) {
      auto *s = nextPendingConnection();
      const auto ip = s->peerAddress();
      if (!ip.isInSubnet(serverAddress(), m_prefix) || m_clients.size() >= 32) {
        s->abort();
        s->deleteLater();
        continue;
      }
      m_clients.insert(s);
      s->setReadBufferSize(maxRequest + 1);
      s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
      s->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
      connect(s, &QTcpSocket::disconnected, this, [this, s] { remove(s); });
      connect(s, &QTcpSocket::readyRead, this, [this, s] { request(s); });
      QTimer::singleShot(8000, s, [this, s] {
        if (m_clients.contains(s) && !m_live.contains(s))
          s->abort();
      });
      if (s->bytesAvailable())
        request(s);
    }
  });
}

WebStream::~WebStream()
{
  blockSignals(true);
  stop();
}

bool WebStream::start(QHostAddress ip, int prefix, quint16 port, const QByteArray &pin)
{
  if (isListening() || ip.protocol() != QAbstractSocket::IPv4Protocol || prefix < 1 || prefix > 32 ||
      (!ip.isPrivateUse() && !ip.isLinkLocal() && !ip.isLoopback()) || pin.size() < 6 || pin.size() > 64)
    return false;
  if (!listen(ip, port))
    return false;
  m_clock.start();
  m_prefix = prefix;
  m_pin = pin;
  m_ticket = QUuid::createUuid().toRfc4122().toHex();
  return true;
}

QString WebStream::url() const
{
  return QStringLiteral("http://%1:%2").arg(serverAddress().toString()).arg(serverPort());
}

QString WebStream::invitation() const
{
  return isListening() ? url() + QStringLiteral("/#join=") + QString::fromLatin1(m_ticket) : QString();
}

void WebStream::remove(QTcpSocket *s)
{
  m_clients.remove(s);
  s->deleteLater();
  if (m_live.remove(s))
    Q_EMIT changed();
}

void WebStream::stop()
{
  close();
  for (auto *s : m_clients.values()) {
    s->disconnect(this);
    s->abort();
    s->deleteLater();
  }
  m_clients.clear();
  m_live.clear();
  m_failures.clear();
  m_blocked.clear();
  m_pin.clear();
  m_ticket.clear();
  Q_EMIT changed();
}

void WebStream::reply(QTcpSocket *s, QByteArray status, QByteArray body)
{
  s->readAll();
  s->write(
      "HTTP/1.1 " + status + "\r\n" + headers +
      "Content-Type: text/html; charset=utf-8\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body
  );
  s->disconnectFromHost();
}

void WebStream::request(QTcpSocket *s)
{
  if (m_live.contains(s) || s->bytesAvailable() > maxRequest) {
    s->abort();
    return;
  }
  const auto request = s->peek(maxRequest);
  const auto end = request.indexOf("\r\n\r\n");
  if (end < 0)
    return;
  const auto lines = request.left(end).split('\n');
  const auto first = lines.first().trimmed();
  QHash<QByteArray, QByteArray> fields;
  for (int i = 1; i < lines.size(); ++i) {
    const auto colon = lines[i].indexOf(':');
    const auto key = lines[i].left(colon).trimmed().toLower();
    if (colon < 1 || fields.contains(key))
      return reply(s, "400 Bad Request");
    fields.insert(key, lines[i].mid(colon + 1).trimmed());
  }
  const auto address = s->peerAddress().toString();
  if (m_blocked.contains(address) || fields["host"] != url().mid(7).toLatin1() ||
      (fields.contains("origin") && fields["origin"] != url().toLatin1()) || fields.contains("transfer-encoding"))
    return reply(s, "403 Forbidden");
  if (first == "GET /clock HTTP/1.1" && fields["x-deskconnect"] == "clock")
    return reply(s, "200 OK", QByteArray::number(elapsedMs()));
  if (first == "GET / HTTP/1.1")
    return reply(s, "200 OK", webViewerPage);
  if (first != "POST /watch HTTP/1.1" || fields["x-deskconnect"] != "view")
    return reply(s, "404 Not Found");
  bool ok = false;
  const auto size = fields["content-length"].toInt(&ok);
  if (!ok || size < 1 || size > 64)
    return reply(s, "400 Bad Request");
  if (request.size() < end + 4 + size)
    return;
  if (request.size() != end + 4 + size)
    return reply(s, "400 Bad Request");
  s->readAll();
  const auto now = m_clock.elapsed();
  m_failures.removeIf([now](auto it) { return it.value().isEmpty() || it.value().last() + 60000 < now; });
  if (m_failures.size() >= 128 && !m_failures.contains(address))
    return reply(s, "429 Too Many Requests");
  auto &history = m_failures[address];
  while (!history.isEmpty() && history.first() + 60000 < now)
    history.removeFirst();
  if (history.size() >= 6)
    return reply(s, "429 Too Many Requests");
  const auto credential = request.mid(end + 4);
  if (credential != m_pin && credential != m_ticket) {
    history.append(now);
    return reply(s, "401 Unauthorized");
  }
  if (m_live.size() >= 8)
    return reply(s, "503 Busy");
  m_failures.remove(address);
  m_live.insert(s, Viewer{m_next++, address});
  s->write(
      "HTTP/1.1 200 OK\r\n" + headers + "Content-Type: application/octet-stream\r\nTransfer-Encoding: chunked\r\n\r\n"
  );
  Q_EMIT changed();
}

void WebStream::ban(quint64 id)
{
  for (const auto &v : m_live.values())
    if (v.id == id)
      m_blocked.insert(v.address);
  for (auto *s : m_live.keys())
    if (m_blocked.contains(m_live.value(s).address))
      s->abort();
}

void WebStream::mute(quint64 id)
{
  for (auto &v : m_live)
    if (v.id == id)
      v.muted = !v.muted;
  Q_EMIT changed();
}

void WebStream::broadcast(char type, const QByteArray &payload, qint64 capturedAt)
{
  if (payload.isEmpty() || payload.size() > ShareQuality::maxBytes)
    return;
  // Keep the timestamp and JPEG in the same chunk so backpressure drops both.
  QByteArray packet;
  if (type == 'F') {
    const auto stamp = QByteArray::number(capturedAt < 0 ? elapsedMs() : capturedAt);
    packet.append('T').append(QByteArray(4, 0));
    qToBigEndian<quint32>(quint32(stamp.size()), packet.data() + 1);
    packet += stamp;
  }
  const auto offset = packet.size();
  packet.append(QByteArray(5, type));
  qToBigEndian<quint32>(quint32(payload.size()), packet.data() + offset + 1);
  packet += payload;
  const auto chunk = QByteArray::number(packet.size(), 16) + "\r\n" + packet + "\r\n";
  for (auto *s : m_live.keys()) {
    // Status transitions must survive a queued video frame. A muted viewer
    // receives a distinct status, never the audio payload.
    const bool muted = m_live.value(s).muted;
    if ((type == 'A' && muted) || (type == 'F' && s->bytesToWrite() > 65536) ||
        (type == 'A' && s->bytesToWrite() > ShareQuality::maxBytes + 65536))
      continue;
    auto out = chunk;
    if (type == 'S' && muted && payload.size() == 1 && payload[0] == 1)
      out[out.size() - 3] = 3;
    if (s->write(out) != out.size())
      s->abort();
  }
}
