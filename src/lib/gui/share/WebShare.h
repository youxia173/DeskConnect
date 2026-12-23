// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "WebStream.h"
#include "WindowSource.h"
#include <QAbstractNativeEventFilter>
#include <QDialog>
#include <QDeadlineTimer>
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

class WebShare final : public QDialog, private QAbstractNativeEventFilter
{
  Q_OBJECT
public:
  explicit WebShare(QWidget *parent);
  ~WebShare() override;
  static QImage qr(const QString &url);
  void endSharing();
  void showBanner();

Q_SIGNALS:
  void sharingStatus(const QString &text);
  void emergencyStop();

private:
  void armEscape();
  void disarmEscape();
  bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;
  bool eventFilter(QObject *, QEvent *) override;
  void reload();
  void start();
  void listen();
  void stop(const QString &message);
  void viewers();
  void capture();
  void status();
  void newPin();
  void reject() override;

  QComboBox *m_network, *m_source, *m_quality;
  QLineEdit *m_pin;
  QSpinBox *m_port;
  QLabel *m_url, *m_state, *m_qr;
  QCheckBox *m_sound;
  QPushButton *m_start, *m_refresh, *m_copy, *m_mute, *m_remove;
  QListWidget *m_list;
  WebStream m_server;
  std::shared_ptr<VideoCodec> m_encoder;
#ifdef Q_OS_WIN
  std::shared_ptr<class DesktopDuplication> m_desktop;
#endif
  QDeadlineTimer m_jpegDue;
  QList<WindowSource> m_windows;
  QList<QPointer<QScreen>> m_monitors;
  QPointer<QScreen> m_screen;
  QPointer<QDialog> m_banner;
  WindowSource m_window;
  QTimer m_timer;
  SystemAudio *m_audio = nullptr;
  PortalScreen *m_portal = nullptr;
  quint64 m_generation = 0;
  bool m_globalEscape = false;
  struct xcb_connection_t *m_xcb = nullptr;
  class QSocketNotifier *m_notifier = nullptr;
  bool m_audioFailed = false;
  bool m_running = false, m_busy = false, m_stillBusy = false, m_wayland = false;
};
