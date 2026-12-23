// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "PortalScreen.h"
#include <QPointer>
#include <QTimer>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <libportal/portal.h>
#include <libportal/remote.h>
#include <linux/input-event-codes.h>
#include <unistd.h>

namespace {
using Guard = QPointer<PortalScreen>;
void failLater(PortalScreen *screen)
{
  QTimer::singleShot(0, screen, &PortalScreen::failed);
}
} // namespace

struct PortalScreen::State
{
  XdpPortal *portal = xdp_portal_new();
  XdpSession *session = nullptr;
  GCancellable *cancel = g_cancellable_new();
  GstElement *pipeline = nullptr;
  GstAppSink *sink = nullptr;
  guint node = 0;
  int fd = -1;
  int width = 0, height = 0;
  bool control = false;
  QImage last;
  ~State()
  {
    g_cancellable_cancel(cancel);
    if (pipeline)
      gst_element_set_state(pipeline, GST_STATE_NULL);
    if (sink)
      gst_object_unref(sink);
    if (pipeline)
      gst_object_unref(pipeline);
    if (fd >= 0)
      ::close(fd);
    if (session) {
      xdp_session_close(session);
      g_object_unref(session);
    }
    g_object_unref(cancel);
    g_object_unref(portal);
  }
};

PortalScreen::PortalScreen(QObject *parent) : QObject(parent), m(std::make_unique<State>())
{
}
PortalScreen::~PortalScreen()
{
  if (m->session)
    g_signal_handlers_disconnect_by_data(m->session, this);
}

void PortalScreen::start(bool control, bool allowWindow)
{
  m->control = control;
  if (!gst_init_check(nullptr, nullptr, nullptr)) {
    failLater(this);
    return;
  }
  GAsyncReadyCallback created = [](GObject *source, GAsyncResult *result, gpointer data) {
    std::unique_ptr<Guard> guard(static_cast<Guard *>(data));
    auto *self = guard->data();
    if (!self)
      return;
    auto &s = *self->m;
    s.session = s.control ? xdp_portal_create_remote_desktop_session_finish(XDP_PORTAL(source), result, nullptr)
                          : xdp_portal_create_screencast_session_finish(XDP_PORTAL(source), result, nullptr);
    if (!s.session) {
      failLater(self);
      return;
    }
    g_signal_connect(
        s.session, "closed",
        G_CALLBACK(+[](XdpSession *, gpointer ptr) { failLater(static_cast<PortalScreen *>(ptr)); }), self
    );
    xdp_session_start(
        s.session, nullptr, s.cancel,
        [](GObject *, GAsyncResult *res, gpointer ptr) {
          std::unique_ptr<Guard> pending(static_cast<Guard *>(ptr));
          auto *screen = pending->data();
          if (!screen)
            return;
          if (!xdp_session_start_finish(screen->m->session, res, nullptr) || !screen->openStream()) {
            failLater(screen);
            return;
          }
          Q_EMIT screen->opened();
        },
        new Guard(self)
    );
  };
  if (control) {
    xdp_portal_create_remote_desktop_session_full(
        m->portal, static_cast<XdpDeviceType>(XDP_DEVICE_KEYBOARD | XDP_DEVICE_POINTER), XDP_OUTPUT_MONITOR,
        XDP_REMOTE_DESKTOP_FLAG_NONE, XDP_CURSOR_MODE_EMBEDDED, XDP_PERSIST_MODE_NONE, nullptr, m->cancel, created,
        new Guard(this)
    );
  } else {
    xdp_portal_create_screencast_session(
        m->portal, allowWindow ? static_cast<XdpOutputType>(XDP_OUTPUT_MONITOR | XDP_OUTPUT_WINDOW) : XDP_OUTPUT_MONITOR, XDP_SCREENCAST_FLAG_NONE, XDP_CURSOR_MODE_EMBEDDED, XDP_PERSIST_MODE_NONE,
        nullptr, m->cancel, created, new Guard(this)
    );
  }
}

bool PortalScreen::openStream()
{
  auto *streams = xdp_session_get_streams(m->session);
  if (!streams || g_variant_n_children(streams) != 1)
    return false;
  GVariant *props = nullptr;
  g_variant_get_child(streams, 0, "(u@a{sv})", &m->node, &props);
  g_variant_lookup(props, "size", "(ii)", &m->width, &m->height);
  g_variant_unref(props);
  if (m->control) {
    const auto devices = xdp_session_get_devices(m->session);
    if (!(devices & XDP_DEVICE_POINTER) || !(devices & XDP_DEVICE_KEYBOARD))
      return false;
  }
  m->fd = xdp_session_open_pipewire_remote(m->session);
  if (m->fd < 0)
    return false;
  const auto spec =
      QStringLiteral("pipewiresrc fd=%1 path=%2 ! queue max-size-buffers=1 leaky=downstream ! "
                     "videoconvert ! video/x-raw,format=BGRA ! appsink name=frames max-buffers=1 drop=true sync=false")
          .arg(m->fd)
          .arg(m->node)
          .toLatin1();
  GError *error = nullptr;
  m->pipeline = gst_parse_launch(spec.constData(), &error);
  if (error || !m->pipeline || !GST_IS_BIN(m->pipeline)) {
    g_clear_error(&error);
    return false;
  }
  m->sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(m->pipeline), "frames"));
  return m->sink && gst_element_set_state(m->pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

QImage PortalScreen::frame()
{
  if (!m->sink)
    return {};
  auto *sample = gst_app_sink_try_pull_sample(m->sink, 0);
  if (!sample) {
    if (gst_app_sink_is_eos(m->sink))
      failLater(this);
    return m->last;
  }
  GstVideoInfo info{};
  GstVideoFrame video{};
  if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) &&
      gst_video_frame_map(&video, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
    m->last = QImage(
                  static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&video, 0)), GST_VIDEO_INFO_WIDTH(&info),
                  GST_VIDEO_INFO_HEIGHT(&info), GST_VIDEO_FRAME_PLANE_STRIDE(&video, 0), QImage::Format_RGB32
    )
                  .copy();
    gst_video_frame_unmap(&video);
  }
  gst_sample_unref(sample);
  return m->last;
}

void PortalScreen::input(char type, int a, int b)
{
  if (!m->control || !m->session || m->last.isNull())
    return;
  if (type == 'D') {
    xdp_session_pointer_motion(m->session, double(a), double(b));
  } else if (type == 'M') {
    const auto w = m->width > 0 ? m->width : m->last.width();
    const auto h = m->height > 0 ? m->height : m->last.height();
    xdp_session_pointer_position(m->session, m->node, (w - 1) * (a / 65535.), (h - 1) * (b / 65535.));
  } else if (type == 'K' && a) {
    xdp_session_keyboard_key(m->session, true, a, b ? XDP_KEY_PRESSED : XDP_KEY_RELEASED);
  } else if (type == 'B') {
    xdp_session_pointer_button(
        m->session,
        a == Qt::LeftButton    ? BTN_LEFT
        : a == Qt::RightButton ? BTN_RIGHT
                               : BTN_MIDDLE,
        b ? XDP_BUTTON_PRESSED : XDP_BUTTON_RELEASED
    );
  } else if (type == 'W' && a) {
    xdp_session_pointer_axis_discrete(m->session, XDP_AXIS_VERTICAL_SCROLL, a > 0 ? -1 : 1);
  }
}
