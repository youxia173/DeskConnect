// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ShareQuality.h"
#include <QBuffer>
#include <QComboBox>

namespace ShareQuality {
QComboBox *selector()
{
  auto *box = new QComboBox;
  box->setObjectName("shareQuality");
  box->addItem(QObject::tr("流畅 · 720p"), Smooth);
  box->addItem(QObject::tr("高清 · 1080p"), HD);
  box->addItem(QObject::tr("超清 · 2K"), QHD);
  box->addItem(QObject::tr("原画 · 最高 4K"), Original);
  box->setCurrentIndex(box->findData(Original));
  box->setToolTip(QObject::tr("仅调整本机发出的画面，共享中可切换。原画优先保留像素，带宽不足时可降低画质。"));
  return box;
}

Preset selected(const QComboBox *box)
{
  return static_cast<Preset>(box->currentData().toInt());
}

QSize bounds(Preset preset, bool portrait, bool legacy)
{
  QSize limit(4096, 2560);
  switch (preset) {
  case Smooth:
    limit = QSize(1280, 720);
    break;
  case HD:
    limit = QSize(1920, 1080);
    break;
  case QHD:
    limit = QSize(2560, 1440);
    break;
  case Original:
    break;
  }
  if (portrait)
    limit.transpose();
  return legacy ? limit.boundedTo(QSize(1600, 1000)) : limit;
}

QByteArray encode(QImage image, Preset preset, bool legacy)
{
  if (image.isNull())
    return {};
  const auto limit = bounds(preset, image.height() > image.width(), legacy);
  if (image.width() > limit.width() || image.height() > limit.height())
    image = image.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  const int quality = preset == Smooth ? 75 : preset == HD ? 86 : preset == QHD ? 91 : 95;
  for (const int q : {quality, 72, 50}) {
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "JPEG", q))
      return {};
    if (data.size() <= (legacy ? 2 * 1024 * 1024 - 1 : maxBytes))
      return data;
  }
  return {};
}
} // namespace ShareQuality
