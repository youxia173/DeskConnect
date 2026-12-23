// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "MainWindow.h"
#include "StyleUtils.h"
#include "filetransfer/FileTransfer.h"
#include "peer/PeerFiles.h"
#include "share/ScreenPanel.h"
#include "ui_MainWindow.h"
#include "widgets/FileTransferProgressPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QFrame>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTabWidget>

namespace {
class TerminalPanel final : public QFrame
{
public:
  explicit TerminalPanel(bool grid = false) : m_grid(grid) { setObjectName("terminalPanel"); }
protected:
  void paintEvent(QPaintEvent *event) override
  {
    QFrame::paintEvent(event);
    QPainter p(this);
    QColor ink = palette().color(QPalette::WindowText);
    if (m_grid) {
      ink.setAlpha(22);
      p.setPen(ink);
      for (int x = 0; x < width(); x += 18) p.drawLine(x, 0, x, height());
      for (int y = 0; y < height(); y += 18) p.drawLine(0, y, width(), y);
    }
    ink.setAlpha(195);
    p.setPen(ink);
    const int right = width() - 1, bottom = height() - 1;
    for (const auto corner : {QPoint(0, 0), QPoint(right, 0), QPoint(0, bottom), QPoint(right, bottom)}) {
      p.drawLine(corner, corner + QPoint(corner.x() ? -10 : 10, 0));
      p.drawLine(corner, corner + QPoint(0, corner.y() ? -10 : 10));
    }
  }
private:
  bool m_grid;
};

class ScreenCard final : public QLabel
{
protected:
  void paintEvent(QPaintEvent *event) override
  {
    QLabel::paintEvent(event);
    QPainter painter(this);
    const auto color = palette().color(QPalette::WindowText);
    painter.setPen(color);
    const int x = width() - 26, y = 7;
    if (width() > 100) {
      painter.drawRect(x, y, 15, 9);
      painter.drawLine(x + 7, y + 10, x + 7, y + 12);
      painter.drawLine(x + 3, y + 13, x + 11, y + 13);
    }
  }
};

class ConsolePage final : public QWidget
{
public:
  QBoxLayout *sections = nullptr;
protected:
  void resizeEvent(QResizeEvent *event) override
  {
    QWidget::resizeEvent(event);
    if (sections)
      sections->setDirection(width() < 690 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
  }
};

QVBoxLayout *section(QWidget *widget, const QString &title, const QString &field)
{
  auto *layout = new QVBoxLayout(widget);
  layout->setContentsMargins(14, 12, 14, 12);
  auto *heading = new QLabel(title);
  heading->setObjectName("sectionTitle");
  layout->addWidget(heading);
  auto *label = new QLabel(field);
  label->setObjectName("sectionField");
  layout->addWidget(label);
  return layout;
}
} // namespace

void MainWindow::requestPeerListener(const QString &address)
{
  if (address.isEmpty() || m_coreProcess.mode() != CoreMode::Client || !deskflow::isFileTransferEnabled() ||
      Settings::value(Settings::Bluetooth::Enabled).toBool() ||
      !Settings::value(Settings::Security::TlsEnabled).toBool()) {
    m_peerFiles->stop();
    return;
  }
  const auto port = m_peerFiles->start(
      QHostAddress(address), Settings::value(Settings::Security::Certificate).toString(),
      Settings::value(Settings::FileTransfer::ReceiveDir).toString(), deskflow::maxTransferBytes(),
      deskflow::transferSpeedLimitBytesPerSec()
  );
  if (port)
    m_coreProcess.peerPort(port);
  else
    m_peerStatus->setText(tr("副机直传不可用：请检查证书、接收目录和局域网地址。"));
}

void MainWindow::setupConsole()
{
  m_peerFiles = new PeerFiles(this);
  auto *connectionPage = takeCentralWidget();
  auto *tabs = new QTabWidget(this);
  tabs->setObjectName("mainTabs");
  auto *scroll = new QScrollArea(tabs);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  auto *page = new ConsolePage;
  page->setObjectName("terminalPage");
  scroll->setWidget(page);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(16, 12, 16, 10);
  layout->setSpacing(10);
  auto *header = new QHBoxLayout;
  auto *title = new QLabel(tr("多机控制台"));
  title->setObjectName("consoleTitle");
  header->addWidget(title);
  header->addStretch();
  m_overview = new QLabel(page);
  m_overview->setTextFormat(Qt::PlainText);
  m_overview->setWordWrap(true);
  m_overview->setObjectName("consoleOverview");
  m_overview->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  header->addWidget(m_overview, 2);
  layout->addLayout(header);
  auto *body = new QBoxLayout(QBoxLayout::LeftToRight);
  page->sections = body;
  layout->addLayout(body, 1);
  auto *devices = new TerminalPanel;
  auto *mapLayout = section(devices, tr("屏幕布局"), QStringLiteral("SCREEN MAP"));
  auto *map = new TerminalPanel(true);
  map->setMinimumHeight(150);
  m_deviceGrid = new QGridLayout(map);
  m_deviceGrid->setContentsMargins(10, 10, 10, 10);
  m_deviceGrid->setSpacing(15);
  mapLayout->addWidget(map, 1);
  auto *controls = new QHBoxLayout;
  m_layoutEdit = new QPushButton(tr("屏幕布局…"));
  auto *connection = new QPushButton(tr("连接与角色设置…"));
  controls->addWidget(m_layoutEdit);
  controls->addWidget(connection);
  controls->addStretch();
  mapLayout->addLayout(controls);
  body->addWidget(devices, 2);
  auto *side = new QVBoxLayout;
  body->addLayout(side, 1);
  auto *files = new TerminalPanel;
  auto *send = section(files, tr("发送文件"), QStringLiteral("FILE TRANSFER"));
  m_recipient = new QComboBox(files);
  m_recipient->setObjectName("fileRecipient");
  m_sendButton = new QPushButton(tr("选择文件…"), files);
  m_sendButton->setObjectName("consoleSendFiles");
  m_cancelPeer = new QPushButton(tr("取消直传"), files);
  m_peerStatus = new QLabel(files);
  m_peerStatus->setTextFormat(Qt::PlainText);
  m_peerStatus->setWordWrap(true);
  send->addWidget(new QLabel(tr("接收设备")));
  send->addWidget(m_recipient);
  send->addWidget(m_sendButton);
  send->addWidget(m_peerStatus);
  send->addWidget(m_cancelPeer);
  send->addStretch();
  side->addWidget(files, 1);
  auto *clip = new TerminalPanel;
  auto *clipLayout = section(clip, tr("剪贴板"), QStringLiteral("CLIPBOARD"));
  clipLayout->addWidget(new QLabel(tr("文本与图片")));
  auto *scope = new QLabel(tr("沿用主机与副机的同步设置"));
  scope->setWordWrap(true);
  clipLayout->addWidget(scope);
  auto *prefs = new QPushButton(tr("同步设置…"), clip);
  clipLayout->addWidget(prefs);
  clipLayout->addStretch();
  side->addWidget(clip, 1);
  layout->addWidget(m_fileTransferPanel);
  auto *footer = new QHBoxLayout;
  auto *brand = new QLabel(QStringLiteral("DeskConnect"));
  brand->setObjectName("sectionField");
  footer->addWidget(brand);
  footer->addStretch();
  auto *toggle = new QPushButton(ui->btnToggleCore->text(), page);
  footer->addWidget(toggle);
  layout->addLayout(footer);
  tabs->addTab(scroll, tr("控制台"));
  tabs->addTab(connectionPage, tr("连接设置"));
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
  auto *sharing = new ScreenPanel(tabs);
  tabs->addTab(sharing, tr("屏幕共享"));
  connect(sharing, &ScreenPanel::gameShortcutChanged, &m_coreProcess, &CoreProcess::refreshGameMouseKey);
  connect(&m_coreProcess, &CoreProcess::gameMouseChanged, sharing, &ScreenPanel::crossGameChanged);
  connect(&m_coreProcess, &CoreProcess::screenRoutes, sharing, &ScreenPanel::routes);
  connect(&m_coreProcess, &CoreProcess::screenOffer, sharing, &ScreenPanel::screenOffer);
  connect(sharing, &ScreenPanel::announceScreen, &m_coreProcess, &CoreProcess::announceScreen);
  connect(&m_coreProcess, &CoreProcess::connectionStateChanged, sharing, [sharing](ConnectionState state) {
    if (state != ConnectionState::Connected)
      sharing->reset();
  });
  connect(&m_coreProcess, &CoreProcess::processStateChanged, sharing, [sharing](ProcessState state) {
    if (state == ProcessState::Stopping || state == ProcessState::Stopped)
      sharing->reset();
  });
  connect(&m_coreProcess, &CoreProcess::inputFocus, sharing, [this, sharing](const QString &name) {
    const bool host = m_coreProcess.mode() == CoreMode::Server;
    sharing->crossing(!name.isEmpty() && (!host || name != Settings::value(Settings::Core::ComputerName).toString()));
  });
#endif
  tabs->setCurrentWidget(connectionPage);
  auto *appearance = new QWidget(tabs);
  auto *appearanceLayout = new QHBoxLayout(appearance);
  appearanceLayout->setContentsMargins(4, 0, 6, 0);
  auto *theme = new QComboBox(appearance);
  theme->setObjectName("consoleTheme");
  auto *themeLabel = new QLabel(QCoreApplication::translate("SettingsDialog", "Theme"), appearance);
  themeLabel->setObjectName("consoleThemeLabel");
  themeLabel->setBuddy(theme);
  theme->setAccessibleName(themeLabel->text());
  deskflow::gui::setThemeChoices(theme);
  theme->setEnabled(Settings::isWritable());
  connect(theme, &QComboBox::activated, this, [theme] {
    Settings::setValue(Settings::Gui::Theme, theme->currentData().toString());
  });
  connect(Settings::instance(), &Settings::settingsChanged, theme, [theme](const QString &key) {
    if (key == Settings::Gui::Theme)
      theme->setCurrentIndex(theme->findData(deskflow::gui::themeId()));
  });
  connect(Settings::instance(), &Settings::settingsWritableChanged, theme, &QWidget::setEnabled);
#ifdef Q_OS_WIN
  auto *admin = new QCheckBox(tr("以管理员身份启动"), appearance);
  admin->setToolTip(tr("下次启动 DeskConnect 时请求管理员权限，取消授权将以普通权限运行。"));
  admin->setChecked(Settings::value("startup/runAsAdmin").toBool());
  admin->setEnabled(Settings::isWritable());
  connect(Settings::instance(), &Settings::settingsWritableChanged, admin, &QWidget::setEnabled);
  connect(admin, &QCheckBox::toggled, this, [](bool checked) {
    Settings::setValue("startup/runAsAdmin", checked);
  });
  appearanceLayout->addWidget(admin);
  appearanceLayout->addSpacing(12);
#endif
  appearanceLayout->addWidget(themeLabel);
  appearanceLayout->addWidget(theme);
  tabs->setCornerWidget(appearance, Qt::TopRightCorner);
  setCentralWidget(tabs);
  connect(toggle, &QPushButton::clicked, ui->btnToggleCore, &QPushButton::click);
  connect(&m_coreProcess, &CoreProcess::processStateChanged, this, [this, toggle] {
    QTimer::singleShot(0, toggle, [this, toggle] {
      toggle->setText(ui->btnToggleCore->text());
      toggle->setEnabled(ui->btnToggleCore->isEnabled());
    });
  });
  connect(connection, &QPushButton::clicked, this, [tabs] { tabs->setCurrentIndex(1); });
  connect(m_layoutEdit, &QPushButton::clicked, ui->btnConfigureServer, &QPushButton::click);
  connect(prefs, &QPushButton::clicked, this, &MainWindow::openSettings);
  connect(m_recipient, &QComboBox::activated, this, [this] { updateSendFilesAction(); });
  connect(m_sendButton, &QPushButton::clicked, this, &MainWindow::sendFiles);
  connect(m_cancelPeer, &QPushButton::clicked, m_peerFiles, &PeerFiles::cancel);
  connect(m_peerFiles, &PeerFiles::finished, this, [this](bool ok, const QString &) {
    m_peerStatus->setObjectName(ok ? "transferStatus" : "transferWarning");
    m_peerStatus->style()->unpolish(m_peerStatus);
    m_peerStatus->style()->polish(m_peerStatus);
  });
  connect(m_peerFiles, &PeerFiles::status, this, [this](const QString &message) {
    m_peerStatus->setObjectName("transferStatus");
    m_peerStatus->style()->unpolish(m_peerStatus);
    m_peerStatus->style()->polish(m_peerStatus);
    m_peerStatus->setText(message);
    m_cancelPeer->setVisible(m_peerFiles->busy());
  });
  connect(
      m_peerFiles, &PeerFiles::invitation, this,
      [this](const QString &id, const QString &peer, const QStringList &names, qint64 bytes) {
        auto *box = new QMessageBox(
            QMessageBox::Question, tr("副机文件直传"), QString(), QMessageBox::Yes | QMessageBox::No, this
        );
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText);
        box->setText(
            tr("接受来自 %1 的 %2 个文件（%3 字节）？\n%4").arg(peer).arg(names.size()).arg(bytes).arg(names.join("\n"))
        );
        box->setDefaultButton(QMessageBox::No);
        connect(box, &QMessageBox::finished, m_peerFiles, [this, id](int result) {
          m_peerFiles->respond(id, result == QMessageBox::Yes);
        });
        connect(m_peerFiles, &PeerFiles::finished, box, &QWidget::close);
        box->open();
      }
  );
  connect(&m_coreProcess, &CoreProcess::peerBind, this, &MainWindow::requestPeerListener);
  connect(&m_coreProcess, &CoreProcess::peerRoster, m_peerFiles, &PeerFiles::updateRoster);
  connect(&m_coreProcess, &CoreProcess::inputFocus, this, [this](const QString &name) {
    m_focus = name;
    refreshConsole();
  });
  connect(m_peerFiles, &PeerFiles::rosterChanged, this, &MainWindow::refreshConsole);
}

void MainWindow::refreshConsole()
{
  if (!m_recipient)
    return;
  const bool host = m_coreProcess.mode() == CoreMode::Server;
  const auto name = Settings::value(Settings::Core::ComputerName).toString();
  const bool connected = m_coreProcess.connectionState() == ConnectionState::Connected;
  const auto peers = m_peerFiles->recipients();
  const auto primary = m_peerFiles->hostName().isEmpty() ? currentHostname() : m_peerFiles->hostName();
  m_layoutEdit->setVisible(host);
  m_overview->setText(tr("%1  ·  %2    /    %3    /    %4")
                          .arg(
                              name, host ? tr("服务端") : tr("客户端"),
                              Settings::value(Settings::Bluetooth::Enabled).toBool() ? tr("蓝牙 · 仅键鼠")
                                                                                     : tr("IP 局域网"),
                              m_coreProcess.isStarted() ? tr("服务运行中") : tr("未运行")
                          ));
  const auto selected = m_recipient->currentData();
  const bool hadTargets = m_recipient->count() > 0;
  m_recipient->setPlaceholderText(tr("请选择在线设备"));
  m_recipient->clear();
  if (host) {
    for (const auto &p : m_connectedClients)
      m_recipient->addItem(p, p);
  } else if (connected) {
    m_recipient->addItem(tr("%1（主机）").arg(primary), QString());
    for (const auto &p : peers)
      m_recipient->addItem(tr("%1（副机）").arg(p), p);
  }
  const int prior = m_recipient->findData(selected);
  if (prior >= 0 || hadTargets)
    m_recipient->setCurrentIndex(prior);
  m_sendButton->setEnabled(
      !Settings::value(Settings::Bluetooth::Enabled).toBool() && deskflow::isFileTransferEnabled() &&
      m_coreProcess.isStarted() && m_recipient->currentIndex() >= 0
  );
  m_cancelPeer->setVisible(m_peerFiles->busy());
  while (auto *item = m_deviceGrid->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  auto device = [this](int row, int col, const QString &name, const QString &state, bool active) {
    auto *card = new ScreenCard;
    card->setMaximumHeight(94);
    card->setMinimumHeight(58);
    card->setTextFormat(Qt::RichText);
    card->setText(QStringLiteral("<b style='font-size:15pt'>%1</b><br>%2%3")
                      .arg(name.toHtmlEscaped(), state.toHtmlEscaped(),
                           active ? QStringLiteral("<br>") + tr("键鼠焦点").toHtmlEscaped() : QString()));
    card->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    card->setWordWrap(true);
    card->setProperty("consoleCard", true);
    card->setProperty("consoleFocus", active);
    card->setProperty("consoleOffline", state == tr("已配置 · 离线"));
    m_deviceGrid->addWidget(card, row, col, Qt::AlignVCenter);
  };
  if (host && !m_serverConfig.useExternalConfig()) {
    const auto &screens = std::as_const(m_serverConfig).screens();
    const int width = qMax(1, Settings::value(Settings::Server::GridWidth).toInt());
    for (int i = 0; i < screens.size(); ++i) {
      const auto n = screens[i].name();
      if (n.isEmpty())
        continue;
      device(
          i / width, i % width, n,
          n == name                        ? tr("本机 · 服务端")
          : m_connectedClients.contains(n) ? tr("在线副机")
                                           : tr("已配置 · 离线"),
          n == (m_focus.isEmpty() ? name : m_focus)
      );
    }
  } else {
    device(0, 0, name, host ? tr("本机 · 服务端") : tr("本机 · 客户端"), name == m_focus);
    if (!host && connected)
      device(0, 1, primary, tr("在线主机"), false);
    const auto available = host ? m_connectedClients : peers;
    for (int i = 0; i < available.size(); ++i)
      device(1 + i / 3, i % 3, available[i], host ? tr("在线副机") : tr("可直传副机"), available[i] == m_focus);
  }
}
