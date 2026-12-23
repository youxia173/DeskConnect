// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenView.h"
#include "ScreenLink.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QCursor>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QWheelEvent>
#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
namespace {
constexpr int releaseId = 0x4d49;
}
#endif

ScreenView::ScreenView(QKeySequence releaseKey)
    : m_releaseKey(releaseKey),
      m_strip(new QWidget(this)),
      m_control(new QCheckBox(tr("控制键鼠"), m_strip))
{
  setFocusPolicy(Qt::StrongFocus);
  setMouseTracking(true);
  setMinimumSize(380, 240);
  resize(960, 600);
  auto *layout = new QHBoxLayout(m_strip);
  layout->setContentsMargins(10, 4, 10, 4);
  m_control->setFocusPolicy(Qt::NoFocus);
  m_control->setEnabled(false);
  layout->addWidget(m_control);
  m_gameLabel = new QLabel;
  m_gameLabel->setObjectName("gameMouseIndicator");
  layout->addWidget(m_gameLabel);
  layout->addStretch();
  m_latency = new QLabel(m_strip);
  m_latency->setObjectName("screenLatency");
  m_latency->setAlignment(Qt::AlignCenter);
  m_latency->setMinimumWidth(fontMetrics().horizontalAdvance(tr("延迟 999 ms")) + 16);
  layout->addWidget(m_latency);
  connect(&m_latencyTimer, &QTimer::timeout, this, &ScreenView::updateLatency);
  enableLatency(false);
  auto *full = new QPushButton(tr("全屏 · F11"));
  auto *stop = new QPushButton(tr("结束查看"));
  for (auto *button : {full, stop}) {
    layout->addWidget(button);
    button->setFocusPolicy(Qt::NoFocus);
  }
  m_strip->setAutoFillBackground(true);
  m_expiry.setSingleShot(true);
  connect(&m_expiry, &QTimer::timeout, this, [this] { reportCapture(false); });
  connect(m_control, &QCheckBox::toggled, this, [this](bool on) {
    m_autoPending = false;
    if (on) {
      setFocus();
      setGameMouse(m_policy.begin(m_gameSupported && !m_gameKey.isEmpty() ? m_mode : gameMouse::Mode::Manual));
    } else {
      m_expiry.stop();
      m_policy.begin(gameMouse::Mode::Manual);
      setGameMouse(false);
      releaseInput();
    }
    m_gameLabel->setVisible(on && !m_gameKey.isEmpty());
#ifdef Q_OS_WIN
    updateReleaseHotkey();
#endif
  });
  connect(full, &QPushButton::clicked, this, [this] { isFullScreen() ? showNormal() : showFullScreen(); });
  connect(stop, &QPushButton::clicked, this, &QWidget::close);
}

#ifdef Q_OS_WIN
void ScreenView::updateReleaseHotkey()
{
  // Alt+Esc normally switches Windows tasks. Reserve it only during active control.
  if (QGuiApplication::platformName() != QStringLiteral("windows"))
    return;
  const auto hwnd = reinterpret_cast<HWND>(internalWinId());
  const bool want = hwnd && isActiveWindow() && hasFocus() && m_control->isChecked() &&
                    m_releaseKey == QKeySequence(Qt::ALT | Qt::Key_Escape);
  if (want && !m_registered) {
    m_registered = RegisterHotKey(hwnd, releaseId, MOD_ALT | MOD_NOREPEAT, VK_ESCAPE);
    if (!m_registered) {
      const auto error = GetLastError();
      qWarning() << "Screen sharing: Alt+Esc unavailable, using window key events" << error;
    }
  } else if (!want && m_registered) {
    if (hwnd)
      UnregisterHotKey(hwnd, releaseId);
    m_registered = false;
  }
}

bool ScreenView::nativeEvent(const QByteArray &type, void *message, qintptr *result)
{
  auto *msg = static_cast<MSG *>(message);
  if (m_rawMouse && m_gameMouse && msg->message == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(msg->wParam) == RIM_INPUT) {
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    const auto bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, &raw, &size,
                                       sizeof(RAWINPUTHEADER));
    if (bytes != UINT(-1) && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
        raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
      relativeMotion(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
    // Let Qt/DefWindowProc perform foreground WM_INPUT cleanup.
  }
  if (msg->message == WM_HOTKEY && msg->wParam == releaseId && m_registered) {
    m_control->setChecked(false);
    if (result)
      *result = 0;
    return true;
  }
  return QWidget::nativeEvent(type, message, result);
}
#endif

ScreenView::~ScreenView()
{
  setGameMouse(false);
}

void ScreenView::reportCapture(bool captured)
{
  if (!m_control->isChecked() || !m_gameSupported || m_gameKey.isEmpty() || m_mode != gameMouse::Mode::Smart)
    return;
  if (captured)
    m_expiry.start(1600);
  else
    m_expiry.stop();
  // Do not send releaseInput here: the held right/middle button belongs to the drag.
  setGameMouse(m_policy.report(captured));
}

void ScreenView::configureGame(const QKeySequence &shortcut, bool supported, gameMouse::Mode mode)
{
  m_mode = mode;
  m_gameKey = shortcut;
  m_gameSupported = supported;
  m_gameLabel->setText(supported ? tr("游戏鼠标 · %1").arg(shortcut.toString(QKeySequence::NativeText))
                                 : tr("游戏鼠标需更新对端"));
  m_gameLabel->setVisible(m_control->isChecked() && !shortcut.isEmpty());
}

void ScreenView::setGameMouse(bool enabled)
{
  if (enabled == m_gameMouse)
    return;
  m_gameMouse = enabled;
  if (enabled) {
    m_moves = m_dx = m_dy = 0;
    m_recenter.invalidate();
    m_savedCursor = QCursor::pos();
    m_haveMouseOrigin = false;
    if (QGuiApplication::platformName() != "offscreen") {
      grabMouse(Qt::BlankCursor);
      setCursor(Qt::BlankCursor);
    }
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == "windows") {
      // Never steal another component's raw-input registration.
      UINT count = 0;
      if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) != UINT(-1)) {
        QList<RAWINPUTDEVICE> devices;
        devices.resize(count);
        const bool available = !count ||
            (GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) != UINT(-1) &&
             std::none_of(devices.cbegin(), devices.cend(), [](const auto &d) {
               return d.usUsagePage == 1 && d.usUsage == 2;
             }));
        RAWINPUTDEVICE mouse{1, 2, 0, reinterpret_cast<HWND>(winId())};
        m_rawMouse = available && RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
      }
      qInfo() << "GameMouse viewer raw mouse" << m_rawMouse;
    }
#endif
    m_gameLabel->setText(tr("游戏鼠标已开启 · %1 退出").arg(m_gameKey.toString(QKeySequence::NativeText)));
    qInfo("GameMouse viewer on: relative motion only");
  } else {
#ifdef Q_OS_WIN
    if (m_rawMouse) {
      RAWINPUTDEVICE mouse{1, 2, RIDEV_REMOVE, nullptr};
      if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        qWarning() << "GameMouse: raw mouse cleanup failed" << GetLastError();
      m_rawMouse = false;
    }
#endif
    if (mouseGrabber() == this)
      releaseMouse();
    unsetCursor();
    const auto platform = QGuiApplication::platformName();
    if (isActiveWindow() && hasFocus() && (platform == "windows" || platform == "xcb"))
      QCursor::setPos(m_savedCursor);
    configureGame(m_gameKey, m_gameSupported, m_mode);
    qInfo() << "GameMouse viewer off: relative packets" << m_moves << "total" << m_dx << m_dy;
  }
}

void ScreenView::relativeMotion(int dx, int dy)
{
  if (!m_gameMouse || !m_control->isChecked() || (!dx && !dy))
    return;
  dx = qBound(-32768, dx, 32767);
  dy = qBound(-32768, dy, 32767);
  ++m_moves;
  m_dx += dx;
  m_dy += dy;
  Q_EMIT input('D', dx, dy);
}

void ScreenView::startIfAuthorized()
{
  // Permission updates after a manual release must never re-arm the viewer.
  if (m_autoPending && m_control->isEnabled() && hasFrame() && isActiveWindow())
    m_control->setChecked(true);
}

void ScreenView::allowControl(bool allowed)
{
  if (!allowed)
    m_control->setChecked(false);
  m_control->setEnabled(allowed);
  m_control->setText(
      allowed ? tr("控制键鼠 · %1 释放").arg(m_releaseKey.toString(QKeySequence::NativeText)) : tr("仅查看")
  );
  startIfAuthorized();
  m_strip->resize(width(), m_strip->sizeHint().height());
}

void ScreenView::enableLatency(bool available)
{
  m_newFrame = false;
  m_pendingCapture = m_latencyMs = -1;
  m_lastDraw.invalidate();
  m_latencyTimer.stop();
  if (available)
    m_latencyTimer.start(300);
  m_latency->setToolTip(available ? tr("从共享端采集到本机绘制的估算延迟。绿色 ≤ 50 ms，黄色 51–100 ms，红色 > 100 ms。")
                                  : tr("双方都更新后可显示画面延迟"));
  updateLatency();
}

void ScreenView::updateLatency()
{
  const bool stale = m_lastDraw.isValid() && m_lastDraw.elapsed() > 3000;
  const auto ms = stale ? -1 : m_latencyMs;
  const QString color = ms < 0 ? "#c2c9d4" : ms <= 50 ? "#65e4a2" : ms <= 100 ? "#ffd36a" : "#ff8585";
  if (m_latency->property("latencyColor").toString() != color) {
    m_latency->setProperty("latencyColor", color);
    m_latency->setStyleSheet(QStringLiteral("QLabel#screenLatency { background:#171c26; color:%1;"
                                           "border-radius:4px; padding:2px 6px; font-weight:600; }").arg(color));
  }
  m_latency->setText(stale ? tr("等待画面") : ms < 0 ? tr("延迟 --") : tr("延迟 %1 ms").arg(ms));
}

void ScreenView::display(const QImage &image, const QString &format, qint64 capturedAt)
{
  m_newFrame = m_latencyTimer.isActive();
  m_pendingCapture = capturedAt;
  if (m_image.isNull()) {
    m_title = windowTitle();
    m_rate.start();
  }
  ++m_drawn;
  const auto elapsed = m_rate.elapsed();
  if (m_image.size() != image.size() || elapsed >= 1000) {
    QString title = tr("%1 · %2 × %3").arg(m_title).arg(image.width()).arg(image.height());
    if (!format.isEmpty())
      title += " · " + format;
    if (elapsed >= 1000) {
      title += tr(" · %1 FPS").arg(qRound(m_drawn * 1000.0 / elapsed));
      m_drawn = 0;
      m_rate.restart();
    }
    setWindowTitle(title);
  }
  m_image = image;
  startIfAuthorized();
  update();
}

QRect ScreenView::fit(QSize source, QRect target)
{
  if (source.isEmpty() || target.isEmpty())
    return {};
  QRect result(QPoint(), source.scaled(target.size(), Qt::KeepAspectRatio));
  result.moveCenter(target.center());
  return result;
}

QPoint ScreenView::normalized(QRect area, QPoint p)
{
  return {
      qRound(65535.0 * qBound(0, p.x() - area.x(), area.width() - 1) / qMax(1, area.width() - 1)),
      qRound(65535.0 * qBound(0, p.y() - area.y(), area.height() - 1) / qMax(1, area.height() - 1))
  };
}

void ScreenView::resizeEvent(QResizeEvent *)
{
  const int h = m_strip->sizeHint().height();
  m_strip->setGeometry(0, 0, width(), h);
  setContentsMargins(0, h, 0, 0);
}

void ScreenView::paintEvent(QPaintEvent *)
{
  QPainter p(this);
  p.fillRect(rect(), QColor("#090a0e"));
  if (!m_image.isNull()) {
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(fit(m_image.size(), contentsRect()), m_image);
    // Repaints caused by a resize or focus change are not new frames.
    if (m_newFrame) {
      m_latencyMs = m_pendingCapture < 0 ? -1 : qMax(qint64(0), ScreenLink::nowMs() - m_pendingCapture);
      m_newFrame = false;
      m_lastDraw.start();
    }
  }
}

void ScreenView::releaseInput()
{
  m_drag = false;
  Q_EMIT input('R', 0, 0);
}

void ScreenView::closeEvent(QCloseEvent *event)
{
  event->accept();
  Q_EMIT dismissed();
}

bool ScreenView::event(QEvent *event)
{
  const auto type = event->type();
  if (type == QEvent::WindowDeactivate || type == QEvent::FocusOut || type == QEvent::Hide) {
    m_autoPending = false;
    m_control->setChecked(false);
  }
  if (type == QEvent::WindowActivate || type == QEvent::FocusIn) {
    startIfAuthorized();
#ifdef Q_OS_WIN
    updateReleaseHotkey();
#endif
  }
  if (type == QEvent::ShortcutOverride && m_control->isChecked()) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->keyCombination() == m_releaseKey[0] ||
        (!m_gameKey.isEmpty() && key->keyCombination() == m_gameKey[0])) {
      event->accept();
      return true;
    }
  }
  if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (m_consumedKey && key->key() == m_consumedKey && (type == QEvent::KeyRelease || key->isAutoRepeat())) {
      if (!key->isAutoRepeat())
        m_consumedKey = 0;
      return true;
    }
    if (type == QEvent::KeyPress && m_control->isChecked() && !m_gameKey.isEmpty() &&
        key->keyCombination() == m_gameKey[0]) {
      if (!key->isAutoRepeat()) {
        m_consumedKey = key->key();
        if (m_gameSupported) {
          const bool enable = m_policy.toggle();
          releaseInput();
          if (m_control->isChecked() && isVisible())
            setGameMouse(enable);
        }
      }
      return true;
    }
    if (type == QEvent::KeyPress && m_control->isChecked() && key->keyCombination() == m_releaseKey[0]) {
      m_control->setChecked(false);
      return true;
    }
    if (key->key() == Qt::Key_F11 ||
        (key->key() == Qt::Key_Escape && !m_control->isChecked() && key->modifiers() == Qt::NoModifier)) {
      if (type == QEvent::KeyPress && !key->isAutoRepeat()) {
        if (isFullScreen())
          showNormal();
        else if (key->key() == Qt::Key_F11)
          showFullScreen();
      }
      return true;
    }
    if (m_control->isChecked() && !m_image.isNull()) {
      if (!key->isAutoRepeat())
        Q_EMIT input('K', key->key(), type == QEvent::KeyPress);
      return true;
    }
  }
  if ((type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease || type == QEvent::MouseButtonDblClick ||
       type == QEvent::MouseMove || type == QEvent::Wheel) &&
      m_control->isChecked() && !m_image.isNull()) {
    const auto pos = static_cast<QSinglePointEvent *>(event)->position().toPoint();
    const auto area = fit(m_image.size(), contentsRect());
    if (m_gameMouse) {
      if (type == QEvent::MouseMove) {
        if (m_recenter.isValid()) {
          // Ignore queued positions from before the warp. Never turn the recenter into camera motion.
          if (m_recenter.elapsed() < 50 && (pos - m_lastMouse).manhattanLength() > 32)
            return true;
          m_recenter.invalidate();
          m_lastMouse = pos;
          return true;
        }
        // The first position after capture can be a stale desktop/warp event.
        // Native raw input already supplies deltas and bypasses this fallback.
        const auto delta = m_haveMouseOrigin ? pos - m_lastMouse : QPoint();
        m_haveMouseOrigin = true;
        m_lastMouse = pos;
#ifdef Q_OS_WIN
        if (!m_rawMouse)
#endif
          relativeMotion(delta.x(), delta.y());
        const auto platform = QGuiApplication::platformName();
        if ((platform == "windows" || platform == "xcb") && !area.isEmpty() &&
            !area.adjusted(16, 16, -16, -16).contains(pos)) {
          m_lastMouse = area.center();
          m_recenter.start();
          QCursor::setPos(mapToGlobal(m_lastMouse));
        }
      } else if (type == QEvent::Wheel) {
        Q_EMIT input('W', static_cast<QWheelEvent *>(event)->angleDelta().y(), 0);
      } else {
        m_drag = static_cast<QMouseEvent *>(event)->buttons() != Qt::NoButton;
        Q_EMIT input('B', int(static_cast<QMouseEvent *>(event)->button()), type != QEvent::MouseButtonRelease);
      }
      return true;
    }
    if (area.isEmpty() || (!area.contains(pos) && !m_drag))
      return true;
    const auto pt = normalized(area, pos);
    Q_EMIT input('M', pt.x(), pt.y());
    if (type == QEvent::Wheel)
      Q_EMIT input('W', static_cast<QWheelEvent *>(event)->angleDelta().y(), 0);
    else if (type != QEvent::MouseMove) {
      auto *mouse = static_cast<QMouseEvent *>(event);
      m_drag = mouse->buttons() != Qt::NoButton;
      Q_EMIT input('B', int(mouse->button()), type != QEvent::MouseButtonRelease);
    }
    return true;
  }
  return QWidget::event(event);
}
