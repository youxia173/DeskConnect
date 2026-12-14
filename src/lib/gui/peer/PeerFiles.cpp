// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "PeerFiles.h"
#include "filetransfer/FileTransfer.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QSet>
#include <QSslKey>
#include <QUuid>

namespace {
constexpr int block = 64 * 1024, maxControl = 16384;
constexpr quint64 maxBatch = 8ULL << 30;
QString nonce()
{
  QByteArray raw;
  for (int i = 0; i < 8; ++i) {
    auto word = QRandomGenerator::system()->generate();
    raw.append(reinterpret_cast<const char *>(&word), sizeof(word));
  }
  return QString::fromLatin1(raw.toHex());
}
bool sameAddress(const QHostAddress &a, const QHostAddress &b)
{
  return a.isEqual(b, QHostAddress::ConvertV4MappedToIPv4);
}
} // namespace
quint16
PeerFiles::start(const QHostAddress &address, const QString &pem, const QString &directory, quint64 limit, quint64 rate)
{
  if (isListening() && serverAddress() == address)
    return serverPort();
  stop();
  if (address.protocol() != QAbstractSocket::IPv4Protocol || !address.isPrivateUse() || address.isLoopback())
    return 0;
  QFile f(pem);
  if (!f.open(QIODevice::ReadOnly))
    return 0;
  auto bytes = f.readAll();
  auto certs = QSslCertificate::fromData(bytes);
  QSslKey key(bytes, QSsl::Rsa);
  if (certs.isEmpty() || key.isNull() || directory.isEmpty())
    return 0;
  m_tls = QSslConfiguration::defaultConfiguration();
  m_tls.setProtocol(QSsl::TlsV1_2OrLater);
  m_tls.setLocalCertificate(certs.first());
  m_tls.setPrivateKey(key);
  m_tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
  m_directory = directory;
  m_delay = rate ? qMax<quint64>(1, 1 + (block * 1000ULL - 1) / rate) : 1;
  m_limit = limit ? qMin(limit, maxBatch) : maxBatch;
  m_timeout.setSingleShot(true);
  QObject::disconnect(&m_timeout, nullptr, this, nullptr);
  connect(&m_timeout, &QTimer::timeout, this, [this] { finish(false, tr("直传不可用：会话超时，请重新发送")); });
  setProxy(QNetworkProxy::NoProxy);
  if (!listen(address, 0)) {
    Q_EMIT status(errorString());
    return 0;
  }
  return serverPort();
}

bool PeerFiles::onLink(const QHostAddress &address) const
{
  if (!isListening() || address.protocol() != QAbstractSocket::IPv4Protocol || !address.isPrivateUse())
    return false;
  for (const auto &nic : QNetworkInterface::allInterfaces())
    for (const auto &entry : nic.addressEntries())
      if (entry.ip() == serverAddress() && entry.prefixLength() > 0 &&
          address.isInSubnet(entry.ip(), entry.prefixLength()))
        return true;
  return false;
}

void PeerFiles::stop()
{
  close();
  if (busy())
    finish(false, tr("局域网会话已结束"));
  m_self.clear();
  if (!m_peers.isEmpty() || !m_host.isEmpty()) {
    m_peers.clear();
    m_host.clear();
    Q_EMIT rosterChanged();
  }
}

void PeerFiles::updateRoster(const QByteArray &json)
{
  const auto root = QJsonDocument::fromJson(json).object();
  QMap<QString, QJsonObject> peers;
  QString self;
  if (isListening() && root["v"].toInt() == 1 && root["peers"].toArray().size() <= 32) {
    for (const auto &item : root["peers"].toArray()) {
      auto entry = item.toObject();
      if (entry["session"] == root["self"]) {
        if (entry["pin"].toString().toLatin1() == m_tls.localCertificate().digest(QCryptographicHash::Sha256).toHex() &&
            entry["port"].toInt() == serverPort())
          self = entry["session"].toString();
      } else if (onLink(QHostAddress(entry["ip"].toString()))) {
        peers.insert(entry["name"].toString(), entry);
      }
    }
  }
  if (self.isEmpty())
    peers.clear();
  if (busy() && (self != m_self || (!m_peer.isEmpty() && peers.value(m_peer["name"].toString()) != m_peer)))
    finish(false, tr("设备已离线或身份已变更"));
  m_self = self;
  const auto host = self.isEmpty() ? QString() : root["host"].toString();
  if (m_peers != peers || host != m_host) {
    m_host = host;
    m_peers = peers;
    Q_EMIT rosterChanged();
  }
}

void PeerFiles::attach(QSslSocket *s, bool outgoing)
{
  m_socket = s;
  m_outgoing = outgoing;
  m_step = outgoing ? Step::Decision : Step::Offer;
  m_index = 0;
  m_socket->setReadBufferSize(4 * block);
  s->setSslConfiguration(m_tls);
  connect(s, &QSslSocket::sslErrors, this, [this, s](const QList<QSslError> &errors) {
    if (s != m_socket)
      return;
    // A verified leaf pin is mandatory even for a CA-valid certificate.
    const auto pin = s->peerCertificate().digest(QCryptographicHash::Sha256).toHex();
    bool pinned = false;
    for (const auto &p : std::as_const(m_peers))
      if ((!m_outgoing || p == m_peer) && p["pin"].toString().toLatin1() == pin &&
          sameAddress(s->peerAddress(), QHostAddress(p["ip"].toString())))
        pinned = true;
    for (const auto &e : errors)
      if (e.error() != QSslError::SelfSignedCertificate && e.error() != QSslError::HostNameMismatch)
        return;
    if (pinned)
      s->ignoreSslErrors(errors);
  });
  connect(s, &QSslSocket::encrypted, this, &PeerFiles::encrypted);
  connect(s, &QSslSocket::readyRead, this, &PeerFiles::read);
  connect(s, &QSslSocket::disconnected, this, [this] { finish(false, tr("直连已断开，任务未完成")); });
  connect(s, &QSslSocket::errorOccurred, this, [this, s] {
    finish(false, tr("直传不可用：%1").arg(s->errorString()));
  });
  deadline(10000);
}

void PeerFiles::incomingConnection(qintptr fd)
{
  auto *s = new QSslSocket(this);
  if (!s->setSocketDescriptor(fd)) {
    s->deleteLater();
    return;
  }
  bool allowed = false;
  for (const auto &p : std::as_const(m_peers))
    if (sameAddress(s->peerAddress(), QHostAddress(p["ip"].toString())))
      allowed = true;
  if (busy() || !allowed) {
    s->abort();
    s->deleteLater();
    return;
  }
  attach(s, false);
  s->startServerEncryption();
}

void PeerFiles::encrypted()
{
  const auto pin = m_socket->peerCertificate().digest(QCryptographicHash::Sha256).toHex();
  QJsonObject authenticated;
  for (const auto &p : std::as_const(m_peers)) {
    if (p["pin"].toString().toLatin1() == pin && sameAddress(m_socket->peerAddress(), QHostAddress(p["ip"].toString())))
      authenticated = p;
  }
  if (authenticated.isEmpty() || (m_outgoing && authenticated != m_peer)) {
    finish(false, tr("对端身份与在线设备不一致"));
    return;
  }
  m_peer = authenticated;
  if (m_outgoing) {
    QJsonArray files;
    for (int i = 0; i < m_names.size(); ++i)
      files.append(QJsonObject{{"name", m_names[i]}, {"size", m_sizes[i]}});
    writeControl({{"v", 1}, {"op", "offer"}, {"from", m_self}, {"to", m_peer["session"]}, {"files", files}});
    deadline(65000);
  }
}
bool PeerFiles::manifest(const QJsonArray &files)
{
  if (files.isEmpty() || files.size() > 32 ||
      QJsonDocument(files).toJson(QJsonDocument::Compact).size() > maxControl - 512)
    return false;
  m_names.clear();
  m_sizes.clear();
  m_total = 0;
  QSet<QString> seen;
  for (const auto &f : files) {
    const auto item = f.toObject();
    const auto n = item["name"].toString();
    const auto size = item["size"].toInteger(-1);
    if (std::any_of(n.begin(), n.end(), [](QChar c) { return c.category() == QChar::Other_Format; }) || n.isEmpty() ||
        n.size() > 150 || n.contains('/') || !deskflow::isSafeTransferPath(n.toStdString()) ||
        seen.contains(n.normalized(QString::NormalizationForm_C).toCaseFolded()) || size < 0 ||
        quint64(size) > m_limit - quint64(m_total))
      return false;
    seen.insert(n.normalized(QString::NormalizationForm_C).toCaseFolded());
    m_names.append(n);
    m_sizes.append(size);
    m_total += size;
  }
  return true;
}
void PeerFiles::send(const QString &name, const QString &session, const QStringList &paths)
{
  if (busy() || !m_peers.contains(name) || session != sessionFor(name)) {
    Q_EMIT status(tr("目标不可用或另一任务正在运行"));
    return;
  }
  QJsonArray files;
  for (const auto &p : paths) {
    QFileInfo f(p);
    if (!f.isFile() || f.isSymLink()) {
      Q_EMIT status(tr("只能选择本机普通文件"));
      return;
    }
    files.append(QJsonObject{{"name", f.fileName()}, {"size", f.size()}});
  }
  if (!manifest(files)) {
    Q_EMIT status(tr("名称重复、不兼容或文件超过大小/数量限制"));
    return;
  }
  m_transferId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  m_paths = paths;
  m_peer = m_peers.value(name);
  auto *s = new QSslSocket(this);
  s->setProxy(QNetworkProxy::NoProxy);
  attach(s, true);
  Q_EMIT status(tr("正在连接 %1，等待对方接受…").arg(name));
  s->connectToHostEncrypted(m_peer["ip"].toString(), m_peer["port"].toInt());
}

void PeerFiles::writeControl(const QJsonObject &o)
{
  auto frame = o;
  frame["id"] = m_transferId;
  m_socket->write(QJsonDocument(frame).toJson(QJsonDocument::Compact) + '\n');
}
void PeerFiles::deadline(int ms)
{
  m_timeout.start(ms);
}
void PeerFiles::later(void (PeerFiles::*fn)(), int ms)
{
  // Socket lifetime is also the lifetime of every queued transfer callback.
  QTimer::singleShot(ms, m_socket, [this, fn, s = m_socket] {
    if (m_socket == s)
      (this->*fn)();
  });
}

void PeerFiles::read()
{
  if (!m_socket || !m_socket->isEncrypted() || m_peer.isEmpty())
    return;
  if (m_step == Step::Receive) {
    receiveBody();
    return;
  }
  if (!m_socket->canReadLine()) {
    if (m_socket->bytesAvailable() >= maxControl)
      finish(false, tr("控制消息过长"));
    return;
  }
  auto line = m_socket->readLine(maxControl);
  if (!line.endsWith('\n') || !control(QJsonDocument::fromJson(line).object())) {
    finish(false, tr("直连协议或会话凭据不匹配"));
    return;
  }
  if (busy() && m_socket->bytesAvailable())
    later(&PeerFiles::read);
}

bool PeerFiles::control(const QJsonObject &o)
{
  const QString op = o["op"].toString();
  const auto id = o["id"].toString();
  if (QUuid(id).isNull() || (m_step != Step::Offer && id != m_transferId))
    return false;
  if (m_step == Step::Offer && op == "offer" && o["v"].toInt() == 1 && o["from"] == m_peer["session"] &&
      o["to"].toString() == m_self && manifest(o["files"].toArray())) {
    m_transferId = id;
    m_step = Step::User;
    m_invite = nonce();
    deadline(60000);
    Q_EMIT invitation(m_invite, m_peer["name"].toString(), m_names, m_total);
    return true;
  }
  if (m_step == Step::Decision && op == "reject") {
    finish(false, tr("对方拒绝接收"));
    return true;
  }
  if (m_step == Step::Decision && op == "accept" && o["token"].toString().size() == 64) {
    writeControl({{"op", "begin"}, {"token", o["token"]}});
    m_step = Step::Send;
    deadline(30000);
    Q_EMIT status(tr("正在直传给 %1").arg(m_peer["name"].toString()));
    later(&PeerFiles::sendBody);
    return true;
  }
  if (m_step == Step::Token && op == "begin" && !m_token.isEmpty() && o["token"].toString() == m_token) {
    m_token.clear();
    m_step = Step::Receive;
    deadline(30000);
    return true;
  }
  if (m_step == Step::Receipt && op == "ok") {
    finish(true, tr("对方已校验并保存文件"));
    return true;
  }
  return false;
}
void PeerFiles::respond(const QString &id, bool accept)
{
  if (!busy() || m_step != Step::User || id != m_invite)
    return;
  m_invite.clear();
  if (!accept) {
    writeControl({{"op", "reject"}});
    finish(false, tr("已拒收"), true);
    return;
  }
  if (!QDir().mkpath(m_directory)) {
    finish(false, tr("无法创建接收目录"));
    return;
  }
  m_temp = std::make_unique<QTemporaryDir>(QDir(m_directory).filePath("DeskConnect-XXXXXX"));
  if (!m_temp->isValid()) {
    finish(false, tr("无法创建独立接收目录"));
    return;
  }
  m_token = nonce();
  m_step = Step::Token;
  deadline(10000);
  writeControl({{"op", "accept"}, {"token", m_token}});
  Q_EMIT status(tr("已接受，等待文件数据"));
}
void PeerFiles::sendBody()
{
  if (m_socket->bytesToWrite() > 2 * block || m_socket->encryptedBytesToWrite() > 2 * block) {
    later(&PeerFiles::sendBody, 10);
    return;
  }
  if (!m_file.isOpen()) {
    m_file.setFileName(m_paths.at(m_index));
    if (QFileInfo(m_file).isSymLink() || !m_file.open(QIODevice::ReadOnly) || m_file.size() != m_sizes.at(m_index)) {
      finish(false, tr("源文件已变化或无法打开"));
      return;
    }
    m_remaining = m_sizes.at(m_index);
    m_digest.reset();
  }
  if (m_remaining) {
    auto data = m_file.read(qMin<qint64>(m_remaining, block));
    if (data.isEmpty() || m_socket->write(data) != data.size()) {
      finish(false, tr("读取或发送失败"));
      return;
    }
    m_digest.addData(data);
    m_remaining -= data.size();
    deadline(30000);
  }
  if (!m_remaining) {
    m_socket->write(m_digest.result());
    m_file.close();
    if (++m_index == m_names.size()) {
      m_step = Step::Receipt;
      deadline(30000);
      return;
    }
  }
  later(&PeerFiles::sendBody, m_delay);
}
void PeerFiles::receiveBody()
{
  if (!m_file.isOpen()) {
    m_file.setFileName(m_temp->filePath(m_names.at(m_index)));
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
      finish(false, tr("无法创建接收文件"));
      return;
    }
    m_remaining = m_sizes.at(m_index);
    m_digest.reset();
  }
  if (m_remaining) {
    auto data = m_socket->read(qMin<qint64>(m_remaining, block));
    if (data.isEmpty())
      return;
    if (m_file.write(data) != data.size()) {
      finish(false, tr("写入接收目录失败"));
      return;
    }
    m_remaining -= data.size();
    m_digest.addData(data);
    deadline(30000);
  }
  if (!m_remaining) {
    if (m_socket->bytesAvailable() < 32)
      return;
    if (m_socket->read(32) != m_digest.result() || !m_file.flush()) {
      finish(false, tr("文件校验或落盘失败"));
      return;
    }
    m_file.close();
    if (++m_index == m_names.size()) {
      const auto dest = m_temp->path();
      m_temp->setAutoRemove(false);
      writeControl({{"op", "ok"}});
      finish(true, tr("已接收到 %1").arg(dest), true);
      return;
    }
  }
  if (m_socket->bytesAvailable())
    later(&PeerFiles::read);
}
void PeerFiles::finish(bool success, const QString &message, bool flush)
{
  if (!busy())
    return;
  auto *s = m_socket;
  m_socket = nullptr;
  m_timeout.stop();
  QObject::disconnect(s, nullptr, this, nullptr);
  if (flush) {
    connect(s, &QSslSocket::disconnected, s, &QObject::deleteLater);
    s->disconnectFromHost();
    QTimer::singleShot(2000, s, &QObject::deleteLater);
  } else {
    s->abort();
    s->deleteLater();
  }
  m_file.close();
  m_temp.reset();
  m_paths.clear();
  m_names.clear();
  m_sizes.clear();
  m_token.clear();
  m_invite.clear();
  if (!m_transferId.isEmpty())
    qInfo().noquote() << "peer files" << m_transferId << (success ? "complete" : "closed");
  m_transferId.clear();
  m_peer = {};
  Q_EMIT status(message);
  Q_EMIT finished(success, message);
}
void PeerFiles::cancel()
{
  finish(false, tr("直传已取消"));
}
