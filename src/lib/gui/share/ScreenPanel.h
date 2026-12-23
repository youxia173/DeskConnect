// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "ScreenInput.h"
#include "VideoCodec.h"
#include "ScreenLink.h"
#include "ScreenView.h"
#include <QElapsedTimer>
#include <QDeadlineTimer>
#include <QPointer>
#include <QScreen>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QCheckBox;
class QDialog;

class ScreenPanel final : public QWidget
{
  Q_OBJECT
public:
  explicit ScreenPanel(QWidget *parent);
  ~ScreenPanel() override;
  void routes(const QByteArray &json);
  void screenOffer(const QByteArray &json);
  void crossing(bool active);
  void reset();
  void crossGameChanged(bool enabled);
  static QImage decode(QByteArray data);

Q_SIGNALS:
  void announceScreen(bool active);
  void gameShortcutChanged();

private:
  friend class ScreenShareTests;
  class QKeySequenceEdit *m_gameEdit;
  QLabel *m_gameState;
  QComboBox *m_gameMode;
  gameMouse::CaptureProbe m_captureProbe;
  QTimer m_captureTimer;
  bool m_crossGame = false;
#ifdef Q_OS_WIN
  std::shared_ptr<class DesktopDuplication> m_desktop;
  static QImage capturePrimaryDesktop();
  bool captionClick(WId target, QPoint position, bool down);
  int m_captionHit = 0;
#endif
  void start(bool share);
  void openLink();
  void finish(const QString &reason);
  void receive(char type, const QByteArray &data);
  void capture();
  void sendFrame(const QByteArray &bytes, qint64 capturedAt);
  struct ViewerState
  {
    bool waiting = false, video = false, needsKey = true;
    QByteArray pending;
    qint64 pendingAt = -1;
  };
  struct Images
  {
    QByteArray h264, jpeg, legacy;
    qint64 capturedAt = -1;
    bool key = false;
  };
  void joinViewer(ScreenLink *peer);
  void distribute(const Images &images);
  QHash<ScreenLink *, ViewerState> m_viewers;
  QJsonObject m_audience;
  QDeadlineTimer m_jpegDue;
  bool m_group = false, m_video = false, m_restart = false;
  std::shared_ptr<VideoCodec> m_codec;
  bool groupSelected() const;
  QByteArray m_nextFrame;
  qint64 m_nextCapture = -1;
  QElapsedTimer m_ackClock, m_queuedClock;
  void sendInput(char type, int a, int b);
  void releaseRemoteInput();
  void updateAccess();
  void refresh();
  void withdrawOffer();
  void refreshOffers();
  void expireOffers();
  QHash<QString, QDeadlineTimer> m_offers;
  QTimer m_announceTimer, m_offerExpiry;
  void trace(const QString &event);
  QTimer m_diagnostics;
  QElapsedTimer m_phase;
  quint64 m_relativeCount = 0;
  qint64 m_relativeX = 0, m_relativeY = 0;
  quint64 m_frames = 0, m_inputs = 0, m_blocked = 0, m_releases = 0;
  qint64 m_maxWork = 0, m_maxAck = 0;
  QJsonObject m_routes, m_route;
  QString m_target;
  class WebShare *m_web = nullptr;
  QComboBox *m_devices, *m_quality, *m_releaseKey;
  QLabel *m_status;
  QPushButton *m_share, *m_watch, *m_stop;
  QCheckBox *m_allow;
  QPointer<QDialog> m_banner;
  QPointer<QLabel> m_indicator;
  QPointer<ScreenView> m_view;
  QPointer<QScreen> m_screen;
  PortalScreen *m_portal = nullptr;
  ScreenLink m_link;
  ScreenInput m_input;
  QTimer m_timer;
  quint64 m_generation = 0;
  bool m_serving = false, m_ready = false, m_control = false, m_crossing = false;
  bool m_busy = false, m_ack = false;
};
