// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "base/Log.h"
#include "platform/XClipboardReader.h"
#include "platform/XWindowsClipboard.h"
#include "platform/XWindowsUtil.h"

namespace {
using namespace std::chrono_literals;
// Coalesce consecutive ownership notifications without delaying ordinary text.
constexpr auto settleDelay = 25ms;
constexpr auto retryDelay = 500ms;
constexpr auto cooldown = 30s;
constexpr unsigned maxAttempts = 2;
}

void XClipboardReader::request(Window owner, bool changed)
{
  if (changed || owner != m_owner) {
    m_owner = owner;
    m_result = {};
    m_changed = changed;
    m_failures = 0;
    m_pending = owner != None;
    m_due = Clock::now() + (changed ? settleDelay : Clock::duration::zero());
  } else if (owner != None && !busy() && Clock::now() >= m_due) {
    m_pending = true;
    m_changed = false;
  }
}

bool XClipboardReader::advance(Display *display, Atom selection)
{
  if (m_job.valid()) {
    if (m_job.wait_for(std::chrono::seconds::zero()) != std::future_status::ready)
      return false;
    Result next;
    try {
      next = m_job.get();
    } catch (const std::exception &) {
      LOG_WARN("X11 clipboard worker could not complete a read");
    }
    // A new copy may use exactly the same window. Pending work always wins.
    if (!m_pending && m_owner != None && XGetSelectionOwner(display, selection) == m_owner) {
      if (next.unchanged || next.clipboard) {
        m_failures = 0;
        if (next.unchanged)
          return false;
        m_result = std::move(next);
        return true;
      }
      m_result = {};
      if (++m_failures < maxAttempts) {
        m_pending = true;
        m_due = Clock::now() + retryDelay;
      } else {
        m_due = Clock::now() + cooldown;
        LOG_DEBUG("X11 clipboard unavailable; backing off until ownership changes or cooldown expires");
      }
    }
  }
  if (m_pending && Clock::now() >= m_due) {
    m_pending = false;
    try {
      m_job = std::async(std::launch::async, &XClipboardReader::read, m_display, m_id, m_owner, m_result.timestamp);
    } catch (const std::system_error &) {
      m_due = Clock::now() + cooldown;
      LOG_WARN("X11 clipboard worker unavailable; deferring read");
    }
  }
  return false;
}

bool XClipboardReader::copy(Window owner, IClipboard *dst) const
{
  return owner == m_owner && m_result.clipboard && Clipboard::copy(dst, m_result.clipboard.get(), m_result.timestamp);
}

XClipboardReader::Result XClipboardReader::read(
    std::string display, ClipboardID id, Window owner, IClipboard::Time previous
)
{
  std::unique_ptr<Display, decltype(&XCloseDisplay)> connection(XOpenDisplay(display.c_str()), XCloseDisplay);
  auto *d = connection.get();
  if (!d)
    return {};
  // The private window is destroyed with its display. Late INCR packets
  // cannot leak into the input queue or a subsequent conversion.
  const auto window = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 1, 1, 0, 0, 0);
  XWindowsClipboard source(d, window, id);
  if (XGetSelectionOwner(d, source.getSelection()) != owner)
    return {};
  if (!source.open(XWindowsUtil::getCurrentTime(d, window)))
    return {};
  Result result;
  result.timestamp = source.getTime();
  if (previous && result.timestamp == previous) {
    result.unchanged = true;
    source.close();
    return result;
  }
  using Format = IClipboard::Format;
  auto snapshot = std::make_unique<Clipboard>();
  snapshot->open(result.timestamp);
  snapshot->empty();
  for (const auto format : {Format::Bitmap, Format::Files, Format::Text, Format::HTML}) {
    if (!source.has(format))
      continue;
    auto bytes = source.get(format);
    if (bytes.empty())
      continue;
    snapshot->add(format, bytes);
    if (format == Format::Files)
      result.files = std::move(bytes);
    if (format == Format::Files || format == Format::Bitmap)
      break;
  }
  snapshot->close();
  source.close();
  if (XGetSelectionOwner(d, source.getSelection()) != owner)
    return {};
  result.wire = snapshot->marshall();
  constexpr auto emptyHeaderSize = sizeof(uint32_t);
  if (result.files.empty() && result.wire.size() <= emptyHeaderSize)
    return {};
  result.clipboard = std::move(snapshot);
  return result;
}
