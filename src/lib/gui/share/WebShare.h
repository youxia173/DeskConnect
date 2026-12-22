// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "WebStream.h"
#include "WindowSource.h"
#include <QDialog>
#include <QPointer>
#include <QScreen>
#include <QTimer>

class QComboBox;
class QLineEdit;
class QSpinBox;
class QLabel;
class QCheckBox;
class QPushButton;
class QListWidget;
class SystemAudio;
class PortalScreen;

class WebShare final : public QDialog
{
public:
  explicit WebShare(QWidget *parent);
  ~WebShare() override;
  static QByteArray encode(QImage image);
  static QImage qr(const QString &url);

private:
  void reload();
  void start();
  void listen();
  void stop(const QString &message);
  void viewers();
  void capture();
  void status();
  void newPin();
  void closeEvent(QCloseEvent *event) override;

  QComboBox *m_network, *m_source;
  QLineEdit *m_pin;
  QSpinBox *m_port;
  QLabel *m_url, *m_state, *m_qr;
  QCheckBox *m_sound;
  QPushButton *m_start, *m_refresh, *m_copy, *m_mute, *m_remove;
  QListWidget *m_list;
  WebStream m_server;
  QList<WindowSource> m_windows;
  QList<QPointer<QScreen>> m_monitors;
  QPointer<QScreen> m_screen;
  QPointer<QDialog> m_banner;
  WindowSource m_window;
  QTimer m_timer;
  SystemAudio *m_audio = nullptr;
  PortalScreen *m_portal = nullptr;
  quint64 m_generation = 0;
  bool m_audioFailed = false;
  bool m_running = false, m_busy = false, m_wayland = false;
};
