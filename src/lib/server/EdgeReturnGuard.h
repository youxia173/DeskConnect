// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "base/DirectionTypes.h"
#include <chrono>

// A Windows pointer warp can leave a reverse delta queued just after entry.
// Only guard the edge used for entry, never hotkeys or unrelated edges.
class EdgeReturnGuard
{
public:
  using Clock = std::chrono::steady_clock;
  void enter(Direction from, Clock::time_point now = Clock::now())
  {
    using enum Direction;
    switch (from) {
    case Left: m_edge = Right; break;
    case Right: m_edge = Left; break;
    case Top: m_edge = Bottom; break;
    case Bottom: m_edge = Top; break;
    default: m_edge = NoDirection; break;
    }
    m_until = now + std::chrono::milliseconds(100);
    m_reported = false;
  }

  void observe(int x, int y, int w, int h)
  {
    using enum Direction;
    constexpr int inset = 12;
    if ((m_edge == Right && x < w - inset) || (m_edge == Left && x >= inset) ||
        (m_edge == Bottom && y < h - inset) || (m_edge == Top && y >= inset))
      m_edge = NoDirection;
  }

  bool blocks(Direction edge, Clock::time_point now = Clock::now()) const
  {
    return m_edge != Direction::NoDirection && edge == m_edge && now < m_until;
  }

  bool firstReport()
  {
    if (m_reported)
      return false;
    m_reported = true;
    return true;
  }

private:
  Direction m_edge = Direction::NoDirection;
  Clock::time_point m_until{};
  bool m_reported = false;
};
