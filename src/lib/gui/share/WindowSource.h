// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QImage>
#include <QList>
#include <QString>

struct WindowSource
{
  QString title;
  quintptr id = 0;
  quint32 pid = 0;
  static QList<WindowSource> list();
  QImage grab() const;
};
