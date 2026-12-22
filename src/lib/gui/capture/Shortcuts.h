// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QAbstractNativeEventFilter>
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QObject>
#include <array>
#include <functional>

class QWidget;
class QAction;
class QTimer;
class QShortcut;
struct xcb_connection_t;
namespace capture {
using Keys = std::array<QKeySequence, 2>;
class ShortcutEdit final : public QKeySequenceEdit, public QAbstractNativeEventFilter
{
public:
  explicit ShortcutEdit(QWidget *parent = nullptr);
  ~ShortcutEdit() override;
  void releasePrint();
  bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;

protected:
  void focusInEvent(QFocusEvent *) override;
  void focusOutEvent(QFocusEvent *) override;
  bool event(QEvent *) override;

private:
  bool m_printRegistered = false;
};

class Shortcuts final : public QObject, public QAbstractNativeEventFilter
{
public:
  Shortcuts(QWidget *window, std::function<void(int)> callback);
  ~Shortcuts() override;
  bool bind(const Keys &keys);
  void clear();
  bool localOnly() const;
#ifdef Q_OS_WIN
  void setupGameMode(QAction *action, bool enabled);
#endif
  bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;

private:
#ifdef Q_OS_WIN
  void stopGameMode();
  void startGameMode();
  void publishGameKey();
  quintptr m_receiver = 0;
  quintptr m_session = 0;
  QAction *m_gameAction = nullptr;
  void *m_process = nullptr;
  QTimer *m_monitor = nullptr;
  bool m_ready = false;
  bool m_startAttempted = false;
#endif
  void fire(int id);
  std::function<void(int)> m_callback;
  std::array<QShortcut *, 2> m_local{};
  std::array<unsigned, 2> m_codes{}, m_mods{};
  xcb_connection_t *m_xcb = nullptr;
  unsigned m_root = 0;
};
} // namespace capture
