// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "common/ClipboardProgress.h"
#include "deskflow/ClipboardTypes.h"

#include <atomic>
#include <chrono>
#include <memory>

namespace deskflow {

//! One tracker per large transfer. The core installs its IPC sink before starting the event loop.
class ClipboardProgressTracker
{
  using Clock = std::chrono::steady_clock;
  static constexpr auto interval = std::chrono::milliseconds(125);
  static constexpr size_t minimumBytes = 1024 * 1024;
  inline static std::atomic<quint64> nextToken{1};

public:
  using Sink = void (*)(const ClipboardProgress &);
  inline static Sink report = nullptr;

  /**
   * @param[in] id Clipboard identifier. Ignore X11 primary selections.
   * @param[in] sending True for an outgoing snapshot.
   * @param[in] total Size of the serialized clipboard in bytes.
   * @return Active tracker or null for small transfers and headless tests.
   */
  static std::unique_ptr<ClipboardProgressTracker> start(ClipboardID id, bool sending, size_t total)
  {
    if (!report || id != kClipboardClipboard || total < minimumBytes)
      return {};
    return std::make_unique<ClipboardProgressTracker>(sending, total, report);
  }

  /**
   * Emit the starting snapshot.
   * @param[in] sending True for outgoing data.
   * @param[in] total Serialized size in bytes.
   * @param[in] sink Non-null reporting function valid for the transfer lifetime.
   */
  ClipboardProgressTracker(bool sending, size_t total, Sink sink)
      : m_sample{nextToken++, sending, 0, static_cast<qint64>(total)}, m_sink(sink)
  {
    m_sink(m_sample);
  }

  ClipboardProgressTracker(const ClipboardProgressTracker &) = delete;
  ClipboardProgressTracker &operator=(const ClipboardProgressTracker &) = delete;

  //! Report an interrupted transfer on cancellation, replacement or disconnect.
  ~ClipboardProgressTracker()
  {
    if (m_sample.done != m_sample.total) {
      m_sample.done = ClipboardProgress::interrupted;
      m_sink(m_sample);
    }
  }

  /**
   * Limit GUI traffic and reserve 100% for a successful end marker.
   * @param[in] bytes Cumulative bytes sent or assembled.
   */
  void advance(size_t bytes)
  {
    const auto now = Clock::now();
    if (now < m_next || bytes >= static_cast<size_t>(m_sample.total))
      return;
    m_next = now + interval;
    m_sample.done = static_cast<qint64>(bytes);
    m_sink(m_sample);
  }

  //! Report a complete transfer after writing or validating its end marker.
  void finish()
  {
    m_sample.done = m_sample.total;
    m_sink(m_sample);
  }

private:
  ClipboardProgress m_sample;
  Sink m_sink;
  Clock::time_point m_next = Clock::now() + interval;
};

} // namespace deskflow
