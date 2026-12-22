// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "WindowTargets.h"
#include <QScreen>
#include <QTransform>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#elif defined(DC_CAPTURE_X11)
#include <xcb/xcb.h>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#endif

namespace capture {
#ifdef Q_OS_WIN
static BOOL CALLBACK collectWindow(HWND hwnd, LPARAM param)
{
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetShellWindow())
    return TRUE;
  const auto styles = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if ((styles & WS_EX_TRANSPARENT) && (styles & WS_EX_LAYERED))
    return TRUE;
  wchar_t name[256]{};
  GetClassNameW(hwnd, name, 256);
  const auto type = QString::fromWCharArray(name);
  if (type == "WorkerW" || type == "Progman" || type == "Shell_TrayWnd" ||
      type == "Shell_SecondaryTrayWnd" || type == "tooltips_class32")
    return TRUE;
  DWORD cloaked = 0;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
    return TRUE;
  RECT r{};
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && !GetWindowRect(hwnd, &r))
    return TRUE;
  reinterpret_cast<QList<QRect> *>(param)->append(QRect(r.left, r.top, r.right - r.left, r.bottom - r.top));
  return TRUE;
}
#elif defined(DC_CAPTURE_X11)
static QList<QRect> x11Frames()
{
  QList<QRect> frames;
  int index = 0;
  std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> connection(xcb_connect(nullptr, &index), xcb_disconnect);
  auto *c = connection.get();
  if (!c || xcb_connection_has_error(c))
    return frames;
  auto it = xcb_setup_roots_iterator(xcb_get_setup(c));
  while (it.rem && index-- > 0)
    xcb_screen_next(&it);
  if (!it.rem)
    return frames;
  const auto root = it.data->root;
  auto atom = [c](const char *name) -> xcb_atom_t {
    auto *reply = xcb_intern_atom_reply(c, xcb_intern_atom(c, 1, std::strlen(name), name), nullptr);
    const auto value = reply ? reply->atom : XCB_ATOM_NONE;
    std::free(reply);
    return value;
  };
  auto property = [c](xcb_window_t w, xcb_atom_t key, xcb_atom_t type) {
    QList<uint32_t> values;
    if (!key)
      return values;
    auto *r = xcb_get_property_reply(c, xcb_get_property(c, 0, w, key, type, 0, 4096), nullptr);
    if (r && r->format == 32 && r->type == type) {
      auto *data = static_cast<uint32_t *>(xcb_get_property_value(r));
      for (uint32_t i = 0; i < r->value_len; ++i)
        values.append(data[i]);
    }
    std::free(r);
    return values;
  };
  const auto windows = property(root, atom("_NET_CLIENT_LIST_STACKING"), XCB_ATOM_WINDOW);
  const auto type = atom("_NET_WM_WINDOW_TYPE");
  const auto desktop = atom("_NET_WM_WINDOW_TYPE_DESKTOP");
  const auto dock = atom("_NET_WM_WINDOW_TYPE_DOCK");
  const auto extents = atom("_NET_FRAME_EXTENTS");
  for (auto i = windows.crbegin(); i != windows.crend(); ++i) {
    const auto w = *i;
    auto *attr = xcb_get_window_attributes_reply(c, xcb_get_window_attributes(c, w), nullptr);
    const bool visible = attr && attr->map_state == XCB_MAP_STATE_VIEWABLE;
    std::free(attr);
    if (!visible)
      continue;
    const auto types = property(w, type, XCB_ATOM_ATOM);
    if (types.contains(desktop) || types.contains(dock))
      continue;
    auto *g = xcb_get_geometry_reply(c, xcb_get_geometry(c, w), nullptr);
    auto *p = xcb_translate_coordinates_reply(c, xcb_translate_coordinates(c, w, root, 0, 0), nullptr);
    if (g && p) {
      QRect frame(p->dst_x, p->dst_y, g->width, g->height);
      const auto borders = property(w, extents, XCB_ATOM_CARDINAL);
      if (borders.size() == 4 && *std::max_element(borders.begin(), borders.end()) < 1024)
        frame.adjust(-int(borders[0]), -int(borders[2]), int(borders[1]), int(borders[3]));
      frames.append(frame);
    }
    std::free(g);
    std::free(p);
  }
  return frames;
}
#endif

QList<QRect> windowTargets(QScreen *screen)
{
  QList<QRect> frames, targets;
  const auto origin = screen->geometry().topLeft();
  const auto scale = screen->devicePixelRatio();
#ifdef Q_OS_WIN
  EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&frames));
#elif defined(DC_CAPTURE_X11)
  frames = x11Frames();
#endif
  // Qt keeps native monitor origins but scales each monitor's local coordinates.
  const QRect bounds(QPoint(), screen->size());
  for (const auto &frame : frames) {
    const auto local = QTransform::fromScale(1 / scale, 1 / scale).mapRect(frame.translated(-origin)) & bounds;
    if (local.width() >= 8 && local.height() >= 8)
      targets.append(local);
  }
  return targets;
}
} // namespace capture
