// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QJsonObject>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTcpServer>
#include <QTimer>

class ScreenLink final : public QTcpServer
{
  Q_OBJECT
public:
  using QTcpServer::QTcpServer;
  bool start(const QJsonObject &route, const QString &pem, bool share);
  void stop();
  void send(char type, const QByteArray &data = {});
  bool supportsHighResolution() const;
  bool supportsRelativeMouse() const;
  bool supportsGameCapture() const;
  bool active() const
  {
    return isListening() || m_socket;
  }
  static constexpr quint16 port = 24809;

Q_SIGNALS:
  void ready();
  void packet(char type, const QByteArray &data);
  void ended(const QString &reason);

private:
  void incomingConnection(qintptr fd) override;
  void attach(QSslSocket *socket);
  void read();
  void fail(const QString &reason);
  bool matches() const;

  QSslConfiguration m_tls;
  QHostAddress m_remote;
  QByteArray m_pin;
  QSslSocket *m_socket = nullptr;
  QTimer m_timeout;
  bool m_share = false, m_authenticated = false;
};
