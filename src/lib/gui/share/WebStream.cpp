// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "WebStream.h"
#include "WebViewer.h"
#include "ShareQuality.h"
#include <QNetworkProxy>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QUuid>
#include <QtEndian>
#include <algorithm>

namespace {
const QByteArray headers = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                           "Referrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\nConnection: close\r\n";
constexpr int maxRequest = 24576;

void control(QTcpSocket *s, char type, const QByteArray &payload)
{
  QByteArray packet(5, type);
  qToBigEndian<quint32>(payload.size(), packet.data() + 1);
  packet += payload;
  s->write(QByteArray::number(packet.size(), 16) + "\r\n" + packet + "\r\n");
}
} // namespace

WebStream::WebStream(QObject *parent) : QTcpServer(parent)
{
  setProxy(QNetworkProxy::NoProxy);
  // The HTTP channel remains the lifetime and permission boundary even
  // when all media travels over UDP. Detect abandoned viewers promptly.
  auto *heartbeat = new QTimer(this);
  connect(heartbeat, &QTimer::timeout, this, [this] {
    for (auto *s : m_live.keys()) {
      if (!m_live.value(s).rtc)
        continue;
      if (s->bytesToWrite() > 65536)
        s->abort();
      else
        control(s, 'K', "1");
    }
  });
  heartbeat->start(3000);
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
  // Stop initiates all terminations in parallel. During destruction there
  // may be no further event loop iteration to deliver QProcess::finished.
  const QDeadlineTimer deadline(1000);
  for (auto *p : findChildren<QProcess *>(Qt::FindDirectChildrenOnly))
    if (p->state() != QProcess::NotRunning && !deadline.hasExpired())
      p->waitForFinished(int(deadline.remainingTime()));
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
  const bool wasWatching = m_live.remove(s);
  drop(s, false);
  m_clients.remove(s);
  s->deleteLater();
  if (wasWatching)
    Q_EMIT changed();
}

void WebStream::stop()
{
  close();
  for (auto *s : m_endpoints.keys())
    drop(s, false);
  m_opus.reset();
  m_pcm.clear();
  m_samples = 0;
  m_lastKey = -1000;
  m_keyRequested = false;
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
  const bool signaling = first == "POST /rtc HTTP/1.1" && fields["x-deskconnect"] == "rtc";
  if (!signaling && (first != "POST /watch HTTP/1.1" || fields["x-deskconnect"] != "view"))
    return reply(s, "404 Not Found");
  bool ok = false;
  const auto size = fields["content-length"].toInt(&ok);
  if (!ok || size < 1 || size > (signaling ? 16417 : 64))
    return reply(s, "400 Bad Request");
  if (request.size() < end + 4 + size)
    return;
  if (request.size() != end + 4 + size)
    return reply(s, "400 Bad Request");
  s->readAll();
  if (signaling) {
    const auto body = request.mid(end + 4);
    if (size < 33)
      return reply(s, "400 Bad Request");
    for (auto it = m_endpoints.begin(); it != m_endpoints.end(); ++it) {
      auto *viewer = it.key();
      if (it->token != body.left(32) || m_live.value(viewer).address != address)
        continue;
      if (body[32] == 'F') {
        drop(viewer, true);
        return reply(s, "200 OK");
      }
      if (body[32] != 'D' || it->answered || size <= 33)
        return reply(s, "400 Bad Request");
      it->answered = true;
      command(viewer, 'D', 0, body.mid(33));
      return reply(s, "200 OK");
    }
    return reply(s, "403 Forbidden");
  }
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
  if (fields["x-deskconnect-rtc"] == "1" && VideoCodec::available())
    negotiate(s);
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
  if (type == 'A' && hasVideoPeers()) {
    audio(payload);
    if (std::all_of(m_live.cbegin(), m_live.cend(), [](const Viewer &v) { return v.rtc || v.negotiating; }))
      return;
  }
  if (type == 'S' && payload[0] != 1) {
    m_samples = 0;
    m_pcm.clear();
    m_opus.reset();
  }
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
    // Never leak a plaintext preview or PCM to a negotiating WebRTC peer.
    if ((type == 'A' || type == 'F') && m_endpoints.contains(s))
      continue;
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

bool WebStream::hasVideoPeers() const
{
  for (const auto &v : m_live)
    if (v.rtc)
      return true;
  return false;
}

int WebStream::jpegViewers() const
{
  int n = 0;
  for (auto it = m_live.cbegin(); it != m_live.cend(); ++it)
    if (!it->rtc && !it->negotiating && it.key()->bytesToWrite() <= 65536)
      ++n;
  return n;
}

void WebStream::negotiate(QTcpSocket *s)
{
  auto path = QCoreApplication::applicationDirPath() + "/deskconnect-rtc";
#ifdef Q_OS_WIN
  path += ".exe";
#endif
  if (!QFileInfo(path).isExecutable() || qEnvironmentVariableIsSet("DC_WEB_JPEG"))
    return;
  auto *p = new QProcess(this);
  const auto token = QUuid::createUuid().toRfc4122().toHex();
  m_endpoints.insert(s, {p, token});
  m_live[s].negotiating = true;
  auto failed = [this, s, p] {
    if (m_endpoints.value(s).process == p)
      drop(s, true);
  };
  connect(p, &QProcess::errorOccurred, this, failed);
  connect(p, &QProcess::finished, this, failed);
  connect(p, &QProcess::readyReadStandardError, p, [p] { p->readAllStandardError(); });
  connect(p, &QProcess::readyReadStandardOutput, this, [this, s, p, token] {
    while (m_endpoints.value(s).process == p && p->canReadLine()) {
      const auto msg = QJsonDocument::fromJson(p->readLine()).object();
      const auto event = msg["event"].toString();
      if (event == "offer") {
        control(s, 'O', token + msg["data"].toString().toUtf8());
      } else if (event == "ready") {
        if (!m_endpoints.value(s).answered)
          return drop(s, true);
        m_live[s].negotiating = false;
        m_live[s].rtc = true;
        m_keyRequested = true;
        qInfo("Web share: WebRTC connected, viewer %llu", static_cast<unsigned long long>(m_live[s].id));
        Q_EMIT changed();
      } else if (event == "key") {
        m_keyRequested = true;
      } else {
        return drop(s, true);
      }
    }
  });
  QTimer::singleShot(8000, p, [this, s, p] {
    if (m_endpoints.value(s).process == p && !m_live.value(s).rtc)
      drop(s, true);
  });
  p->start(path, {serverAddress().toString(), s->peerAddress().toString()});
}

void WebStream::drop(QTcpSocket *s, bool fallback)
{
  auto *p = m_endpoints.take(s).process;
  if (!p)
    return;
  p->disconnect(this);
  if (p->state() == QProcess::NotRunning) {
    p->deleteLater();
  } else {
    connect(p, &QProcess::finished, p, &QObject::deleteLater);
    p->kill();
  }
  if (fallback && m_live.contains(s)) {
    qInfo("Web share: viewer %llu using JPEG/PCM", static_cast<unsigned long long>(m_live[s].id));
    m_live[s].negotiating = false;
    m_live[s].rtc = false;
    control(s, 'B', "1");
    Q_EMIT changed();
  }
  if (!hasVideoPeers()) {
    m_pcm.clear();
    m_samples = 0;
    m_opus.reset();
  }
}

void WebStream::fallbackAll()
{
  for (auto *s : m_endpoints.keys())
    drop(s, true);
}

bool WebStream::command(QTcpSocket *s, char type, quint32 stamp, const QByteArray &payload)
{
  auto *p = m_endpoints.value(s).process;
  if (!p)
    return false;
  // Bound every viewer independently. Never queue seconds of stale video
  // or send a delta frame after silently discarding its reference.
  if (p->bytesToWrite() > 1024 * 1024 || payload.isEmpty() || payload.size() > ShareQuality::maxBytes) {
    drop(s, true);
    return false;
  }
  QByteArray packet(9, type);
  qToBigEndian<quint32>(payload.size(), packet.data() + 1);
  qToBigEndian<quint32>(stamp, packet.data() + 5);
  packet += payload;
  if (p->write(packet) != packet.size()) {
    drop(s, true);
    return false;
  }
  return true;
}

bool WebStream::takeKeyRequest()
{
  if (!m_keyRequested || elapsedMs() - m_lastKey < 750)
    return false;
  m_keyRequested = false;
  return true;
}

void WebStream::video(const QByteArray &frame, qint64 capturedAt, bool key)
{
  if (key) {
    m_lastKey = elapsedMs();
    m_keyRequested = false;
  }
  for (auto *s : m_endpoints.keys()) {
    auto it = m_endpoints.find(s);
    if (it == m_endpoints.end() || !m_live.value(s).rtc || (it->needKey && !key))
      continue;
    it->needKey = false;
    command(s, 'V', quint32(capturedAt * 90), frame);
  }
}

void WebStream::audio(const QByteArray &pcm)
{
  if (!m_opus)
    m_opus = std::make_unique<WebAudioEncoder>();
  if (!m_opus->available())
    return fallbackAll();
  const auto now = elapsedMs() * 48;
  if (!m_samples || qAbs(m_samples - now) > 24000)
    m_samples = now;
  m_pcm += pcm;
  // 20 ms of signed 16-bit interleaved stereo at 48 kHz.
  while (m_pcm.size() >= 3840 && m_opus) {
    const auto packet = m_opus->encode(m_pcm.left(3840));
    if (packet.isEmpty())
      return fallbackAll();
    m_pcm.remove(0, 3840);
    const auto stamp = quint32(m_samples);
    m_samples += 960;
    for (auto *s : m_endpoints.keys()) {
      const auto watcher = m_live.value(s);
      if (watcher.rtc && !watcher.muted)
        command(s, 'A', stamp, packet);
    }
  }
}
