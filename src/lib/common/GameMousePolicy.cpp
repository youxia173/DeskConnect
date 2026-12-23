// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "GameMousePolicy.h"
#include <QByteArray>
#include <QtGlobal>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(DC_GAME_XFIXES)
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#endif

void gameMouse::CaptureProbe::reset()
{
#ifdef DC_GAME_XFIXES
  if (m_display)
    XCloseDisplay(static_cast<Display *>(m_display));
#endif
  m_display = nullptr;
  m_tried = false;
  m_active = false;
  m_changes = m_ticks = 0;
}

bool gameMouse::CaptureProbe::detect()
{
#ifdef Q_OS_WIN
  CURSORINFO cursor{sizeof(CURSORINFO)};
  HWND foreground = GetForegroundWindow();
  if (!foreground || IsIconic(foreground) || !GetCursorInfo(&cursor) || cursor.flags != 0)
    return false;
  GUITHREADINFO info{sizeof(GUITHREADINFO)};
  const auto thread = GetWindowThreadProcessId(foreground, nullptr);
  if (!thread || !GetGUIThreadInfo(thread, &info) || (info.flags & (GUI_INMENUMODE | GUI_INMOVESIZE)))
    return false;
  if (info.hwndCapture && GetAncestor(info.hwndCapture, GA_ROOT) == GetAncestor(foreground, GA_ROOT))
    return true;
  RECT clip{}, window{};
  if (!GetClipCursor(&clip) || !GetWindowRect(foreground, &window))
    return false;
  const bool constrained = clip.right - clip.left < GetSystemMetrics(SM_CXVIRTUALSCREEN) ||
                           clip.bottom - clip.top < GetSystemMetrics(SM_CYVIRTUALSCREEN);
  const bool dragging = (GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000;
  return PtInRect(&window, cursor.ptScreenPos) && (constrained || dragging);
#elif defined(DC_GAME_XFIXES)
  // X11 does not expose another client's grab owner. Never attempt a grab to test it.
  if (!m_tried) {
    m_tried = true;
    if (qgetenv("XDG_SESSION_TYPE") == "wayland" || qgetenv("DISPLAY").isEmpty())
      return false;
    auto *d = XOpenDisplay(nullptr);
    int event = 0, error = 0;
    if (d && XFixesQueryExtension(d, &event, &error))
      m_display = d;
    else if (d)
      XCloseDisplay(d);
  }
  auto *d = static_cast<Display *>(m_display);
  if (!d)
    return false;
  Window root, child;
  int x, y, wx, wy;
  unsigned mask = 0;
  if (!XQueryPointer(d, DefaultRootWindow(d), &root, &child, &x, &y, &wx, &wy, &mask) ||
      !(mask & (Button2Mask | Button3Mask)))
    return false;
  auto *image = XFixesGetCursorImage(d);
  if (!image)
    return false;
  const auto pixels = unsigned(image->width) * image->height;
  bool invisible = pixels > 0 && pixels <= 1024 * 1024;
  for (unsigned i = 0; invisible && i < pixels; ++i)
    invisible = (image->pixels[i] & 0xff000000UL) == 0;
  XFree(image);
  return invisible;
#else
  return false;
#endif
}
