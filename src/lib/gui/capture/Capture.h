// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "Shortcuts.h"
#include <QPointer>
#include <QVariantMap>

class QMainWindow;
class QMenu;
class QScreen;
class QAction;
namespace capture {
class Canvas;
class Capture final : public QObject
{
  Q_OBJECT
public:
  Capture(QMainWindow *window, QMenu *tray, QAction *before);
  void trigger(int id);

private:
  void configure();
  void refresh();
  void display(QImage image, QScreen *screen, bool fit);
#ifdef Q_OS_LINUX
  void requestPortal();
  void endPortal();
  Q_SLOT void portalResponse(uint code, const QVariantMap &results);
  QString m_path;
#endif
  QMainWindow *m_window;
  Keys m_keys;
  Shortcuts *m_keysHandler;
  QAction *m_actions[2];
  QPointer<Canvas> m_canvas;
  bool m_pending = false;
};
} // namespace capture
