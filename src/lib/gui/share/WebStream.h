// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QElapsedTimer>
#include <QProcess>
#include "VideoCodec.h"
#include <QHash>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>

class WebStream final : public QTcpServer
{
  Q_OBJECT
public:
  explicit WebStream(QObject *parent = nullptr);
  ~WebStream() override;
  bool start(QHostAddress ip, int prefix, quint16 port, const QByteArray &pin);
  void stop();
  QString url() const;
  QString invitation() const;
  struct Viewer
  {
    quint64 id;
    QString address;
    bool muted = false;
    bool rtc = false;
    bool negotiating = false;
  };
  QList<Viewer> viewers() const
  {
    return m_live.values();
  }
  int count() const
  {
    return m_live.size();
  }
  bool hasVideoPeers() const;
  bool takeKeyRequest();
  int jpegViewers() const;
  void video(const QByteArray &frame, qint64 capturedAt, bool key);
  void fallbackAll();
  void ban(quint64 id);
  void mute(quint64 id);
  qint64 elapsedMs() const { return m_clock.elapsed(); }
  void broadcast(char type, const QByteArray &payload, qint64 capturedAt = -1);
Q_SIGNALS:
  void changed();

private:
  struct Endpoint
  {
    QProcess *process = nullptr;
    QByteArray token;
    bool answered = false, needKey = true;
  };
  void negotiate(QTcpSocket *socket);
  void drop(QTcpSocket *socket, bool fallback);
  bool command(QTcpSocket *socket, char type, quint32 stamp, const QByteArray &payload);
  void audio(const QByteArray &pcm);
  void request(QTcpSocket *s);
  QHash<QTcpSocket *, Endpoint> m_endpoints;
  std::unique_ptr<WebAudioEncoder> m_opus;
  QByteArray m_pcm;
  qint64 m_samples = 0, m_lastKey = -1000;
  bool m_keyRequested = false;
  void remove(QTcpSocket *s);
  void reply(QTcpSocket *s, QByteArray status, QByteArray body = {});
  QHash<QTcpSocket *, Viewer> m_live;
  QSet<QTcpSocket *> m_clients;
  QSet<QString> m_blocked;
  QHash<QString, QList<qint64>> m_failures;
  QElapsedTimer m_clock;
  int m_prefix = 0;
  QByteArray m_pin, m_ticket;
  quint64 m_next = 1;
};
