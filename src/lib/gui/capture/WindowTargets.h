// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QList>
#include <QRect>

class QScreen;
namespace capture {
QList<QRect> windowTargets(QScreen *screen);
}
