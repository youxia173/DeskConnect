// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "common/InputLatency.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <vector>

namespace deskflow {

class InputLatencyMonitor
{
public:
  static constexpr qint64 intervalUs = 150000;
  static constexpr qint64 windowUs = 5000000;

  static qint64 nowUs()
  {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
  }

  void noteDispatch(qint64 us) { m_dispatch = qMax(m_dispatch, us); }

  void tick(qint64 now)
  {
    if (m_lastTick)
      m_lag = qMax(m_lag, now - *m_lastTick - intervalUs);
    m_lastTick = now;
  }

  // No retransmission on this reliable stream. Retain the issuance time across
  // slow ticks so that a late reply is attributed to the original probe.
  bool pending() const { return m_sent.has_value(); }
  uint32_t start(qint64 now)
  {
    m_sent = now;
    return ++m_sequence;
  }

  std::optional<InputLatency> reply(uint32_t sequence, qint64 now)
  {
    if (!pending() || sequence != m_sequence)
      return std::nullopt;
    const auto elapsed = qMax<qint64>(1, now - *m_sent);
    m_sent.reset();
    return record(InputLatency::Source::Probe, elapsed, now);
  }

  InputLatency sample(qint64 tcpUs, qint64 now)
  {
    if (pending())
      return record(InputLatency::Source::Waiting, now - *m_sent, now);
    return record(InputLatency::Source::Tcp, tcpUs, now);
  }

private:
  struct Sample
  {
    qint64 timestamp, rtt, dispatch, lag;
  };

  InputLatency record(InputLatency::Source source, qint64 current, qint64 now)
  {
    while (!m_window.empty() && now - m_window.front().timestamp >= windowUs)
      m_window.pop_front();

    const bool waiting = source == InputLatency::Source::Waiting;
    m_window.push_back({now, waiting ? 0 : current, m_dispatch, m_lag});
    m_dispatch = m_lag = 0;

    InputLatency result{source, current};
    std::vector<qint64> samples;
    samples.reserve(m_window.size());
    for (const auto &s : m_window) {
      result.dispatch = qMax(result.dispatch, s.dispatch);
      result.timerLag = qMax(result.timerLag, s.lag);
      if (!s.rtt)
        continue;
      if (!samples.empty())
        result.jitter += std::abs(s.rtt - samples.back());
      result.average += s.rtt;
      samples.push_back(s.rtt);
    }
    if (samples.size() > 1)
      result.jitter /= static_cast<qint64>(samples.size() - 1);
    if (!samples.empty()) {
      result.average /= static_cast<qint64>(samples.size());
      std::sort(samples.begin(), samples.end());
      result.p95 = samples[(samples.size() * 95 - 1) / 100];
      result.peak = samples.back();
    }
    return result;
  }

  uint32_t m_sequence = 0;
  std::optional<qint64> m_sent, m_lastTick;
  qint64 m_dispatch = 0, m_lag = 0;
  std::deque<Sample> m_window;
};

} // namespace deskflow
