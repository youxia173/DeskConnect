// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "common/ExitCodes.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

//! Monitors progress of the X11 event loop, independently of Xlib and Qt.
class XInputWatchdog
{
  using Clock = std::chrono::steady_clock;

public:
  static constexpr auto heartbeat = std::chrono::milliseconds(250);
  static constexpr auto timeout = std::chrono::seconds(3);

  //! Start disarmed. Only the primary X11 core owns this monitor.
  XInputWatchdog() : m_worker([this] { monitor(); }) {}

  //! Stop and join the worker after the grab has been released.
  ~XInputWatchdog()
  {
    {
      std::lock_guard lock(m_mutex);
      m_stopping = true;
    }
    m_changed.notify_one();
    m_worker.join();
  }

  //! Arm before mapping the capture window, or renew from the input event loop.
  void arm()
  {
    std::lock_guard lock(m_mutex);
    const bool inactive = m_deadline == Clock::time_point::max();
    m_deadline = Clock::now() + timeout;
    if (inactive)
      m_changed.notify_one();
  }

  //! Cancel the deadline once X11 release requests have been flushed.
  void disarm()
  {
    std::lock_guard lock(m_mutex);
    m_deadline = Clock::time_point::max();
    m_changed.notify_one();
  }

private:
  //! On a stalled grab close all core descriptors atomically via process exit.
  //! Never call Xlib, Qt, logging or destructors here: their locks may be held.
  void monitor()
  {
    std::unique_lock lock(m_mutex);
    while (!m_stopping) {
      const auto deadline = m_deadline;
      if (deadline == Clock::time_point::max())
        m_changed.wait(lock);
      else if (Clock::now() >= deadline)
        std::_Exit(s_exitInputStall);
      else
        m_changed.wait_until(lock, deadline);
    }
  }

  std::mutex m_mutex;
  std::condition_variable m_changed;
  Clock::time_point m_deadline = Clock::time_point::max();
  bool m_stopping = false;
  std::thread m_worker;
};
