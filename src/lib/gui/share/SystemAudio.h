// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QThread>
#include <atomic>

class SystemAudio final : public QThread
{
  Q_OBJECT
public:
  ~SystemAudio() override;
  void stop();
  void consumed()
  {
    --m_pending;
  }
Q_SIGNALS:
  void samples(const QByteArray &pcm);
  void failed();

private:
  void run() override;
  void publish(QByteArray pcm);
  std::atomic_int m_pending{0};
};
