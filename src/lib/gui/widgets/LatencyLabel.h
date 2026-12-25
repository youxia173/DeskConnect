// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QLabel>
#include <QVariant>

inline void setLatencyColor(QLabel *label, qint64 ms, bool unstable = false)
{
  const QString color = ms < 0 ? "#c2c9d4" : ms > 100 ? "#ff8585" : (unstable || ms > 50) ? "#ffd36a" : "#65e4a2";
  if (label->property("latencyColor").toString() == color)
    return;
  label->setProperty("latencyColor", color);
  label->setStyleSheet(QStringLiteral("QLabel#%1 { background:#171c26; color:%2;"
                                      "border-radius:4px; padding:2px 6px; font-weight:600; }")
                           .arg(label->objectName(), color));
}
