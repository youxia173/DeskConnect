// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <atomic>

namespace gameMouse {
enum class Mode { Smart, Forced, Manual };
inline Mode modeFrom(int index)
{
  return index == 1 ? Mode::Forced : index == 2 ? Mode::Manual : Mode::Smart;
}
inline std::atomic<Mode> configuredMode{Mode::Smart};

// A manual change lasts for this capture, not merely until the next heartbeat.
class Policy
{
public:
  bool begin(Mode mode)
  {
    m_mode = mode;
    m_captured = false;
    m_on = mode == Mode::Forced;
    return m_on;
  }
  bool toggle() { return m_on = !m_on; }
  bool report(bool captured)
  {
    if (m_mode == Mode::Smart && captured != m_captured) {
      m_captured = captured;
      m_on = captured;
    }
    return m_on;
  }
  bool captured() const { return m_captured; }

private:
  Mode m_mode = Mode::Manual;
  bool m_captured = false;
  bool m_on = false;
};

// Debounce momentary cursor changes; repeat only an active state for expiry.
class CaptureProbe
{
public:
  CaptureProbe() = default;
  CaptureProbe(const CaptureProbe &) = delete;
  CaptureProbe &operator=(const CaptureProbe &) = delete;
  ~CaptureProbe() { reset(); }
  void reset();
  bool poll() { return observe(detect()); }
  bool observe(bool hiddenAndCaptured)
  {
    if (hiddenAndCaptured != m_active) {
      if (++m_changes < 2)
        return false;
      m_changes = 0;
      m_ticks = 0;
      m_active = hiddenAndCaptured;
      return true;
    }
    m_changes = 0;
    if (m_active && ++m_ticks >= 12) {
      m_ticks = 0;
      return true;
    }
    return false;
  }
  bool active() const { return m_active; }

private:
  bool detect();
  bool m_active = false;
  int m_changes = 0, m_ticks = 0;
  void *m_display = nullptr;
  bool m_tried = false;
};
} // namespace gameMouse
