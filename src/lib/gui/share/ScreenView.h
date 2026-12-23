// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QCheckBox>
#include <QImage>
#include <QElapsedTimer>
#include <QKeySequence>
#include <QWidget>
#include <QTimer>
#include "common/GameMousePolicy.h"

class ScreenView final : public QWidget
{
  Q_OBJECT
public:
  explicit ScreenView(QKeySequence releaseKey = QKeySequence(Qt::ALT | Qt::Key_Escape));
  ~ScreenView() override;
  void configureGame(const QKeySequence &shortcut, bool supported, gameMouse::Mode mode = gameMouse::Mode::Smart);
  void reportCapture(bool captured);
  void enableLatency(bool available);
  void display(const QImage &image, const QString &format = {}, qint64 capturedAt = -1);
  bool hasFrame() const
  {
    return !m_image.isNull();
  }
  void allowControl(bool allowed);
  void releaseControl() { m_control->setChecked(false); }
  static QRect fit(QSize source, QRect target);
  static QPoint normalized(QRect area, QPoint p);

Q_SIGNALS:
  void input(char type, int a, int b);
  void dismissed();

protected:
  bool event(QEvent *event) override;
#ifdef Q_OS_WIN
  bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif
  void paintEvent(QPaintEvent *) override;
  void resizeEvent(QResizeEvent *) override;
  void closeEvent(QCloseEvent *) override;

private:
  void setGameMouse(bool enabled);
  void relativeMotion(int dx, int dy);
  QKeySequence m_gameKey;
  class QLabel *m_gameLabel;
  gameMouse::Mode m_mode = gameMouse::Mode::Smart;
  gameMouse::Policy m_policy;
  QTimer m_expiry;
  bool m_gameSupported = false;
  bool m_gameMouse = false;
  int m_consumedKey = 0;
  QElapsedTimer m_recenter;
  bool m_haveMouseOrigin = false;
  QPoint m_lastMouse;
  QPoint m_savedCursor;
  quint64 m_moves = 0;
  qint64 m_dx = 0, m_dy = 0;
  void startIfAuthorized();
  bool m_autoPending = true;
  const QKeySequence m_releaseKey;
#ifdef Q_OS_WIN
  void updateReleaseHotkey();
  bool m_registered = false;
  bool m_rawMouse = false;
#endif
  void updateLatency();
  class QLabel *m_latency;
  QTimer m_latencyTimer;
  QElapsedTimer m_lastDraw;
  bool m_newFrame = false;
  qint64 m_pendingCapture = -1, m_latencyMs = -1;
  QString m_title;
  QElapsedTimer m_rate;
  int m_drawn = 0;
  QImage m_image;
  QWidget *m_strip;
  QCheckBox *m_control;
  bool m_drag = false;
  void releaseInput();
};
