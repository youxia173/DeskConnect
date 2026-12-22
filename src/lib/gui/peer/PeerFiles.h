// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTcpServer>
#include "filetransfer/ReceiveDirectory.h"
#include <QTimer>
#include <memory>

// Explicit user-initiated file batches only. The core supplies the authenticated
// membership snapshot; all file bytes stay on this independent TLS socket.
class PeerFiles : public QTcpServer
{
  Q_OBJECT
public:
  using QTcpServer::QTcpServer;
  quint16
  start(const QHostAddress &address, const QString &pem, const QString &directory, quint64 limit, quint64 rate = 0);
  void stop();
  void updateRoster(const QByteArray &json);
  QString hostName() const
  {
    return m_host;
  }
  QStringList recipients() const
  {
    return m_peers.keys();
  }
  QString sessionFor(const QString &name) const
  {
    return m_peers.value(name)["session"].toString();
  }
  bool busy() const
  {
    return m_socket != nullptr;
  }
  void send(const QString &name, const QString &session, const QStringList &paths);
  void respond(const QString &invitation, bool accept);
  void cancel();
Q_SIGNALS:
  void rosterChanged();
  void invitation(const QString &id, const QString &sender, const QStringList &names, qint64 bytes);
  void status(const QString &message);
  void finished(bool success, const QString &message);

protected:
  void incomingConnection(qintptr descriptor) override;

private:
  enum class Step
  {
    Offer,
    Decision,
    User,
    Token,
    Receive,
    Send,
    Receipt
  };
  void attach(QSslSocket *socket, bool outgoing);
  void encrypted();
  void read();
  bool control(const QJsonObject &object);
  bool manifest(const QJsonArray &files);
  void writeControl(const QJsonObject &object);
  void receiveBody();
  void sendBody();
  void finish(bool success, const QString &message, bool flush = false);
  void later(void (PeerFiles::*fn)(), int ms = 0);
  void deadline(int ms);
  bool onLink(const QHostAddress &address) const;

  QMap<QString, QJsonObject> m_peers;
  QJsonObject m_peer;
  QSslConfiguration m_tls;
  QSslSocket *m_socket = nullptr;
  int m_delay = 1;
  QString m_transferId, m_host, m_directory, m_self, m_token, m_invite;
  quint64 m_limit = 0;
  bool m_outgoing = false;
  Step m_step = Step::Offer;
  QStringList m_paths, m_names;
  QList<qint64> m_sizes;
  int m_index = 0;
  qint64 m_remaining = 0, m_total = 0;
  QFile m_file;
  QCryptographicHash m_digest{QCryptographicHash::Sha256};
  std::unique_ptr<deskflow::ReceiveDirectory> m_temp;
  QTimer m_timeout;
};
