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
QComboBox *selector();
Preset selected(const QComboBox *box);
QSize bounds(Preset preset, bool portrait, bool legacy = false);
QByteArray encode(QImage image, Preset preset = Original, bool legacy = false);
} // namespace ShareQuality
