// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "Shortcuts.h"
#include <QApplication>
#include <QKeyEvent>
#include <QShortcut>
#include <QSocketNotifier>
#include <QTimer>
#include <QWidget>
#ifdef Q_OS_WIN
#include "GameKey.h"
#include <QAction>
#include <QDir>
#include <QMessageBox>
#include <QRandomGenerator>
#include <shellapi.h>
#include <windows.h>
#endif
#ifdef DC_CAPTURE_X11
#include <cstdlib>
#include <xcb/xcb.h>
#endif
namespace capture {
ShortcutEdit::ShortcutEdit(QWidget *parent) : QKeySequenceEdit(parent)
{
  setMaximumSequenceLength(1);
  setClearButtonEnabled(true);
}

ShortcutEdit::~ShortcutEdit()
{
  releasePrint();
}

void ShortcutEdit::focusInEvent(QFocusEvent *event)
{
  QKeySequenceEdit::focusInEvent(event);
#ifdef Q_OS_WIN
  // Windows can send Print Screen only as a hotkey or a key release.
  if (!m_printRegistered && RegisterHotKey(nullptr, 0x4d32, MOD_NOREPEAT, VK_SNAPSHOT)) {
    m_printRegistered = true;
    qApp->installNativeEventFilter(this);
  }
#endif
}

void ShortcutEdit::releasePrint()
{
#ifdef Q_OS_WIN
  if (m_printRegistered) {
    qApp->removeNativeEventFilter(this);
    UnregisterHotKey(nullptr, 0x4d32);
    m_printRegistered = false;
  }
#endif
}

void ShortcutEdit::focusOutEvent(QFocusEvent *event)
{
  releasePrint();
  QKeySequenceEdit::focusOutEvent(event);
}

bool ShortcutEdit::nativeEventFilter(const QByteArray &type, void *message, qintptr *)
{
#ifdef Q_OS_WIN
  if (m_printRegistered && (type == "windows_dispatcher_MSG" || type == "windows_generic_MSG")) {
    const auto *msg = static_cast<MSG *>(message);
    if (!msg->hwnd && msg->message == WM_HOTKEY && msg->wParam == 0x4d32) {
      setKeySequence(QKeySequence(Qt::Key_Print));
      return true;
    }
  }
#else
  Q_UNUSED(type);
  Q_UNUSED(message);
#endif
  return false;
}

bool ShortcutEdit::event(QEvent *event)
{
  if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
    const auto *key = static_cast<QKeyEvent *>(event);
    bool print = key->key() == Qt::Key_Print;
#ifdef Q_OS_WIN
    print = print || key->nativeVirtualKey() == VK_SNAPSHOT;
#endif
    if (print) {
      setKeySequence(QKeySequence(QKeyCombination(key->modifiers(), Qt::Key_Print)));
      event->accept();
      return true;
    }
  }
  return QKeySequenceEdit::event(event);
}

Shortcuts::Shortcuts(QWidget *w, std::function<void(int)> cb) : QObject(w), m_callback(std::move(cb))
{
#ifdef Q_OS_WIN
  qApp->installNativeEventFilter(this);
#endif
#ifdef DC_CAPTURE_X11
  if (QGuiApplication::platformName() == "xcb" && qEnvironmentVariable("XDG_SESSION_TYPE") != "wayland") {
    int index = 0;
    m_xcb = xcb_connect(nullptr, &index);
    if (xcb_connection_has_error(m_xcb)) {
      xcb_disconnect(m_xcb);
      m_xcb = nullptr;
    } else {
      auto it = xcb_setup_roots_iterator(xcb_get_setup(m_xcb));
      while (index-- > 0)
        xcb_screen_next(&it);
      m_root = it.data->root;
      auto *notifier = new QSocketNotifier(xcb_get_file_descriptor(m_xcb), QSocketNotifier::Read, this);
      connect(notifier, &QSocketNotifier::activated, this, [this, notifier] {
        while (auto *event = xcb_poll_for_event(m_xcb)) {
          if ((event->response_type & 127) == XCB_KEY_PRESS) {
            auto *key = reinterpret_cast<xcb_key_press_event_t *>(event);
            for (int i = 0; i < 2; ++i)
              if (key->detail == m_codes[i] && (key->state & 0xcd) == m_mods[i])
                fire(i);
          }
          free(event);
        }
        if (xcb_connection_has_error(m_xcb))
          notifier->setEnabled(false);
      });
    }
  }
#endif
  if (localOnly()) {
    for (int i = 0; i < 2; ++i) {
      m_local[i] = new QShortcut(w);
      m_local[i]->setContext(Qt::ApplicationShortcut);
      m_local[i]->setAutoRepeat(false);
      connect(m_local[i], &QShortcut::activated, this, [this, i] { fire(i); });
    }
  }
}
bool Shortcuts::localOnly() const
{
#ifdef Q_OS_WIN
  return false;
#else
  return !m_xcb;
#endif
}
void Shortcuts::fire(int id)
{
  QTimer::singleShot(0, this, [this, id] { m_callback(id); });
}
#ifdef Q_OS_WIN
void Shortcuts::publishGameKey()
{
  if (!m_receiver)
    return;
  auto hwnd = reinterpret_cast<HWND>(m_receiver);
  if (m_codes[0])
    SetPropW(hwnd, gameKey::binding, reinterpret_cast<HANDLE>(static_cast<quintptr>(MAKELONG(m_codes[0], m_mods[0]))));
  else
    RemovePropW(hwnd, gameKey::binding);
}
void Shortcuts::stopGameMode()
{
  if (m_monitor)
    m_monitor->stop();
  if (m_receiver) {
    auto hwnd = reinterpret_cast<HWND>(m_receiver);
    RemovePropW(hwnd, gameKey::binding);
    RemovePropW(hwnd, gameKey::session);
  }
  if (m_process)
    CloseHandle(m_process);
  m_process = nullptr;
  m_receiver = 0;
  m_session = 0;
  m_ready = false;
}
void Shortcuts::setupGameMode(QAction *action, bool enabled)
{
  m_gameAction = action;
  action->setCheckable(true);
  action->setToolTip("启动时请求管理员授权，仅用于截图快捷键。取消勾选可关闭自动启动。");
  m_monitor = new QTimer(this);
  m_monitor->setInterval(1000);
  connect(qApp, &QCoreApplication::aboutToQuit, this, &Shortcuts::stopGameMode);
  auto *w = static_cast<QWidget *>(parent());
  connect(m_monitor, &QTimer::timeout, this, [this, w] {
    if (!m_process || WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
      return;
    stopGameMode();
    m_gameAction->setText("游戏截图增强（本次已退出）");
    auto *notice = new QMessageBox(
        QMessageBox::Warning, "DeskConnect", "游戏截图增强进程已退出，已恢复普通快捷键。", QMessageBox::Ok, w
    );
    notice->setAttribute(Qt::WA_DeleteOnClose);
    notice->setWindowModality(Qt::NonModal);
    notice->show();
  });
  connect(action, &QAction::triggered, this, [this](bool on) {
    if (!on) {
      stopGameMode();
      m_gameAction->setText("游戏截图增强（管理员）");
      return;
    }
    startGameMode();
  });
  action->setChecked(enabled);
  if (enabled && QCoreApplication::instance()->property("adminStartupDeclined").toBool()) {
    m_startAttempted = true;
    action->setText("游戏截图增强（本次未授权）");
    return;
  }
  if (enabled && !m_codes[0])
    action->setText("游戏截图增强（无可用快捷键）");
  if (enabled && m_codes[0])
    QTimer::singleShot(800, this, [this] {
      if (m_gameAction->isChecked() && m_codes[0] && !m_session && !m_startAttempted)
        startGameMode();
    });
}
void Shortcuts::startGameMode()
{
  m_startAttempted = true;
  auto *w = static_cast<QWidget *>(parent());
  if (!m_codes[0]) {
    m_gameAction->setText("游戏截图增强（无可用快捷键）");
    QMessageBox::information(w, "DeskConnect", "请先设置可用的截图快捷键。");
    return;
  }
  m_receiver = static_cast<quintptr>(w->winId());
  m_session = QRandomGenerator::global()->generate() | 1u;
  auto hwnd = reinterpret_cast<HWND>(m_receiver);
  publishGameKey();
  auto file =
      QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/deskconnect-game-key.exe").toStdWString();
  auto args = QString("%1 %2").arg(m_receiver).arg(m_session).toStdWString();
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.hwnd = hwnd;
  info.lpVerb = L"runas";
  info.lpFile = file.c_str();
  info.lpParameters = args.c_str();
  info.nShow = SW_HIDE;
  if (!SetPropW(hwnd, gameKey::session, reinterpret_cast<HANDLE>(m_session)) || !ShellExecuteExW(&info)) {
    const auto code = GetLastError();
    stopGameMode();
    m_gameAction->setText(code == ERROR_CANCELLED ? "游戏截图增强（本次未授权）" : "游戏截图增强（启动失败）");
    if (code != ERROR_CANCELLED)
      QMessageBox::warning(w, "DeskConnect", QString("无法启动游戏截图增强，错误码 %1。").arg(code));
    return;
  }
  m_process = info.hProcess;
  m_monitor->start();
}
#endif
Shortcuts::~Shortcuts()
{
  clear();
#ifdef Q_OS_WIN
  qApp->removeNativeEventFilter(this);
  stopGameMode();
#endif
#ifdef DC_CAPTURE_X11
  if (m_xcb)
    xcb_disconnect(m_xcb);
#endif
}
bool Shortcuts::nativeEventFilter(const QByteArray &type, void *message, qintptr *)
{
#ifdef Q_OS_WIN
  if (type == "windows_dispatcher_MSG" || type == "windows_generic_MSG") {
    auto *msg = static_cast<MSG *>(message);
    if (m_session && reinterpret_cast<quintptr>(msg->hwnd) == m_receiver && msg->wParam == m_session) {
      if (msg->message == gameKey::ready) {
        m_ready = true;
        m_gameAction->setText("游戏截图增强（已启动）");
        qInfo("Game screenshot hotkey ready");
        return true;
      }
      if (msg->message == gameKey::pressed && m_ready && m_codes[0]) {
        qInfo("Game screenshot shortcut activated");
        fire(0);
        return true;
      }
    }
    if (msg->message == WM_HOTKEY && !msg->hwnd && msg->wParam >= 0x4d30 && msg->wParam <= 0x4d31) {
      int id = int(msg->wParam) - 0x4d30;
      if (m_codes[id]) {
        if (id == 0)
          qInfo("Screenshot shortcut activated via WM_HOTKEY");
        fire(id);
        return true;
      }
    }
  }
#else
  Q_UNUSED(type);
  Q_UNUSED(message);
#endif
  return false;
}
void Shortcuts::clear()
{
  for (int i = 0; i < 2; ++i) {
    if (m_local[i])
      m_local[i]->setKey({});
#ifdef Q_OS_WIN
    if (m_codes[i])
      UnregisterHotKey(nullptr, 0x4d30 + i);
#endif
    m_codes[i] = 0;
  }
#ifdef Q_OS_WIN
  publishGameKey();
#endif
#ifdef DC_CAPTURE_X11
  if (m_xcb) {
    xcb_ungrab_key(m_xcb, XCB_GRAB_ANY, m_root, XCB_MOD_MASK_ANY);
    xcb_flush(m_xcb);
  }
#endif
}
bool Shortcuts::bind(const Keys &keys)
{
  clear();
  bool success = true;
  for (int i = 0; i < 2; ++i) {
    if (keys[i].isEmpty())
      continue;
    if (m_local[i]) {
      m_local[i]->setKey(keys[i]);
      continue;
    }
    auto k = keys[i][0];
    const int key = k.key();
    auto mods = k.keyboardModifiers();
    bool fn = key >= Qt::Key_F1 && key <= Qt::Key_F24;
    bool letter = (key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9);
    if (!fn && key != Qt::Key_Print &&
        !(letter && (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))) {
      success = false;
      continue;
    }
#ifdef Q_OS_WIN
    unsigned vk = fn ? VK_F1 + key - Qt::Key_F1 : (key == Qt::Key_Print ? VK_SNAPSHOT : key);
    unsigned flags = MOD_NOREPEAT;
    if (mods & Qt::ControlModifier)
      flags |= MOD_CONTROL;
    if (mods & Qt::ShiftModifier)
      flags |= MOD_SHIFT;
    if (mods & Qt::AltModifier)
      flags |= MOD_ALT;
    if (mods & Qt::MetaModifier)
      flags |= MOD_WIN;
    m_mods[i] = flags & ~MOD_NOREPEAT;
    if (RegisterHotKey(nullptr, 0x4d30 + i, flags, vk))
      m_codes[i] = vk;
    else {
      const auto error = GetLastError();
      qWarning("Cannot register %s shortcut (VK=%u, Windows error=%lu)", i == 0 ? "capture" : "pin", vk, error);
      success = false;
    }
#endif
#ifdef DC_CAPTURE_X11
    unsigned sym = fn ? 0xffbe + key - Qt::Key_F1 : (key == Qt::Key_Print ? 0xff61 : key);
    if (sym >= 'A' && sym <= 'Z')
      sym += 'a' - 'A';
    const auto *setup = xcb_get_setup(m_xcb);
    auto cookie = xcb_get_keyboard_mapping(m_xcb, setup->min_keycode, setup->max_keycode - setup->min_keycode + 1);
    auto *map = xcb_get_keyboard_mapping_reply(m_xcb, cookie, nullptr);
    unsigned code = 0;
    if (map) {
      auto *symbols = xcb_get_keyboard_mapping_keysyms(map);
      for (int c = setup->min_keycode; c <= setup->max_keycode; ++c) {
        if (symbols[(c - setup->min_keycode) * map->keysyms_per_keycode] == sym) {
          code = c;
          break;
        }
      }
      free(map);
    }
    if (!code) {
      success = false;
      continue;
    }
    unsigned flags = 0;
    if (mods & Qt::ShiftModifier)
      flags |= XCB_MOD_MASK_SHIFT;
    if (mods & Qt::ControlModifier)
      flags |= XCB_MOD_MASK_CONTROL;
    if (mods & Qt::AltModifier)
      flags |= XCB_MOD_MASK_1;
    if (mods & Qt::MetaModifier)
      flags |= XCB_MOD_MASK_4;
    bool ok = true;
    for (unsigned locks : {0u, 2u, 16u, 18u}) {
      auto grab = xcb_grab_key_checked(m_xcb, 0, m_root, flags | locks, code, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
      if (auto *error = xcb_request_check(m_xcb, grab)) {
        free(error);
        ok = false;
        break;
      }
    }
    if (!ok) {
      for (unsigned locks : {0u, 2u, 16u, 18u})
        xcb_ungrab_key(m_xcb, code, m_root, flags | locks);
      xcb_flush(m_xcb);
      success = false;
    } else {
      m_codes[i] = code;
      m_mods[i] = flags;
    }
#endif
  }
#ifdef Q_OS_WIN
  publishGameKey();
  if (m_session && !m_codes[0] && keys[0].isEmpty()) {
    stopGameMode();
    m_startAttempted = false;
    m_gameAction->setText("游戏截图增强（无可用快捷键）");
  }
  if (success && m_gameAction && m_gameAction->isChecked() && !m_startAttempted && m_codes[0])
    QTimer::singleShot(0, this, [this] {
      if (m_gameAction->isChecked() && !m_startAttempted && m_codes[0])
        startGameMode();
    });
#endif
  return success;
}
} // namespace capture
