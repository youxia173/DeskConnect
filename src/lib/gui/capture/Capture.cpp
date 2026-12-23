// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "Capture.h"
#include "Canvas.h"
#include "WindowTargets.h"
#include "common/Settings.h"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QWindow>
#ifdef Q_OS_LINUX
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QUrl>
#include <QUuid>
#endif

namespace capture {
static const QStringList names = {"框选截图", "贴出剪贴板图片"};
static const QStringList keys = {"capture/snip", "capture/pin"};
static const Keys defaults{QKeySequence(Qt::Key_Print), QKeySequence("Ctrl+Alt+P")};

Capture::Capture(QMainWindow *window, QMenu *tray, QAction *before) : QObject(window), m_window(window)
{
  auto *menu = window->menuBar()->addMenu("截图(&S)");
  for (int i = 0; i < 2; ++i) {
    auto v = Settings::value(keys[i]);
    if (v.toString() != "disabled")
      m_keys[i] = v.isValid() ? QKeySequence::fromString(v.toString(), QKeySequence::PortableText) : defaults[i];
    m_actions[i] = menu->addAction(names[i], this, [this, i] { trigger(i); });
    tray->insertAction(before, m_actions[i]);
  }
  menu->addSeparator();
  menu->addAction("截图与贴图快捷键…", this, &Capture::configure);
  tray->insertSeparator(before);
  m_keysHandler = new Shortcuts(window, [this](int i) { trigger(i); });
  refresh();
#ifdef Q_OS_WIN
  auto *enhanced = menu->addAction("游戏截图增强（管理员）");
  const auto pref = QStringLiteral("capture/gameMode");
  const auto value = Settings::value(pref);
  m_keysHandler->setupGameMode(enhanced, !value.isValid() || value.toBool());
  connect(enhanced, &QAction::triggered, this, [pref](bool enabled) {
    Settings::setValue(pref, enabled);
    Settings::save(false);
  });
#endif
}
void Capture::refresh()
{
  for (int i = 0; i < 2; ++i)
    m_actions[i]->setText(names[i] + "\t" + m_keys[i].toString(QKeySequence::NativeText));
  if (!m_keysHandler->bind(m_keys))
    static_cast<QMenu *>(m_actions[0]->parent())->setTitle("截图（快捷键冲突）");
  else
    static_cast<QMenu *>(m_actions[0]->parent())->setTitle("截图(&S)");
}
void Capture::configure()
{
  QDialog dlg(m_window);
  dlg.setWindowTitle("截图与贴图快捷键");
  QFormLayout form(&dlg);
  auto *info = new QLabel(
      m_keysHandler->localOnly()
          ? "这里设置应用内快捷键。全局快捷键请在系统键盘设置中绑定以下命令。\n" +
                QString("\"%1\" --snip\n\"%1\" --pin-image").arg(QCoreApplication::applicationFilePath())
          : "全局快捷键支持 F1–F24、Print Screen，或 Ctrl / Alt / Win 加字母、数字。",
      &dlg
  );
  form.addRow(info);
  ShortcutEdit *edit[2];
  m_keysHandler->clear();
  for (int i = 0; i < 2; ++i) {
    edit[i] = new ShortcutEdit(&dlg);
    edit[i]->setKeySequence(m_keys[i]);
    if (i == 0) {
      auto *row = new QHBoxLayout;
      auto *print = new QPushButton("设为 PrtSc", &dlg);
      print->setAutoDefault(false);
      row->addWidget(edit[i], 1);
      row->addWidget(print);
      form.addRow(names[i], row);
      connect(print, &QPushButton::clicked, edit[i], [field = edit[i]] { field->setKeySequence(defaults[0]); });
    } else {
      form.addRow(names[i], edit[i]);
    }
  }
  form.addRow(new QLabel("清空即可停用。截图时按 P 贴图，Enter 复制，Esc 取消。", &dlg));
  QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults);
  form.addRow(&buttons);
  connect(&buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
  connect(buttons.button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dlg, [&] {
    for (int i = 0; i < 2; ++i)
      edit[i]->setKeySequence(defaults[i]);
  });
  connect(&buttons, &QDialogButtonBox::accepted, &dlg, [&] {
    Keys next{edit[0]->keySequence(), edit[1]->keySequence()};
    const auto game = QKeySequence::fromString(Settings::value(Settings::Gui::GameMouseKey).toString());
    if (!game.isEmpty() && (next[0] == game || next[1] == game)) {
      QMessageBox::warning(&dlg, "DeskConnect", "该快捷键已用于游戏鼠标模式，请换一组。");
      return;
    }
    if (!next[0].isEmpty() && next[0] == next[1]) {
      QMessageBox::warning(&dlg, "DeskConnect", "截图和贴图不能使用同一个快捷键。");
      return;
    }
    for (auto *field : edit)
      field->releasePrint();
    if (!m_keysHandler->bind(next)) {
      m_keysHandler->clear();
      QMessageBox::warning(&dlg, "DeskConnect", "快捷键重复、已被占用或不支持，请换一组组合键。");
      return;
    }
    m_keys = next;
    for (int i = 0; i < 2; ++i)
      Settings::setValue(
          keys[i], m_keys[i].isEmpty() ? QStringLiteral("disabled") : m_keys[i].toString(QKeySequence::PortableText)
      );
    Settings::save(false);
    dlg.accept();
  });
  dlg.exec();
  for (auto *field : edit)
    field->releasePrint();
  refresh();
}

static QScreen *currentScreen()
{
  auto *s = QGuiApplication::screenAt(QCursor::pos());
  return s ? s : QGuiApplication::primaryScreen();
}
void Capture::trigger(int id)
{
  if (m_pending || QApplication::activeModalWidget())
    return;
  if (m_canvas) {
    m_canvas->raise();
    m_canvas->activateWindow();
    return;
  }
  if (id == 1) {
    auto img = QApplication::clipboard()->image();
    if (img.isNull())
      QMessageBox::information(m_window, "DeskConnect", "剪贴板里没有图片，请先复制图片。");
    else
      pin(img, QCursor::pos());
    return;
  }
  m_pending = true;
  QTimer::singleShot(160, this, [this] {
#ifdef Q_OS_LINUX
    if (QGuiApplication::platformName().startsWith("wayland") ||
        qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") {
      requestPortal();
      return;
    }
#endif
    auto *s = currentScreen();
    display(s ? s->grabWindow(0).toImage() : QImage(), s, false);
  });
}
void Capture::display(QImage image, QScreen *s, bool fit)
{
  m_pending = false;
  if (image.isNull() || !s) {
    qWarning("Screenshot: no image returned by the desktop");
    QMessageBox::warning(m_window, "DeskConnect", "无法获取屏幕图像，请检查系统截图权限。");
    return;
  }
  QRect bounds = s->geometry();
  if (fit) {
    QSize size = image.size();
    size.scale(s->availableGeometry().size(), Qt::KeepAspectRatio);
    bounds.setSize(size);
    bounds.moveCenter(s->availableGeometry().center());
  }
  m_canvas = new Canvas(std::move(image), bounds);
  qInfo("Screenshot: image acquired, opening selection toolbar");
  m_canvas->setScreen(s);
  m_canvas->setGeometry(bounds);
  if (!fit)
    m_canvas->setWindowTargets(windowTargets(s), QCursor::pos() - bounds.topLeft());
  m_canvas->show();
  m_canvas->raise();
  m_canvas->activateWindow();
  m_canvas->setFocus();
}
#ifdef Q_OS_LINUX
static const QString service = "org.freedesktop.portal.Desktop";
static const QString request = "org.freedesktop.portal.Request";
void Capture::endPortal()
{
  if (!m_path.isEmpty())
    QDBusConnection::sessionBus().disconnect(
        service, m_path, request, "Response", this, SLOT(portalResponse(uint, QVariantMap))
    );
  m_path.clear();
  m_pending = false;
}
void Capture::requestPortal()
{
  auto bus = QDBusConnection::sessionBus();
  QString token = "deskconnect" + QUuid::createUuid().toString(QUuid::Id128);
  m_path = "/org/freedesktop/portal/desktop/request/" + bus.baseService().mid(1).replace('.', '_') + "/" + token;
  const auto path = m_path;
  if (!bus.connect(service, path, request, "Response", this, SLOT(portalResponse(uint, QVariantMap)))) {
    endPortal();
    display({}, nullptr, true);
    return;
  }
  auto call = QDBusMessage::createMethodCall(
      service, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Screenshot", "Screenshot"
  );
  call << QString() << QVariantMap{{"handle_token", token}, {"interactive", true}};
  auto *watch = new QDBusPendingCallWatcher(bus.asyncCall(call), this);
  connect(watch, &QDBusPendingCallWatcher::finished, this, [this, path](QDBusPendingCallWatcher *w) {
    QDBusPendingReply<QDBusObjectPath> reply = *w;
    w->deleteLater();
    if (m_path == path && (reply.isError() || reply.value().path() != path)) {
      endPortal();
      display({}, nullptr, true);
    }
  });
  QTimer::singleShot(120000, this, [this, path] {
    if (m_path == path)
      endPortal();
  });
}
void Capture::portalResponse(uint code, const QVariantMap &results)
{
  endPortal();
  if (code == 1)
    return;
  const auto url = QUrl(results.value("uri").toString());
  display(code == 0 && url.isLocalFile() ? QImage(url.toLocalFile()) : QImage(), currentScreen(), true);
}
#endif
} // namespace capture
