// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QElapsedTimer>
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
  };
  QList<Viewer> viewers() const
  {
    return m_live.values();
  }
  int count() const
  {
    return m_live.size();
  }
  int readyViewers() const
  {
    int ready = 0;
    for (auto it = m_live.cbegin(); it != m_live.cend(); ++it)
      if (it.key()->bytesToWrite() <= 65536)
        ++ready;
    return ready;
  }
  void ban(quint64 id);
  void mute(quint64 id);
  qint64 elapsedMs() const { return m_clock.elapsed(); }
  void broadcast(char type, const QByteArray &payload, qint64 capturedAt = -1);
Q_SIGNALS:
  void changed();

private:
  void request(QTcpSocket *s);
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
