// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenInput.h"
#include <QGuiApplication>
#include <QScreen>
#ifdef DC_SHARE_PORTAL
#include "PortalScreen.h"
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(DC_CAPTURE_X11)
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#endif
#ifdef Q_OS_LINUX
#include <xkbcommon/xkbcommon-keysyms.h>
#endif

namespace {
#ifdef Q_OS_WIN
int nativeKey(int k)
{
  if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9') || k == Qt::Key_Space)
    return k;
  if (k >= Qt::Key_F1 && k <= Qt::Key_F12)
    return VK_F1 + k - Qt::Key_F1;
  switch (k) {
  case Qt::Key_Shift:
    return VK_SHIFT;
  case Qt::Key_Control:
    return VK_CONTROL;
  case Qt::Key_Alt:
    return VK_MENU;
  case Qt::Key_Escape:
    return VK_ESCAPE;
  case Qt::Key_Backspace:
    return VK_BACK;
  case Qt::Key_Tab:
  case Qt::Key_Backtab:
    return VK_TAB;
  case Qt::Key_Enter:
  case Qt::Key_Return:
    return VK_RETURN;
  case Qt::Key_Delete:
    return VK_DELETE;
  case Qt::Key_Home:
    return VK_HOME;
  case Qt::Key_End:
    return VK_END;
  case Qt::Key_PageUp:
    return VK_PRIOR;
  case Qt::Key_PageDown:
    return VK_NEXT;
  case Qt::Key_Left:
    return VK_LEFT;
  case Qt::Key_Right:
    return VK_RIGHT;
  case Qt::Key_Up:
    return VK_UP;
  case Qt::Key_Down:
    return VK_DOWN;
  default:
    if (k > 32 && k < 127) {
      const auto mapped = VkKeyScanW(WCHAR(k));
      return mapped == -1 ? 0 : LOBYTE(mapped);
    }
    return 0;
  }
}
#elif defined(Q_OS_LINUX)
int nativeKey(int k)
{
  if (k >= 'A' && k <= 'Z')
    return k + 32;
  if (k >= 32 && k < 127)
    return k;
  if (k >= Qt::Key_F1 && k <= Qt::Key_F12)
    return XKB_KEY_F1 + k - Qt::Key_F1;
  switch (k) {
  case Qt::Key_Shift:
    return XKB_KEY_Shift_L;
  case Qt::Key_Control:
    return XKB_KEY_Control_L;
  case Qt::Key_Alt:
    return XKB_KEY_Alt_L;
  case Qt::Key_Escape:
    return XKB_KEY_Escape;
  case Qt::Key_Backspace:
    return XKB_KEY_BackSpace;
  case Qt::Key_Tab:
  case Qt::Key_Backtab:
    return XKB_KEY_Tab;
  case Qt::Key_Enter:
  case Qt::Key_Return:
    return XKB_KEY_Return;
  case Qt::Key_Delete:
    return XKB_KEY_Delete;
  case Qt::Key_Home:
    return XKB_KEY_Home;
  case Qt::Key_End:
    return XKB_KEY_End;
  case Qt::Key_PageUp:
    return XKB_KEY_Page_Up;
  case Qt::Key_PageDown:
    return XKB_KEY_Page_Down;
  case Qt::Key_Left:
    return XKB_KEY_Left;
  case Qt::Key_Right:
    return XKB_KEY_Right;
  case Qt::Key_Up:
    return XKB_KEY_Up;
  case Qt::Key_Down:
    return XKB_KEY_Down;
  default:
    return 0;
  }
}
#endif
} // namespace

bool ScreenInput::open(PortalScreen *portal)
{
  close();
#ifdef DC_SHARE_PORTAL
  if (portal) {
    m_portal = portal;
    m_open = true;
    return true;
  }
#else
  Q_UNUSED(portal);
#endif
#ifdef Q_OS_WIN
  m_open = true;
#elif defined(DC_CAPTURE_X11)
  if (QGuiApplication::platformName() == "xcb" && qEnvironmentVariable("XDG_SESSION_TYPE") != "wayland") {
    auto *d = XOpenDisplay(nullptr);
    m_display = d;
    int event, error, major, minor;
    m_open = d && XTestQueryExtension(d, &event, &error, &major, &minor);
  }
#endif
  return m_open;
}

#ifdef Q_OS_WIN
bool ScreenInput::submit(INPUT &input)
{
  return SendInput(1, &input, sizeof(input)) == 1;
}
#endif

void ScreenInput::apply(char type, int a, int b, const QRect &geometry)
{
  if (!m_open)
    return;
  const bool down = b == 1;
  if (type == 'K' || type == 'B') {
    if (b != 0 && !down)
      return;
    if (type == 'B' && a != Qt::LeftButton && a != Qt::RightButton && a != Qt::MiddleButton)
      return;
    if (type == 'K' && !(a >= 32 && a < 127) && !(a >= Qt::Key_Escape && a <= Qt::Key_F12))
      return;
    auto &held = type == 'K' ? m_keys : m_buttons;
    if (down == held.contains(a) || (down && held.size() >= 32))
      return;
    if (down)
      held.insert(a);
    else
      held.remove(a);
  }
  if (type == 'D' && ((a == 0 && b == 0) || a < -32768 || a > 32767 || b < -32768 || b > 32767))
    return;
  if (type == 'M' && (geometry.isEmpty() || a < 0 || a > 65535 || b < 0 || b > 65535))
    return;
#ifdef DC_SHARE_PORTAL
  if (m_portal) {
    if (type == 'M') {
      a = qBound(256, a, 65279);
      b = qBound(256, b, 65279);
    }
    m_portal->input(type, type == 'K' ? nativeKey(a) : a, b);
    return;
  }
#endif
#ifdef Q_OS_WIN
  INPUT input{};
  if (type == 'K') {
    const int vk = nativeKey(a);
    if (!vk || (down && (GetAsyncKeyState(vk) & 0x8000))) {
      m_keys.remove(a);
      return;
    }
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = WORD(vk);
    input.ki.wScan = WORD(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    input.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | ((vk >= VK_PRIOR && vk <= VK_DELETE) ? KEYEVENTF_EXTENDEDKEY : 0);
  } else if (type == 'D') {
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    input.mi.dx = a;
    input.mi.dy = b;
  } else if (type == 'M') {
    // The shared display is the primary monitor. Leave the physical seam to the core.
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    input.mi.dx = qBound(256, a, 65279);
    input.mi.dy = qBound(256, b, 65279);
  } else if (type == 'B') {
    input.mi.dwFlags = a == Qt::LeftButton    ? (down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP)
                       : a == Qt::RightButton ? (down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP)
                                              : (down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP);
  } else if (type == 'W') {
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = DWORD(qBound(-1200, a, 1200));
  } else
    return;
  SetLastError(ERROR_SUCCESS);
  if (m_submit(input)) {
    ++m_stats.accepted;
  } else {
    m_stats.error = GetLastError();
    ++m_stats.rejected;
    // A rejected press must not suppress a later press as a duplicate.
    // Retain failed releases so the normal release path can retry them.
    if (type == 'K' || type == 'B') {
      auto &held = type == 'K' ? m_keys : m_buttons;
      if (down)
        held.remove(a);
      else
        held.insert(a);
    }
  }
#elif defined(DC_CAPTURE_X11)
  auto *d = static_cast<Display *>(m_display);
  if (type == 'K') {
    const auto sym = nativeKey(a);
    const auto code = sym ? XKeysymToKeycode(d, sym) : 0;
    if (code)
      XTestFakeKeyEvent(d, code, down, CurrentTime);
  } else if (type == 'D') {
    XTestFakeRelativeMotionEvent(d, a, b, CurrentTime);
  } else if (type == 'M') {
    const auto scale = QGuiApplication::primaryScreen()->devicePixelRatio();
    XTestFakeMotionEvent(
        d, DefaultScreen(d), geometry.x() + qRound(qBound(256, a, 65279) * (geometry.width() * scale - 1) / 65535.0),
        geometry.y() + qRound(qBound(256, b, 65279) * (geometry.height() * scale - 1) / 65535.0), CurrentTime
    );
  } else if (type == 'B') {
    XTestFakeButtonEvent(d, a == Qt::LeftButton ? 1 : a == Qt::RightButton ? 3 : 2, down, CurrentTime);
  } else if (type == 'W' && a) {
    XTestFakeButtonEvent(d, a > 0 ? 4 : 5, True, CurrentTime);
    XTestFakeButtonEvent(d, a > 0 ? 4 : 5, False, CurrentTime);
  }
  XFlush(d);
#endif
}

void ScreenInput::release()
{
  for (auto k : m_keys.values())
    apply('K', k, 0, {});
  for (auto button : m_buttons.values())
    apply('B', button, 0, {});
}

void ScreenInput::close()
{
  release();
#ifdef DC_CAPTURE_X11
  if (m_display)
    XCloseDisplay(static_cast<Display *>(m_display));
#endif
  m_display = nullptr;
  m_portal = nullptr;
  m_open = false;
  m_keys.clear();
  m_buttons.clear();
  m_stats = {};
}
