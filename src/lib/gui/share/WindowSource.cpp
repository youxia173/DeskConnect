// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "WindowSource.h"
#include <QCoreApplication>
#include <cstring>
#ifdef Q_OS_WIN
#include <dwmapi.h>
#include <windows.h>
namespace {
bool available(HWND window, DWORD expected)
{
  DWORD pid = 0, cloaked = 0;
  GetWindowThreadProcessId(window, &pid);
  return pid && pid == expected && pid != GetCurrentProcessId() && IsWindowVisible(window) && !IsIconic(window) &&
         !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) && window != GetShellWindow() &&
         (FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked);
}

BOOL CALLBACK collect(HWND window, LPARAM param)
{
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  wchar_t name[256]{};
  if (available(window, pid) && GetWindowTextW(window, name, 256) > 0)
    reinterpret_cast<QList<WindowSource> *>(param)->append(
        WindowSource{QString::fromWCharArray(name).simplified(), reinterpret_cast<quintptr>(window), pid}
    );
  return TRUE;
}
} // namespace

QList<WindowSource> WindowSource::list()
{
  QList<WindowSource> windows;
  EnumWindows(collect, reinterpret_cast<LPARAM>(&windows));
  return windows;
}

QImage WindowSource::grab() const
{
  auto window = reinterpret_cast<HWND>(id);
  RECT r{};
  if (!available(window, pid) || !GetWindowRect(window, &r) || IsHungAppWindow(window))
    return {};
  const int w = r.right - r.left, h = r.bottom - r.top;
  if (w <= 0 || h <= 0 || qint64(w) * h > 24000000)
    return {};
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = w;
  info.bmiHeader.biHeight = -h;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  auto dc = CreateCompatibleDC(nullptr);
  if (!dc)
    return {};
  void *bits = nullptr;
  auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  QImage image;
  if (bitmap && bits) {
    auto old = SelectObject(dc, bitmap);
    std::memset(bits, 0, size_t(w) * h * 4);
    if (PrintWindow(window, dc, 2) && available(window, pid)) {
      GdiFlush();
      image = QImage(static_cast<uchar *>(bits), w, h, QImage::Format_RGB32).copy();
    }
    SelectObject(dc, old);
  }
  if (bitmap)
    DeleteObject(bitmap);
  DeleteDC(dc);
  return image;
}
#elif defined(DC_WEB_XCOMPOSITE)
#include <cstring>
#include <memory>
#include <xcb/composite.h>
namespace {
struct Connection
{
  int index = 0;
  xcb_connection_t *c = xcb_connect(nullptr, &index);
  ~Connection()
  {
    if (c)
      xcb_disconnect(c);
  }
  bool valid() const
  {
    return c && !xcb_connection_has_error(c);
  }
  QByteArray property(xcb_window_t w, const char *key, xcb_atom_t type)
  {
    auto *atom = xcb_intern_atom_reply(c, xcb_intern_atom(c, 1, std::strlen(key), key), nullptr);
    if (!atom)
      return {};
    auto *result = xcb_get_property_reply(c, xcb_get_property(c, 0, w, atom->atom, type, 0, 2048), nullptr);
    std::free(atom);
    if (!result)
      return {};
    QByteArray data(static_cast<char *>(xcb_get_property_value(result)), xcb_get_property_value_length(result));
    std::free(result);
    return data;
  }
  quint32 process(xcb_window_t w)
  {
    const auto bytes = property(w, "_NET_WM_PID", XCB_ATOM_CARDINAL);
    quint32 pid = 0;
    if (bytes.size() == 4)
      std::memcpy(&pid, bytes.constData(), 4);
    return pid;
  }
};
} // namespace

QList<WindowSource> WindowSource::list()
{
  Connection x;
  if (!x.valid())
    return {};
  auto it = xcb_setup_roots_iterator(xcb_get_setup(x.c));
  while (it.rem && x.index-- > 0)
    xcb_screen_next(&it);
  if (!it.rem)
    return {};
  const auto list = x.property(it.data->root, "_NET_CLIENT_LIST_STACKING", XCB_ATOM_WINDOW);
  QList<WindowSource> windows;
  for (int i = int(list.size()) - 4; i >= 0; i -= 4) {
    xcb_window_t window;
    std::memcpy(&window, list.constData() + i, 4);
    auto pid = x.process(window);
    const auto title = QString::fromUtf8(x.property(window, "_NET_WM_NAME", XCB_ATOM_ANY)).simplified();
    if (pid && pid != QCoreApplication::applicationPid() && !title.isEmpty())
      windows.append(WindowSource{title, window, pid});
  }
  return windows;
}

QImage WindowSource::grab() const
{
  Connection x;
  if (!x.valid() || x.process(id) != pid)
    return {};
  auto *version = xcb_composite_query_version_reply(x.c, xcb_composite_query_version(x.c, 0, 4), nullptr);
  if (!version)
    return {};
  std::free(version);
  const auto pixmap = xcb_generate_id(x.c);
  auto *error = xcb_request_check(x.c, xcb_composite_name_window_pixmap_checked(x.c, id, pixmap));
  if (error) {
    std::free(error);
    return {};
  }
  auto *g = xcb_get_geometry_reply(x.c, xcb_get_geometry(x.c, pixmap), nullptr);
  if (!g)
    return {};
  const int w = g->width, h = g->height, depth = g->depth;
  std::free(g);
  if (!w || !h || qint64(w) * h > 24000000 || (depth != 24 && depth != 32))
    return {};
  auto *p = xcb_get_image_reply(x.c, xcb_get_image(x.c, XCB_IMAGE_FORMAT_Z_PIXMAP, pixmap, 0, 0, w, h, ~0u), nullptr);
  QImage image;
  if (p && xcb_get_image_data_length(p) == w * h * 4 && x.process(id) == pid)
    image = QImage(xcb_get_image_data(p), w, h, QImage::Format_RGB32).copy();
  std::free(p);
  return image;
}
#else
QList<WindowSource> WindowSource::list()
{
  return {};
}
QImage WindowSource::grab() const
{
  return {};
}
#endif
