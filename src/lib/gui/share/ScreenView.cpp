// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenView.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QWheelEvent>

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
  layout->addStretch();
  auto *full = new QPushButton(tr("全屏 · F11"));
  auto *stop = new QPushButton(tr("结束查看"));
  for (auto *button : {full, stop}) {
    layout->addWidget(button);
    button->setFocusPolicy(Qt::NoFocus);
  }
  m_strip->setAutoFillBackground(true);
  connect(m_control, &QCheckBox::toggled, this, [this](bool on) {
    m_autoPending = false;
    if (on)
      setFocus();
    else
      releaseInput();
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
  if (msg->message == WM_HOTKEY && msg->wParam == releaseId && m_registered) {
    m_control->setChecked(false);
    if (result)
      *result = 0;
    return true;
  }
  return QWidget::nativeEvent(type, message, result);
}
#endif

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

void ScreenView::display(const QImage &image)
{
  if (m_image.size() != image.size()) {
    if (m_image.isNull())
      m_title = windowTitle();
    setWindowTitle(tr("%1 · %2 × %3").arg(m_title).arg(image.width()).arg(image.height()));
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
    if (key->keyCombination() == m_releaseKey[0]) {
      event->accept();
      return true;
    }
  }
  if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
    auto *key = static_cast<QKeyEvent *>(event);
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
