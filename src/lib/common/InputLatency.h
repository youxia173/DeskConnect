// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QStringList>
#include <optional>

namespace deskflow {

// All values are microseconds. A pending probe is a lower bound, not a completed sample.
struct InputLatency
{
  enum class Source { Tcp, Probe, Waiting };
  Source source = Source::Tcp;
  qint64 current = 0;
  qint64 p95 = 0;
  qint64 peak = 0;
  qint64 jitter = 0;
  qint64 dispatch = 0;
  qint64 timerLag = 0;
  qint64 average = 0;

  QString toIpc() const
  {
    return QStringLiteral("%1,%2,%3,%4,%5,%6,%7,%8")
        .arg(static_cast<int>(source)).arg(current).arg(p95).arg(peak).arg(jitter).arg(dispatch).arg(timerLag).arg(average);
  }

  static std::optional<InputLatency> fromIpc(const QString &args)
  {
    const auto fields = args.split(',');
    // The 1.28.9 core sends the first seven fields, without a mean.
    if (fields.size() != 7 && fields.size() != 8)
      return std::nullopt;
    qint64 values[8]{};
    for (int i = 0; i < fields.size(); ++i) {
      bool ok = false;
      values[i] = fields[i].toLongLong(&ok);
      if (!ok || values[i] < 0)
        return std::nullopt;
    }
    if (values[0] > static_cast<int>(Source::Waiting))
      return std::nullopt;
    return InputLatency{static_cast<Source>(values[0]), values[1], values[2], values[3],
                        values[4], values[5], values[6], values[7]};
  }
};

} // namespace deskflow
