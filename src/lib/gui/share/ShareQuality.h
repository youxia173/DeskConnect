// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QImage>
class QComboBox;

namespace ShareQuality {
enum Preset
{
  Smooth,
  HD,
  QHD,
  Original
};
constexpr int maxBytes = 8 * 1024 * 1024;
// Target a start-to-start period, charging capture/encoding time only once.
// Budget 10 MiB/s per stream and 24 MiB/s aggregate for multiple web viewers.
inline int nextCaptureMs(qint64 bytes, qint64 workMs, int viewers = 1)
{
  const qint64 period = qMax(qint64(34), qMax(bytes * 1000 / (10 * 1024 * 1024),
                                            bytes * viewers * 1000 / (24 * 1024 * 1024)));
  return int(qBound(qint64(1), period - workMs, qint64(2000)));
}

QComboBox *selector();
Preset selected(const QComboBox *box);
QSize bounds(Preset preset, bool portrait, bool legacy = false);
QByteArray encode(QImage image, Preset preset = Original, bool legacy = false);
} // namespace ShareQuality
