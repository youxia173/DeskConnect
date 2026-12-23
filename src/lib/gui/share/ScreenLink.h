// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QJsonObject>
#include <QUdpSocket>
#include <QSet>
#include "VideoDatagrams.h"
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
  void send(char type, const QByteArray &data = {}, qint64 capturedAt = -1);
  bool supportsVideo() const;
  bool usingUdp() const { return m_udpReady; }
  bool lastVideoUdp() const { return m_lastVideoUdp; }
  bool supportsTiming() const { return m_timed; }
  static qint64 nowMs();
  qint64 localCaptureMs() const { return m_localCapture; }
  void sendVideo(const QByteArray &frame, qint64 capturedAt = -1);
  void allowAudience(const QJsonObject &routes);
  void pruneAudience(const QJsonObject &routes);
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
  void joined(ScreenLink *peer);
  void departed(ScreenLink *peer);
  void packet(char type, const QByteArray &data);
  void ended(const QString &reason);

private:
  void incomingConnection(qintptr fd) override;
  void attach(QSslSocket *socket);
  void read();
  void acceptViewer(QSslSocket *s);
  void offerVideo();
  void probeClock();
  void receiveClock(char type, const QByteArray &data);
  void receiveFrame(char type, const QByteArray &frame);
  QByteArray stamp(const QByteArray &frame, qint64 capturedAt) const;
  struct Sample { qint64 at, rtt, offset; };
  QList<Sample> m_samples;
  QTimer m_probe;
  qint64 m_probeSent = -1, m_localCapture = -1;
  bool m_timed = false;
  bool videoControl(char type, const QByteArray &data);
  void readDatagrams();
  void repair();
  void deliver(quint64 id, const QByteArray &bytes);
  QJsonObject m_audience;
  QSet<ScreenLink *> m_peers;
  QSet<QByteArray> m_pins;
  bool m_group = false, m_hello = false;
  QUdpSocket m_udp;
  QTimer m_retry;
  VideoDatagrams m_assembly;
  QByteArray m_key, m_challenge, m_retryFrame;
  quint64 m_sequence = 0;
  quint16 m_port = 0;
  bool m_udpReady = false, m_lastVideoUdp = false;
  int m_repairs = 0;
  void fail(const QString &reason);
  bool matches() const;

  QSslConfiguration m_tls;
  QHostAddress m_remote;
  QByteArray m_pin;
  QSslSocket *m_socket = nullptr;
  QTimer m_timeout;
  bool m_share = false, m_authenticated = false;
};
