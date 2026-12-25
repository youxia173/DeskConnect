/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2024 - 2026 Chris Rizzitello <sithord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MainWindow.h"
#include "capture/Capture.h"
#include "peer/PeerFiles.h"
#include "ui_MainWindow.h"

#include "Diagnostic.h"
#include "StyleUtils.h"
#include "WindowsShellContextMenu.h"

#include "bluetooth/BluetoothDialog.h"
#include "dialogs/AboutDialog.h"
#include "dialogs/ClientConfigDialog.h"
#include "dialogs/FingerprintDialog.h"
#include "dialogs/HelpDialog.h"
#include "dialogs/ServerConfigDialog.h"
#include "dialogs/SettingsDialog.h"
#include "widgets/ClipboardProgressPopup.h"
#include "widgets/FileTransferProgressPanel.h"

#include "common/PlatformInfo.h"
#include "common/Settings.h"
#include "common/UrlConstants.h"
#include "common/VersionInfo.h"
#include "gui/Messages.h"
#include "gui/TlsUtility.h"
#include "gui/WifiInfo.h"
#include "gui/core/CoreProcess.h"
#include "gui/core/EthernetBeacon.h"
#include "gui/core/NetworkMonitor.h"
#include "gui/ipc/DaemonIpcClient.h"
#include "gui/widgets/LogDock.h"
#include "net/FingerprintDatabase.h"
#include "widgets/StatusBar.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QVBoxLayout>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMap>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>

#include <memory>

#if defined(Q_OS_MACOS)
#include <ApplicationServices/ApplicationServices.h>
#endif

using namespace deskflow::gui;

MainWindow::MainWindow()
    : ui{std::make_unique<Ui::MainWindow>()},
      m_coreProcess(m_serverConfig),
      m_trayIcon{new QSystemTrayIcon(this)},
      m_guiDupeChecker{new QLocalServer(this)},
      m_daemonIpcClient{new ipc::DaemonIpcClient(this)},
      m_logDock{new LogDock(this)},
      m_statusBar{new StatusBar(this)},
      m_menuFile{new QMenu(this)},
      m_menuEdit{new QMenu(this)},
      m_menuView{new QMenu(this)},
      m_menuHelp{new QMenu(this)},
      m_actionAbout{new QAction(this)},
      m_actionMinimize{new QAction(this)},
      m_actionQuit{new QAction(this)},
      m_actionTrayQuit{new QAction(this)},
      m_actionRestore{new QAction(this)},
      m_actionSettings{new QAction(this)},
      m_actionBluetooth{new QAction(this)},
      m_actionStartCore{new QAction(this)},
      m_actionRestartCore{new QAction(this)},
      m_actionStopCore{new QAction(this)},
      m_actionShowHelp{new QAction(this)},
      m_actionSendFiles{new QAction(this)},
      m_networkMonitor{new NetworkMonitor(this)}
{
  ui->setupUi(this);

  m_fileTransferPanel = new FileTransferProgressPanel(ui->topLevelWidget);
  if (auto *rootLayout = qobject_cast<QVBoxLayout *>(ui->topLevelWidget->layout())) {
    rootLayout->insertWidget(rootLayout->count(), m_fileTransferPanel);
  }

  {
    // Same as tray: Windows SVG assets can paint blank; use the app .ico.
    if (deskflow::platform::isWindows()) {
      setWindowIcon(QIcon(QStringLiteral(":/deskflow.ico")));
    } else {
      setWindowIcon(QIcon::fromTheme(
          kRevFqdnName, QIcon(QStringLiteral(":/icons/%1-%2/apps/64/%3.svg").arg(kAppId, iconMode(), kRevFqdnName))
      ));
    }
  }

  addDockWidget(Qt::BottomDockWidgetArea, m_logDock);

  // Setup Actions
  m_actionAbout->setMenuRole(QAction::AboutRole);
  m_actionAbout->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::HelpAbout));

  m_actionMinimize->setIcon(QIcon::fromTheme(QStringLiteral("window-minimize-pip")));
  m_actionRestore->setIcon(QIcon::fromTheme(QStringLiteral("window-restore-pip")));

  if (!deskflow::platform::isWindows()) {
    m_actionQuit->setShortcut(QKeySequence::Quit);
    m_actionTrayQuit->setShortcut(QKeySequence::Quit);
  }

  m_actionQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionQuit->setMenuRole(QAction::QuitRole);

  m_actionTrayQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionTrayQuit->setMenuRole(QAction::NoRole);

  m_actionSettings->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  m_actionSettings->setMenuRole(QAction::PreferencesRole);
  m_actionSettings->setShortcut(QKeySequence::Preferences);

  m_actionStartCore->setIcon(QIcon::fromTheme(QStringLiteral("system-run")));
  m_actionStartCore->setMenuRole(QAction::NoRole);

  m_actionRestartCore->setVisible(false);
  m_actionRestartCore->setIcon(QIcon::fromTheme(QStringLiteral("view-refresh")));
  m_actionRestartCore->setMenuRole(QAction::NoRole);

  m_actionStopCore->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop));
  m_actionStopCore->setMenuRole(QAction::NoRole);

  m_actionShowHelp->setIcon(QIcon::fromTheme(QStringLiteral("question")));
  m_actionShowHelp->setMenuRole(QAction::NoRole);
  m_actionShowHelp->setShortcut(QKeySequence::HelpContents);

  m_actionSendFiles->setIcon(QIcon::fromTheme(QStringLiteral("document-send")));
  m_actionSendFiles->setMenuRole(QAction::NoRole);
  m_actionSendFiles->setEnabled(false);

  // Setup the Instance Checking
  // In case of a previous crash remove first
  QLocalServer::removeServer(m_guiSocketName);
  m_guiDupeChecker->listen(m_guiSocketName);

  createMenuBar();
  setupControls();
  updateText();
  m_ethernetBeacon = new EthernetBeacon(this);
  setupConsole();
  connectSlots();
  setupTrayIcon();
  updateScreenName();
  setHelpFilePath();

  qDebug().noquote() << "active settings path:" << Settings::settingsPath();

  // Force generation of a certificate on the host
  if (TlsUtility::isEnabled()) {
    if (Settings::value(Settings::Security::KeySize).toInt() < 2048) {
      QMessageBox::information(
          this, kAppName,
          tr("Your current TLS key is smaller than the minimum allowed size, A new key 2048-bit key will be generated.")
      );
      Settings::setValue(Settings::Security::KeySize, 2048);
    }
    if (!TlsUtility::isCertValid()) {
      generateCertificate();
    } else {
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
    }
  }

  applyConfig();
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
  refreshConsole();
  restoreWindow();
  m_geometryTimer.setSingleShot(true);
  m_geometryTimer.setInterval(350);
  connect(&m_geometryTimer, &QTimer::timeout, this, &MainWindow::saveWindowGeometry);

#ifdef Q_OS_MACOS
  // Route native quits (Cmd+Q / Apple menu Quit / Dock "Quit") to the usual close-to-tray decision instead.
  installQuitHandler([this] { return !maybeHideToTray(); });
#endif
}
MainWindow::~MainWindow()
{
  if (m_ethernetBeacon) {
    m_ethernetBeacon->stop();
  }
  // Stop network monitoring
  if (m_networkMonitor) {
    m_networkMonitor->stopMonitoring();
  }

  m_guiDupeChecker->close();
  m_coreProcess.cleanup();
}

void MainWindow::restoreWindow()
{
  const auto saved = Settings::value(Settings::Gui::WindowGeometry).toRect();
  if (!saved.isValid()) {
    adjustSize();
    return;
  }
  auto *target = QGuiApplication::screenAt(saved.center());
  const QRect work = (target ? target : QGuiApplication::primaryScreen())->availableGeometry();
  QRect restored(saved.topLeft(), saved.size().boundedTo(work.size()));
  if (!work.contains(restored))
    restored.moveCenter(work.center());
  setGeometry(restored);
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
  QMainWindow::resizeEvent(event);
  if (isVisible() && windowState() == Qt::WindowNoState)
    m_geometryTimer.start();
}

void MainWindow::moveEvent(QMoveEvent *event)
{
  QMainWindow::moveEvent(event);
  if (isVisible() && windowState() == Qt::WindowNoState)
    m_geometryTimer.start();
}

void MainWindow::saveWindowGeometry()
{
  m_geometryTimer.stop();
  if (!m_saveOnExit || !isVisible())
    return;
  const QRect bounds = normalGeometry();
  if (bounds.isValid())
    Settings::setValue(Settings::Gui::WindowGeometry, bounds);
}

void MainWindow::setupControls()
{
  secureSocket(false);

  ui->btnConfigureServer->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  ui->btnConfigureClient->setIcon(QIcon::fromTheme(QStringLiteral("configure")));

  if (Settings::value(Settings::Core::LastVersion).toString() != kVersion) {
    Settings::setValue(Settings::Core::LastVersion, kVersion);
  }

  if (!Settings::value(Settings::Gui::LogExpanded).toBool()) {
    m_logDock->hide();
  }

  ui->serverOptions->setVisible(false);
  ui->clientOptions->setVisible(false);

  const auto coreMode = Settings::value(Settings::Core::CoreMode).value<Settings::CoreMode>();
  ui->rbModeClient->setChecked(coreMode == Settings::CoreMode::Client);
  ui->rbModeServer->setChecked(coreMode == Settings::CoreMode::Server);

  ui->lineEditName->setValidator(new QRegularExpressionValidator(m_nameRegEx, this));
  ui->lineEditName->setVisible(false);
  ui->lineEditName->installEventFilter(this);

  if (deskflow::platform::isMac()) {
    ui->rbModeServer->setAttribute(Qt::WA_MacShowFocusRect, false);
    ui->rbModeClient->setAttribute(Qt::WA_MacShowFocusRect, false);
    ui->btnSaveServerConfig->setFixedWidth(ui->btnSaveServerConfig->height());
  } else {
    ui->btnSaveServerConfig->setIconSize(QSize(22, 22));
  }
  setStatusBar(m_statusBar);
}

//////////////////////////////////////////////////////////////////////////////
// Begin slots
//////////////////////////////////////////////////////////////////////////////

// remember: using queued connection allows the render loop to run before
// executing the slot. the default is to instantly call the slot when the
// signal is emitted from the thread that owns the receiver's object.
void MainWindow::connectSlots()
{
  connect(Settings::instance(), &Settings::serverSettingsChanged, this, &MainWindow::serverConfigSaving);
  connect(Settings::instance(), &Settings::settingsChanged, this, &MainWindow::settingsChanged);

  connect(&m_coreProcess, &CoreProcess::error, this, &MainWindow::coreProcessError);
  connect(&m_coreProcess, &CoreProcess::logLine, this, &MainWindow::handleLogLine);
  connect(
      &m_coreProcess, &CoreProcess::processStateChanged, this, &MainWindow::coreProcessStateChanged,
      Qt::QueuedConnection
  );
  connect(&m_coreProcess, &CoreProcess::connectionStateChanged, this, &MainWindow::coreConnectionStateChanged);
  connect(&m_coreProcess, &CoreProcess::secureSocket, this, &MainWindow::secureSocket);
  connect(
      &m_coreProcess, &CoreProcess::daemonIpcClientConnectionFailed, this, &MainWindow::daemonIpcClientConnectionFailed
  );
  connect(&m_coreProcess, &CoreProcess::securityLevelChanged, m_statusBar, &StatusBar::setSecurityLevel);
  auto *clipboardPopup = new ClipboardProgressPopup(this);
  connect(&m_coreProcess, &CoreProcess::clipboardProgress, clipboardPopup, &ClipboardProgressPopup::updateProgress);
  connect(&m_coreProcess, &CoreProcess::processStateChanged, clipboardPopup, [clipboardPopup](ProcessState state) {
    if (state == ProcessState::Stopped)
      clipboardPopup->reset();
  });
  connect(&m_coreProcess, &CoreProcess::inputLatencyChanged, m_statusBar, &StatusBar::setInputLatency);

  connect(m_actionAbout, &QAction::triggered, this, &MainWindow::openAboutDialog);
  connect(m_actionMinimize, &QAction::triggered, this, &MainWindow::hide);

  connect(m_actionQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionTrayQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionRestore, &QAction::triggered, this, &MainWindow::showAndActivate);
  connect(m_actionSettings, &QAction::triggered, this, &MainWindow::openSettings);
  connect(m_actionBluetooth, &QAction::triggered, this, &MainWindow::openBluetoothSettings);
  connect(&m_coreProcess, &CoreProcess::bluetoothError, this, [this](const QString &message) {
    QMessageBox::warning(this, tr("蓝牙直连"), message);
    toggleCanRunCore(canRunCore());
  });
  connect(&m_coreProcess, &CoreProcess::bluetoothStatus, this, [this](const QString &message) {
    statusBar()->showMessage(message, 10000);
  });
  connect(m_actionStartCore, &QAction::triggered, this, &MainWindow::startCore);
  connect(m_actionRestartCore, &QAction::triggered, this, &MainWindow::resetCore);
  connect(m_actionStopCore, &QAction::triggered, this, &MainWindow::stopCore);
  connect(m_actionShowHelp, &QAction::triggered, this, &MainWindow::showHelpViewer);
  connect(m_actionSendFiles, &QAction::triggered, this, &MainWindow::sendFiles);
  connect(m_fileTransferPanel, &FileTransferProgressPanel::cancelRequested, this, [this]() {
    m_coreProcess.cancelFileTransfer();
  });
  connect(m_fileTransferPanel, &FileTransferProgressPanel::fullSpeedRequested, this, [this]() {
    m_coreProcess.fileTransferFullSpeed();
    m_fileTransferPanel->setFullSpeedEnabled(false);
  });
  connect(&m_coreProcess, &CoreProcess::fileTransferProgress, this,
          [this](
              bool sending, const QString &fileName, int fileIndex, int fileCount, qint64 bytesDone, qint64 bytesTotal,
              qint64 bytesPerSec, int etaSeconds
          ) {
            m_fileTransferPanel->setHostControlsVisible(true);
            m_fileTransferPanel->updateProgress(
                sending, fileName, fileIndex, fileCount, bytesDone, bytesTotal, bytesPerSec, etaSeconds
            );
          });
  connect(&m_coreProcess, &CoreProcess::fileTransferStatus, this, [this](const QString &status, const QString &detail) {
    if (status == QLatin1String("sending")) {
      const auto msg = tr("Sending %1 file(s)…").arg(detail);
      m_statusBar->showMessage(msg, 4000);
      m_trayIcon->showMessage(kAppName, msg, QSystemTrayIcon::Information, 3000);
      m_fileTransferPanel->setHostControlsVisible(true);
      m_fileTransferPanel->setFullSpeedEnabled(Settings::value(Settings::FileTransfer::LimitSpeed).toBool());
      m_fileTransferPanel->updateProgress(true, tr("(starting…)"), 0, detail.toInt(), 0, 0, 0, -1);
    } else if (status == QLatin1String("fullSpeed")) {
      if (detail == QLatin1String("waiting")) {
        m_statusBar->showMessage(tr("Waiting for peer before full speed…"), 4000);
      } else {
        m_fileTransferPanel->setFullSpeedEnabled(false);
        m_statusBar->showMessage(tr("Speed limit disabled for this transfer"), 4000);
      }
    } else if (status == QLatin1String("ok")) {
      const auto msg = tr("Sent %1 file(s)").arg(detail);
      m_statusBar->showMessage(msg, 5000);
      m_trayIcon->showMessage(kAppName, msg, QSystemTrayIcon::Information, 4000);
      m_fileTransferPanel->transferFinished(true, msg);
    } else if (status == QLatin1String("error")) {
      if (detail == QLatin1String("transfer cancelled")) {
        const auto msg = tr("File transfer cancelled");
        m_statusBar->showMessage(msg, 5000);
        m_fileTransferPanel->transferFinished(false, msg);
      } else if (detail == QLatin1String("connection lost")) {
        const auto msg = tr("File transfer failed: connection lost");
        m_statusBar->showMessage(msg, 8000);
        m_fileTransferPanel->transferFinished(false, msg);
      } else {
        const auto msg = tr("File transfer failed: %1").arg(detail);
        m_statusBar->showMessage(msg, 8000);
        m_fileTransferPanel->transferFinished(false, msg);
        QMessageBox::warning(this, kAppName, msg);
      }
    }
  });
  connect(&m_coreProcess, &CoreProcess::filesReceived, this, [this](int count, const QString &directory) {
    const auto msg = tr("Received %1 file(s) in %2").arg(count).arg(directory);
    m_statusBar->showMessage(msg, 8000);
    m_trayIcon->showMessage(kAppName, msg, QSystemTrayIcon::Information, 5000);
    m_fileTransferPanel->transferFinished(true, msg);
  });

  // Mac os tray will only show a menu
  if (!deskflow::platform::isMac())
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, &MainWindow::trayIconActivated);

  connect(&m_coreProcess, &CoreProcess::connectedClientsChanged, this, &MainWindow::serverClientsChanged);
  connect(&m_coreProcess, &CoreProcess::unrecognisedClient, this, &MainWindow::handleUnrecognisedClient);
  connect(&m_coreProcess, &CoreProcess::connectionRefused, this, &MainWindow::handleConnectionRefused);
  connect(&m_coreProcess, &CoreProcess::retryIn, this, &MainWindow::updateTimeoutDelay);
  connect(&m_coreProcess, &CoreProcess::peerFingerprint, this, &MainWindow::handlePeerFingerprint);
  connect(&m_coreProcess, &CoreProcess::missingKeyboardLayouts, this, &MainWindow::handleMissingKeyboardLayouts);

  // Core is not running yet; always wire Start. processStateChanged rewires to Stop
  // after a real start (including delayed auto-start). Do not pre-wire Stop just because
  // AutoStartCore is true — auto-start may be skipped when this Wi-Fi has no host.
  connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);

  connect(ui->btnRestartCore, &QPushButton::clicked, this, &MainWindow::resetCore);

  connect(ui->comboHostname, &QComboBox::currentTextChanged, this, &MainWindow::remoteHostChanged);
  if (auto *hostnameEdit = ui->comboHostname->lineEdit()) {
    connect(hostnameEdit, &QLineEdit::returnPressed, ui->btnRestartCore, &QPushButton::click);
  }
  connect(ui->btnRemoveHostname, &QToolButton::clicked, this, &MainWindow::removeSelectedHostnameFromHistory);
  connect(ui->cbDirectEthernet, &QCheckBox::toggled, this, &MainWindow::directEthernetToggled);
  connect(m_ethernetBeacon, &EthernetBeacon::peerFound, this, &MainWindow::onDirectPeerFound);
  connect(m_ethernetBeacon, &EthernetBeacon::localNicChanged, this, &MainWindow::onDirectNicChanged);
  connect(m_ethernetBeacon, &EthernetBeacon::addressSetupFailed, this, [this](const QString &reason) {
    if (directEthernetEnabled()) {
      const auto ip = m_coreProcess.mode() == CoreMode::Server ? EthernetBeacon::serverIp()
                                                               : NetworkMonitor::directClientIp();
      QMessageBox::warning(this, kAppName, tr("Could not set the direct Ethernet address %1: %2").arg(ip, reason));
    }
  });

  connect(ui->btnSaveServerConfig, &QPushButton::clicked, this, &MainWindow::saveServerConfig);
  connect(ui->btnConfigureServer, &QPushButton::clicked, this, [this] { showConfigureServer(""); });
  connect(ui->btnConfigureClient, &QPushButton::clicked, this, [this] { showConfigureClient(); });
  connect(ui->lblComputerName, &QLabel::linkActivated, this, &MainWindow::openSettings);

  connect(ui->rbModeServer, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);
  connect(ui->rbModeClient, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);

  connect(m_logDock->toggleViewAction(), &QAction::toggled, this, &MainWindow::toggleLogVisible);

  connect(m_statusBar, &StatusBar::requestShowMyFingerprints, this, &MainWindow::showMyFingerprint);
  connect(m_statusBar, &StatusBar::requestUpdateVersion, this, [this] { m_versionChecker.showRelease(this); });
  connect(&m_versionChecker, &VersionChecker::updateFound, m_statusBar, &StatusBar::updateFound);

  connect(m_guiDupeChecker, &QLocalServer::newConnection, this, &MainWindow::onDuplicateInstanceConnected);

  connect(ui->btnEditName, &QPushButton::clicked, this, &MainWindow::showHostNameEditor);

  connect(ui->lineEditName, &QLineEdit::editingFinished, this, &MainWindow::setHostName);

  connect(m_networkMonitor, &NetworkMonitor::ipAddressesChanged, this, [this](const QStringList &addresses) {
    updateIpLabel(addresses);
    // Client: local IP change usually means Wi-Fi changed — refresh remembered host when idle.
    scheduleHostnameWifiRefresh();
  });
}

void MainWindow::toggleLogVisible(bool visible)
{
  // When the main window is hidden e.g. close to tray / minimized), this also triggers the log visibility toggle,
  // but we don't want to hide the log in this case since we would need to un-hide it when the window is shown again.
  if (!isVisible() || isMinimized()) {
    qDebug() << "not toggling log, window not visible";
    return;
  }

  Settings::setValue(Settings::Gui::LogExpanded, visible);
}

void MainWindow::settingsChanged(const QString &key)
{
  if (key == Settings::Gui::Theme) {
    applyAppTheme();
    updateNetworkInfo();
#ifdef Q_OS_WIN
    setWindowIcon(QIcon(QStringLiteral(":/deskflow.ico")));
#else
    setWindowIcon(QIcon::fromTheme(QStringLiteral("%1-%2").arg(kAppId, iconMode())));
#endif
    setTrayIcon();
    return;
  }

  if (key == Settings::FileTransfer::Enabled || key == Settings::FileTransfer::ReceiveDir ||
      key == Settings::FileTransfer::MaxSpeedMibs || key == Settings::FileTransfer::LimitSpeed ||
      key == Settings::FileTransfer::MaxSizeMb || key == Settings::Security::Certificate ||
      key == Settings::Security::TlsEnabled || key == Settings::Bluetooth::Enabled) {
    m_peerFiles->stop();
    m_coreProcess.peerPort(0);
    m_coreProcess.peerPort(-1);
  }
  if (key == Settings::FileTransfer::Enabled) {
    updateSendFilesAction();
  }

  if (key == Settings::Gui::ShellSendMenu && deskflow::gui::WindowsShellContextMenu::isSupported()) {
    if (Settings::value(Settings::Gui::ShellSendMenu).toBool()) {
      deskflow::gui::WindowsShellContextMenu::setEnabled(true);
    }
  }

  if (key == Settings::Log::Level) {
    m_coreProcess.applyLogLevel();
    return;
  }

  if (key == Settings::Core::ComputerName)
    updateScreenName();

  if ((key == Settings::Security::Certificate) || (key == Settings::Security::KeySize) ||
      (key == Settings::Security::TlsEnabled) || (key == Settings::Security::CheckPeers)) {
    if (TlsUtility::isEnabled()) {
      if (!TlsUtility::isCertValid()) {
        qWarning() << tr("invalid certificate, generating a new one");
        TlsUtility::generateCertificate();
      }
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
      updateFingerprintButton();
    }
    updateSecurityIcon(m_statusBar->securityIconVisible());
    return;
  }
}

void MainWindow::serverConfigSaving()
{
  m_serverConfig.commit();
}

void MainWindow::trayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
  if (reason != QSystemTrayIcon::Trigger)
    return;
  isVisible() ? hide() : showAndActivate();
}

void MainWindow::coreProcessError(CoreProcess::Error error)
{
  if (error == CoreProcess::Error::AddressMissing) {
    QMessageBox::warning(
        this, tr("Address missing"), tr("Please enter the hostname or IP address of the other computer.")
    );
  } else if (error == CoreProcess::Error::StartFailed) {
    show();
    auto message = tr("The Core executable could not be started.\n"
                      "Please check if you have sufficient permissions to run %1.")
                       .arg(kCoreBinName);

    if (Settings::value(Settings::Core::CoreMode) == Settings::CoreMode::Server) {
      const auto mode =
          Settings::value(Settings::Server::ExternalConfigFile).toBool() ? tr("read") : tr("read and write");
      message.append(tr("\nAdditionally, check you are able to %1 the server config file: %2")
                         .arg(mode, Settings::serverConfigFile()));
    }
    QMessageBox::warning(this, kAppName, message);
  }
}

void MainWindow::startCore()
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    m_ssidWhenStarted.clear();
    m_coreProcess.start();
    return;
  }
  m_directUserHold = false;
  if (directEthernetEnabled()) {
    const auto nic = NetworkMonitor::ethernetNic(
        m_coreProcess.mode() == CoreMode::Server ? EthernetBeacon::serverIp() : NetworkMonitor::directClientIp()
    );
    if (!m_ethernetBeacon->addressReady()) {
      if (NetworkMonitor::ethernetInterfaceName().isEmpty()) {
        QMessageBox::information(this, kAppName, tr("Connect a dedicated Ethernet cable before starting."));
        return;
      }
      m_ethernetBeacon->start(m_coreProcess.mode() == CoreMode::Server);
      m_ethernetBeacon->retryAddressSetup();
      m_directPendingStart = true;
      const auto ip = m_coreProcess.mode() == CoreMode::Server ? EthernetBeacon::serverIp()
                                                               : NetworkMonitor::directClientIp();
      statusBar()->showMessage(
          tr("Preparing wired address %1; authorize the network change if prompted.").arg(ip),
          10000
      );
      return;
    }
    if (!nic) {
      QMessageBox::information(
          this, kAppName,
          tr("The Ethernet adapter is not ready. Connect the dedicated cable and retry.")
      );
      return;
    }
    Settings::setValue(Settings::Core::Interface, nic->ip);
    if (m_coreProcess.mode() == CoreMode::Client) {
      const QSignalBlocker blocker(ui->comboHostname);
      ui->comboHostname->setEditText(EthernetBeacon::serverIp());
      remoteHostChanged(EthernetBeacon::serverIp());
    }
  }

  // Save current IP state when server starts
  if (m_coreProcess.mode() == CoreMode::Server && Settings::value(Settings::Core::Interface).toString().isEmpty()) {
    m_serverStartIPs = NetworkMonitor::validAddresses();
    m_serverStartSuggestedIP = m_serverStartIPs.isEmpty() ? "" : m_serverStartIPs.first();
  }

  if (m_coreProcess.mode() == CoreMode::Client) {
    m_ssidWhenStarted = WifiInfo::currentSsid();
    qDebug() << "client start on wifi" << m_ssidWhenStarted;
  } else {
    m_ssidWhenStarted.clear();
  }

  m_actionStartCore->setVisible(false);
  m_actionRestartCore->setVisible(true);
  m_directPendingStart = false;
  m_coreProcess.start();
}

void MainWindow::stopCore()
{
  qDebug() << "stopping core process";
  m_directPendingStart = false;
  if (directEthernetEnabled()) {
    m_directUserHold = true;
  }
  m_coreProcess.stop();
  m_actionStartCore->setVisible(true);
  m_actionRestartCore->setVisible(false);
  // Process stop is async; host refresh runs when state becomes Stopped (+ delayed retries).
}

void MainWindow::clearSettings()
{
  qDebug() << "clearing settings";

  m_networkMonitor->stopMonitoring();

  disconnect(&m_coreProcess, nullptr, this, nullptr);
  disconnect(&m_versionChecker, nullptr, this, nullptr);
  disconnect(m_guiDupeChecker, nullptr, this, nullptr);
  disconnect(m_trayIcon, nullptr, this, nullptr);
  disconnect(m_logDock->toggleViewAction(), nullptr, this, nullptr);

  m_coreProcess.stop();
  m_coreProcess.clearSettings();

  m_saveOnExit = false;
  diagnostic::clearSettings(true);
}

bool MainWindow::saveServerConfig()
{
  QString fileName = QFileDialog::getSaveFileName(this, tr("Save server configuration as..."));

  if (!fileName.isEmpty() && !m_serverConfig.save(fileName)) {
    QMessageBox::warning(this, tr("Save failed"), tr("Could not save server configuration to file."));
    return true;
  }

  return false;
}

void MainWindow::openAboutDialog()
{
  AboutDialog about(this);
  about.exec();
}

void MainWindow::openSettings()
{
  auto dialog = SettingsDialog(this, m_serverConfig);

  connect(&dialog, &SettingsDialog::requestRemoveAllSettings, this, &MainWindow::clearSettings, Qt::UniqueConnection);
  connect(&dialog, &SettingsDialog::requestCheckUpdates, &dialog, [this, &dialog] { m_versionChecker.checkLatest(&dialog); });
  connect(&dialog, &SettingsDialog::requestSaveLog, m_logDock->saveAction(), &QAction::trigger);
  if (dialog.exec() == QDialog::Accepted) {
    Settings::save();
    if (dialog.savedThemeOnly())
      return;
    disconnect(&dialog, &SettingsDialog::requestRemoveAllSettings, nullptr, nullptr);

    applyConfig();

    if (m_coreProcess.isStarted()) {
      m_coreProcess.restart();
    }
  }
}

void MainWindow::openBluetoothSettings()
{
  // Changing transport while a key is held must first release the old session.
  // Restrict edits to stopped state so config applies as one operation.
  if (m_coreProcess.processState() != ProcessState::Stopped) {
    QMessageBox::information(this, tr("蓝牙直连"), tr("请先停止当前连接，再修改蓝牙设置。"));
    return;
  }
  bluetooth::Dialog dialog(this);
  if (dialog.exec() == QDialog::Accepted) {
    updateModeControls();
    updateSendFilesAction();
  }
}

void MainWindow::resetCore()
{
  m_coreProcess.restart();
}

void MainWindow::showMyFingerprint()
{
  FingerprintDialog fingerprintDialog(this, m_fingerprint);
  fingerprintDialog.exec();
}

void MainWindow::coreModeToggled(bool checked)
{
  // this method is called when rbClient or rbServer toggles
  // with both being in the same group one must be turned on if the other is turned off
  // only react to toggle on to avoid calling everything twice when the user switches modes
  if (!checked)
    return;

  Settings::CoreMode mode = Settings::CoreMode::None;

  if (ui->rbModeServer->isChecked())
    mode = Settings::CoreMode::Server;
  if (ui->rbModeClient->isChecked())
    mode = Settings::CoreMode::Client;

  qDebug() << QStringLiteral("change mode to: %1").arg(QVariant::fromValue(mode).toString());

  if (m_coreProcess.isStarted() && m_coreProcess.mode() != mode)
    m_coreProcess.stop();
  m_coreProcess.setMode(mode);

  Settings::setValue(Settings::Core::CoreMode, mode);
  Settings::save();

  if (directEthernetEnabled()) {
    syncDirectEthernet();
  }

  updateModeControls();
}

void MainWindow::updateModeControls()
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;

  ui->serverOptions->setVisible(isServer);
  ui->clientOptions->setVisible(isClient);
  ui->lblNoMode->setVisible(!isServer && !isClient);
  const bool bluetoothEnabled = Settings::value(Settings::Bluetooth::Enabled).toBool();
  ui->comboHostname->setEnabled(!bluetoothEnabled);
  ui->cbDirectEthernet->setEnabled(!bluetoothEnabled);
  toggleCanRunCore(canRunCore());

  ui->lblIpAddresses->setVisible(
      (isClient && (bluetoothEnabled || !Settings::value(Settings::Core::Interface).toString().isEmpty())) || isServer
  );

  if (ui->lblIpAddresses->isVisible())
    updateNetworkInfo();

  if (isServer || isClient) {
    m_networkMonitor->startMonitoring();
  } else {
    m_networkMonitor->stopMonitoring();
  }

  if (isServer || isClient)
    updateModeControlLabels();
}

void MainWindow::updateModeControlLabels()
{
  const bool isServer = m_coreProcess.mode() == CoreMode::Server;
  const bool isStarted = m_coreProcess.isStarted();

  QString startText;
  QString stopText;
  QIcon startIcon;
  QIcon stopIcon;

  if (isServer) {
    startText = tr("Start");
    stopText = tr("Stop");
    startIcon = QIcon::fromTheme(QStringLiteral("system-run"));
    stopIcon = QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop);
  } else {
    startText = tr("Connect");
    stopText = tr("Disconnect");
    startIcon = QIcon::fromTheme(QStringLiteral("network-connect"));
    stopIcon = QIcon::fromTheme(QStringLiteral("network-disconnect"));
  }

  m_actionStartCore->setText(startText);
  m_actionStartCore->setIcon(startIcon);
  m_actionStopCore->setText(stopText);
  m_actionStopCore->setIcon(stopIcon);

  if (isStarted) {
    ui->btnToggleCore->setText(stopText);
    ui->btnToggleCore->setIcon(stopIcon);
  } else {
    ui->btnToggleCore->setText(startText);
    ui->btnToggleCore->setIcon(startIcon);
  }
}

void MainWindow::updateSecurityIcon(bool visible)
{
  m_statusBar->setSecurityIconVisible(visible);
  if (!visible)
    return;
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
}

void MainWindow::updateNetworkInfo()
{
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  if (mode == CoreMode::Server)
    updateIpLabel(NetworkMonitor::validAddresses());
  else
    updateIpLabel({Settings::value(Settings::Core::Interface).toString()});
}

void MainWindow::serverConnectionConfigureClient(const QString &clientName)
{
  m_serverConfigDialogVisible = true;
  ServerConfigDialog dialog(this, m_serverConfig);
  if (dialog.addClient(clientName) && dialog.exec() == QDialog::Accepted) {
    m_coreProcess.restart();
  }
  m_serverConfigDialogVisible = false;
}

//////////////////////////////////////////////////////////////////////////////
// End slots
//////////////////////////////////////////////////////////////////////////////

void MainWindow::open()
{
  // Pick the host bound to the Wi-Fi that is connected right now (before auto-start).
  scheduleHostnameWifiRefresh();

  if (!Settings::value(Settings::Gui::Autohide).toBool())
    showAndActivate();
  else if (deskflow::platform::isMac())
    // macOS to call hide after this function ends
    QTimer::singleShot(1, this, &MainWindow::hide);
  else
    hide();

  // if a critical error was shown just before the main window (i.e. on app
  // load), it will be hidden behind the main window. therefore we need to raise
  // it up in front of the main window.
  // HACK: because the `onShown` event happens just as the window is shown, the
  // message box has a chance of being raised under the main window. to solve
  // this we delay the error dialog raise by a split second. this seems a bit
  // hacky and fragile, so maybe there's a better approach.
  const auto kCriticalDialogDelay = 100;
  QTimer::singleShot(kCriticalDialogDelay, this, &messages::raiseCriticalDialog);

  if (Settings::value(Settings::Gui::AutoUpdateCheck).toBool()) {
    m_versionChecker.checkLatest();
  } else {
    qDebug() << "skipping check for new version, disabled";
  }

  // Wait briefly for Wi-Fi SSID so we don't auto-connect using another network's IP.
  QTimer::singleShot(600, this, &MainWindow::maybeAutoStartCore);
}

void MainWindow::createMenuBar()
{
  m_menuFile->addAction(m_actionStartCore);
  m_menuFile->addAction(m_actionRestartCore);
  m_menuFile->addAction(m_actionStopCore);
  m_menuFile->addSeparator();
  m_menuFile->addAction(m_actionSendFiles);
  m_menuFile->addSeparator();
  m_menuFile->addAction(m_actionQuit);

  m_menuEdit->addAction(m_actionSettings);
  m_menuEdit->addAction(m_actionBluetooth);

  m_menuView->addAction(m_logDock->toggleViewAction());
  m_menuView->addAction(m_logDock->folderAction());
  m_menuView->addAction(m_logDock->saveAction());
  connect(m_logDock->saveAction(), &QAction::triggered, this, [this] {
    auto *dialog = QApplication::activeModalWidget();
    const bool service = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>() ==
                         Settings::ProcessMode::Service;
    m_logDock->saveLogAs(dialog ? dialog : this, m_coreProcess.logFilePath(),
                         service || Settings::value(Settings::Log::ToFile).toBool());
  });
  connect(m_logDock->folderAction(), &QAction::triggered, this, [this] {
    LogDock::openLogFolder(this, m_coreProcess.logFilePath());
  });

  m_menuHelp->addAction(m_actionAbout);
  m_menuHelp->addAction(m_actionShowHelp);

  auto menuBar = new QMenuBar(this);
  menuBar->addMenu(m_menuFile);
  menuBar->addMenu(m_menuEdit);
  menuBar->addMenu(m_menuView);
  menuBar->addMenu(m_menuHelp);

  setMenuBar(menuBar);
}

void MainWindow::setupTrayIcon()
{
  auto trayMenu = new QMenu(this);
  trayMenu->addActions(
      {m_actionStartCore, m_actionRestartCore, m_actionStopCore, m_actionSendFiles, m_actionMinimize, m_actionRestore,
       m_actionTrayQuit}
  );
  trayMenu->insertSeparator(m_actionSendFiles);
  trayMenu->insertSeparator(m_actionMinimize);
  trayMenu->insertSeparator(m_actionTrayQuit);
  m_trayIcon->setContextMenu(trayMenu);
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
  auto *captureTools = new capture::Capture(this, trayMenu, m_actionMinimize);
#ifdef Q_OS_LINUX
  connect(this, &MainWindow::captureRequested, captureTools,
          [captureTools](bool pinClipboard) { captureTools->trigger(pinClipboard ? 1 : 0); });
#else
  Q_UNUSED(captureTools);
#endif
#endif

  setTrayIcon();
  m_trayIcon->show();
}

void MainWindow::applyConfig()
{
  if (Settings::value(Settings::Gui::ShowVersionInTitle).toBool()) {
    setWindowTitle(QStringLiteral("%1 - %2").arg(kAppName, kDisplayVersion));
  } else {
    setWindowTitle(kAppName);
  }

  loadHostnameHistory();

  const bool requestedDirectEthernet = Settings::value(Settings::Core::DirectEthernet).toBool();
  const bool directEthernet = requestedDirectEthernet && !Settings::value(Settings::Bluetooth::Enabled).toBool() &&
                              !NetworkMonitor::ethernetInterfaceName().isEmpty();
  Settings::setValue(Settings::Core::DirectEthernet, directEthernet);
  {
    const QSignalBlocker blocker(ui->cbDirectEthernet);
    ui->cbDirectEthernet->setChecked(directEthernet);
  }
  if (directEthernet) {
    syncDirectEthernet();
  } else if (requestedDirectEthernet) {
    syncDirectEthernet();
    Settings::save();
  }

  updateFingerprintButton();
  setTrayIcon();

  if (const auto ip = Settings::value(Settings::Core::Interface).toString(); !ip.isEmpty()) {
    m_serverStartIPs = {ip};
    m_serverStartSuggestedIP = ip;
  }

  coreModeToggled(true);
}

void MainWindow::saveSettings() const
{
  if (ui->rbModeClient->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Client);
  } else if (ui->rbModeServer->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Server);
  }
  if (!currentHostname().isEmpty())
    Settings::setValue(Settings::Client::RemoteHost, currentHostname());
  Settings::save();
}

void MainWindow::setTrayIcon()
{
  // Resource paths must include .svg; kRevFqdnName is e.g. org.deskconnect.deskconnect
  static const auto fallbackPath = QStringLiteral(":/icons/%1-%2/apps/64/%3.svg");
  static const auto winIcoPath = QStringLiteral(":/deskflow.ico");

  // Windows tray is unreliable with our SVG assets (PNG-in-SVG often paints blank once
  // the SVG plugin loads). Always use the app .ico there so close-to-tray stays visible.
  if (deskflow::platform::isWindows()) {
    m_trayIcon->setIcon(QIcon(winIcoPath));
    return;
  }

  auto applyTrayIcon = [this](QIcon icon) { m_trayIcon->setIcon(icon); };

  QString themeIcon = kRevFqdnName;
  if (!Settings::value(Settings::Gui::SymbolicTrayIcon).toBool()) {
    if (deskflow::platform::isMac())
      applyTrayIcon(QIcon::fromTheme(themeIcon));
    else
      applyTrayIcon(QIcon(fallbackPath.arg(kAppId, QStringLiteral("dark"), themeIcon)));
    return;
  }

  themeIcon.append(QStringLiteral("-symbolic"));

  auto icon = QIcon::fromTheme(themeIcon, QIcon(fallbackPath.arg(kAppId, iconMode(), themeIcon)));
  icon.setIsMask(true);
  applyTrayIcon(icon);
}

void MainWindow::handleLogLine(const QString &line)
{
  m_logDock->appendLine(line);
}

void MainWindow::handleUnrecognisedClient(const QString &clientName)
{
  if (m_ignoredClients.contains(clientName)) {
    qDebug("ignoring %s:", qPrintable(clientName));
    return;
  }

  if (m_newClientPromptShowing || m_serverConfigDialogVisible)
    return;

  if (Settings::value(Settings::Server::ExternalConfig).toBool())
    return;

  if (m_serverConfig.isFull() || m_serverConfig.screenExists(clientName))
    return;

  m_newClientPromptShowing = true;

  showAndActivate();

  if (deskflow::gui::messages::showNewClientPrompt(this, clientName)) {
    serverConnectionConfigureClient(clientName);
  } else {
    m_ignoredClients.insert(clientName);
  }

  m_newClientPromptShowing = false;
}

void MainWindow::handleConnectionRefused(deskflow::core::ConnectionRefusal reason)
{
  if (reason != deskflow::core::ConnectionRefusal::AlreadyConnected)
    return;

  if (!isVisible() || m_clientErrorVisible)
    return;

  m_clientErrorVisible = true;
  showAndActivate();

  const auto address = Settings::value(Settings::Client::RemoteHost).toString();
  QMessageBox::warning(
      this, tr("%1 Connection Error").arg(kAppName),
      tr("<p>Failed to connect to the server '%1'.</p>"
         "<p>A Client with your name is already connected to the server.</p>"
         "Please ensure that you're using a unique name and that only a "
         "single instance of the client process is running.</p>")
          .arg(address)
  );

  m_clientErrorVisible = false;
}

void MainWindow::handleMissingKeyboardLayouts(const QString &layouts)
{
  if (Settings::value(Settings::Gui::IgnoreMissingKeyboardLayouts).toBool())
    return;

  QMessageBox msgBox(this);
  msgBox.setIcon(QMessageBox::Warning);
  msgBox.setWindowTitle(tr("Missing Keyboard Layouts"));
  msgBox.setText(tr("<p>Keyboard layout support requires matching layouts on all computers. "
                    "The following layouts from the other computer are not installed on this computer:</p>"
                    "<p><b>%1</b></p>"
                    "<p>Please install them to enable support for these layouts.</p>")
                     .arg(layouts));

  auto *checkBox = new QCheckBox(tr("Don't show this again"), &msgBox);
  msgBox.setCheckBox(checkBox);
  msgBox.exec();

  if (checkBox->isChecked()) {
    Settings::setValue(Settings::Gui::IgnoreMissingKeyboardLayouts, true);
  }
}

void MainWindow::handlePeerFingerprint(const QString &fingerprint)
{
  const auto sha256Text = QString(fingerprint).remove(':');
  const Fingerprint sha256 = {QCryptographicHash::Sha256, QByteArray::fromHex(sha256Text.toLatin1())};

  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  if ((isClient && m_checkedServers.contains(sha256Text)) || (!isClient && m_checkedClients.contains(sha256Text))) {
    qDebug("ignoring fingerprint, already handled");
    return;
  }

  FingerprintDatabase db;
  db.read(trustedFingerprintDatabase());

  if (db.isTrusted(sha256)) {
    qDebug("fingerprint is trusted");
    return;
  }

  if (isClient) {
    m_checkedServers.append(sha256Text);
    m_coreProcess.stop();
  } else {
    m_checkedClients.append(sha256Text);
  }

  auto mode = isClient ? FingerprintDialogMode::Client : FingerprintDialogMode::Server;
  FingerprintDialog fingerprintDialog(this, m_fingerprint, mode, sha256);

  if (fingerprintDialog.exec() == QDialog::Accepted) {
    db.addTrusted(sha256);
    if (!db.write(trustedFingerprintDatabase())) {
      qCritical().noquote() << "unable to write fingerprint to db:" << trustedFingerprintDatabase();
      m_coreProcess.stop();
      return;
    }
    if (isClient) {
      m_checkedServers.removeAll(sha256Text);
      m_coreProcess.start();
    } else {
      m_checkedClients.removeAll(sha256Text);
    }
  }
}

bool MainWindow::maybeHideToTray()
{
  if (!Settings::value(Settings::Gui::CloseToTray).toBool()) {
    return false;
  }

  if (Settings::value(Settings::Gui::CloseReminder).toBool()) {
    messages::showCloseReminder(this);
    Settings::setValue(Settings::Gui::CloseReminder, false);
  }
  qApp->setQuitOnLastWindowClosed(false);
  qDebug() << "hiding to tray";
  setTrayIcon();
  if (!m_trayIcon->isVisible()) {
    m_trayIcon->show();
  }
  hide();
  return true;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
  if (event->spontaneous() && maybeHideToTray()) {
    event->ignore();
    return;
  }

  if (m_saveOnExit) {
    saveWindowGeometry();
    // Once the user has started the core, keep auto-reconnect on next launch.
    // Do not clear the preference just because they quit while stopped.
    if (m_coreProcess.isStarted()) {
      Settings::setValue(Settings::Gui::AutoStartCore, true);
    }
  }
  qDebug() << "quitting application";

  // any connected dock view acitons will be triggered
  // disconnect them before accepting the event
  disconnect(m_logDock->toggleViewAction(), &QAction::toggled, nullptr, nullptr);

  event->accept();
  QApplication::quit();
}

void MainWindow::showFirstConnectedMessage()
{
  if (Settings::value(Settings::Gui::ShownFirstConnectedMessage).toBool())
    return;
  Settings::setValue(Settings::Gui::ShownFirstConnectedMessage, true);
  messages::showFirstConnectedMessage(this);
}

void MainWindow::updateStatus()
{
  using enum ProcessState;
  const auto connection = m_coreProcess.connectionState();
  const auto process = m_coreProcess.processState();
  const bool isServer = (m_coreProcess.mode() == CoreMode::Server);
  if (process == Stopped || process == Started) {
    updateNetworkInfo();
    ui->btnEditName->setVisible(process == Stopped);
  }
  m_statusBar->setStatus(connection, process, isServer);
}

void MainWindow::coreProcessStateChanged(ProcessState state)
{
  using enum ProcessState;
  updateStatus();
  if (state == Stopped || state == Stopping) {
    m_peerFiles->stop();
    m_connectedClients.clear();
    m_focus.clear();
  }
  if (state == Started) {
    qDebug() << "recording that core has started";
    Settings::setValue(Settings::Gui::AutoStartCore, true);
    if (m_coreProcess.mode() == CoreMode::Server &&
        !Settings::value(Settings::Gui::ShownServerFirstStartMessage).toBool()) {
      qDebug() << "starting core server for first time";
      messages::showFirstServerStartMessage(this);
      Settings::setValue(Settings::Gui::ShownServerFirstStartMessage, true);
    }
  }

  if (state == Started || state == Starting || state == RetryPending) {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(true);
    m_actionStartCore->setVisible(false);
    m_actionRestartCore->setVisible(true);
    m_actionStopCore->setEnabled(true);

    if (state == Starting) {
      saveSettings();
    }

  } else {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(false);
    m_actionStartCore->setVisible(true);
    m_actionRestartCore->setVisible(false);
    m_actionStopCore->setEnabled(false);

    if (state == Stopped) {
      m_ssidWhenStarted.clear();
      scheduleHostnameWifiRefresh();
      if (m_directPendingStart && directEthernetEnabled() && !m_directUserHold) {
        if (m_ethernetBeacon->addressReady()) {
          m_directPendingStart = false;
          QTimer::singleShot(0, this, [this] {
            if (directEthernetEnabled() && m_coreProcess.processState() == ProcessState::Stopped && !m_directUserHold)
              startCore();
          });
        }
      }
    }
  }
  updateModeControlLabels();
  updateSendFilesAction();
}

void MainWindow::coreConnectionStateChanged(ConnectionState state)
{
  qDebug() << "core connection state changed:" << static_cast<int>(state);

  updateStatus();

  // always assume connection is not secure when connection changes
  // to anything except connected. the only way the padlock shows is
  // when the correct TLS version string is detected.
  if (state != ConnectionState::Connected) {
    m_peerFiles->stop();
    m_focus.clear();
    secureSocket(false);
    // Mid-transfer disconnect leaves the progress strip stuck and crushing the form.
    if (m_fileTransferPanel != nullptr && m_fileTransferPanel->isVisible()) {
      m_fileTransferPanel->transferFinished(false, tr("Connection lost"));
    }
  } else {
    rememberSuccessfulHost();
    if (isVisible()) {
      showFirstConnectedMessage();
    }
  }
  updateSendFilesAction();
}

void MainWindow::updateFingerprintButton()
{
  m_statusBar->setBtnFingerprintVisible(TlsUtility::isEnabled() && !m_fingerprint.data.isEmpty());
}

void MainWindow::hide()
{
  saveWindowGeometry();
#ifdef Q_OS_MACOS
  macOSNativeHide();
#else
  QMainWindow::hide();
#endif
  m_actionRestore->setVisible(true);
  m_actionMinimize->setVisible(false);
}

void MainWindow::changeEvent(QEvent *e)
{
  QMainWindow::changeEvent(e);
  if (e->type() == QEvent::PaletteChange) {
    updateIconTheme();
    if (deskflow::platform::isWindows()) {
      setWindowIcon(QIcon(QStringLiteral(":/deskflow.ico")));
    } else {
      setWindowIcon(QIcon::fromTheme(
          kRevFqdnName, QIcon(QStringLiteral(":/icons/%1-%2/apps/64/%3.svg").arg(kAppId, iconMode(), kRevFqdnName))
      ));
    }
    setTrayIcon();
  } else if (e->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    if (auto *theme = findChild<QComboBox *>("consoleTheme")) {
      setThemeChoices(theme);
      const auto label = QCoreApplication::translate("SettingsDialog", "Theme");
      findChild<QLabel *>("consoleThemeLabel")->setText(label);
      theme->setAccessibleName(label);
    }
    updateModeControlLabels();
    updateNetworkInfo();
    updateStatus();
    serverClientsChanged({});
    updateText();
  }
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
  if (obj != ui->lineEditName || event->type() != QEvent::KeyPress)
    return false;
  if (const auto keyEvent = static_cast<QKeyEvent *>(event); keyEvent->key() != Qt::Key_Escape)
    return false;
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  ui->lineEditName->setText(Settings::value(Settings::Core::ComputerName).toString());
  toggleCanRunCore(canRunCore());
  return true;
}

void MainWindow::updateText()
{
  m_menuFile->setTitle(tr("&File"));
  m_menuEdit->setTitle(tr("&Edit"));
  m_menuView->setTitle(tr("&View"));
  m_menuHelp->setTitle(tr("&Help"));

  m_actionMinimize->setText(tr("&Minimize to tray"));
  m_actionQuit->setText(tr("&Quit"));
  m_actionTrayQuit->setText(tr("&Quit"));
  //: %1 will be the replaced with the appname
  m_actionRestore->setText(tr("&Open %1").arg(kAppName));
  m_actionSettings->setText(tr("&Preferences"));
  m_actionBluetooth->setText(tr("蓝牙直连…"));
  m_actionStartCore->setText(tr("&Start"));
  m_actionRestartCore->setText(tr("Rest&art"));
  m_actionStopCore->setText(tr("S&top"));
  m_actionSendFiles->setText(tr("Send &files…"));
  m_actionSendFiles->setShortcut(QKeySequence(tr("Ctrl+Shift+F")));
  //: %1 will be the replaced with the appname
  m_actionAbout->setText(tr("About %1...").arg(kAppName));

  m_actionShowHelp->setText(tr("View &Help"));

  //: start / restart core shortcut
  m_actionStartCore->setShortcut(QKeySequence(tr("Ctrl+S")));
  m_actionRestartCore->setShortcut(QKeySequence(tr("Ctrl+S")));

  //: stop core shortcut
  m_actionStopCore->setShortcut(QKeySequence(tr("Ctrl+T")));

  if (deskflow::platform::isWindows()) {
    //: Quit shortcut
    m_actionQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
    m_actionTrayQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
  }
}

void MainWindow::showConfigureServer(const QString &message)
{
  ServerConfigDialog dialog(this, serverConfig());
  dialog.message(message);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
}

void MainWindow::showConfigureClient()
{
  ClientConfigDialog dialog(this);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
}

void MainWindow::secureSocket(bool secureSocket)
{
  m_secureSocket = secureSocket;
  updateSecurityIcon(m_statusBar->securityIconVisible());
}

void MainWindow::updateScreenName()
{
  const auto screenName = Settings::value(Settings::Core::ComputerName).toString();
  ui->lblComputerName->setText(screenName);
  ui->lineEditName->setText(screenName);
  m_serverConfig.updateServerName();
}

void MainWindow::showAndActivate()
{
#ifdef Q_OS_MACOS
  forceAppActive();
#endif
  if (isMinimized())
    setWindowState(windowState() & ~Qt::WindowMinimized);
  show();
  raise();
  activateWindow();
  m_actionRestore->setVisible(false);
  m_actionMinimize->setVisible(true);
  refreshHostnameForCurrentWifi();
}

void MainWindow::showHostNameEditor()
{
  ui->lineEditName->show();
  ui->lblComputerName->hide();
  ui->btnEditName->hide();
  toggleCanRunCore(false);
  ui->lineEditName->setFocus();
}

void MainWindow::setHostName()
{
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  toggleCanRunCore(canRunCore());

  QString text = ui->lineEditName->text();
  const auto screenName = Settings::value(Settings::Core::ComputerName).toString();

  if (text == screenName)
    return;

  const bool isServer = ui->rbModeServer->isChecked();
  bool existingScreen = false;
  if (isServer)
    existingScreen = serverConfig().screenExists(text);

  if (!ui->lineEditName->hasAcceptableInput() || text.isEmpty() || existingScreen) {
    blockSignals(true);
    ui->lineEditName->setText(screenName);
    blockSignals(false);

    const auto title = tr("Invalid Screen Name");
    QString body;
    if (existingScreen) {
      body = tr("Screen name already exists");
    } else {
      body =
          tr("The name you have chosen is invalid.\n\n"
             "Valid names:\n"
             "• Use letters and numbers\n"
             "• May also use _ or -\n"
             "• Are between 1 and 255 characters");
    }
    QMessageBox::information(this, title, body);
    return;
  }

  ui->lblComputerName->setText(ui->lineEditName->text());
  Settings::setValue(Settings::Core::ComputerName, ui->lineEditName->text());
  if (isServer)
    serverConfig().updateServerName();
  applyConfig();
}

QString MainWindow::trustedFingerprintDatabase() const
{
  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  return isClient ? Settings::tlsTrustedServersDb() : Settings::tlsTrustedClientsDb();
}

bool MainWindow::generateCertificate()
{
  const auto certificate = Settings::value(Settings::Security::Certificate).toString();
  if (!QFile::exists(certificate) && !TlsUtility::generateCertificate()) {
    return false;
  }

  m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
  updateFingerprintButton();
  return true;
}

void MainWindow::serverClientsChanged(const QStringList &clients)
{
  m_connectedClients = clients;
  if (m_coreProcess.mode() == CoreMode::Server && m_coreProcess.isStarted()) {
    m_statusBar->setServerClients(clients);
  }
  updateSendFilesAction();
}

void MainWindow::daemonIpcClientConnectionFailed()
{
  if (deskflow::gui::messages::showDaemonOffline(this)) {
    m_coreProcess.retryDaemon();
  }
}

void MainWindow::toggleCanRunCore(bool enableButtons)
{
  const bool isStarted = m_coreProcess.isStarted();
  ui->btnToggleCore->setEnabled(enableButtons);
  ui->btnRestartCore->setEnabled(enableButtons && isStarted);
  m_actionStartCore->setEnabled(enableButtons);
  m_actionStopCore->setEnabled(enableButtons && isStarted);
  updateSendFilesAction();
}

void MainWindow::onDuplicateInstanceConnected()
{
  auto *socket = m_guiDupeChecker->nextPendingConnection();
  if (!socket) {
    showAndActivate();
    return;
  }

  // A file picker or message box may run a nested event loop after the sender exits.
  connect(socket, &QLocalSocket::readyRead, this, [this, socket = QPointer<QLocalSocket>(socket)]() {
    while (socket && socket->canReadLine()) {
      const QString line = QString::fromUtf8(socket->readLine()).trimmed();
#ifdef Q_OS_LINUX
      if (line == "SNIP" || line == "PIN_IMAGE") {
        Q_EMIT captureRequested(line == "PIN_IMAGE");
        continue;
      }
#endif
      if (line.startsWith(QLatin1String("SENDFILE|"))) {
        const QString path = line.mid(9);
        if (!path.isEmpty()) {
          sendFilesFromPaths({path});
        }
      } else {
        showAndActivate();
      }
    }
  });
  connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);

  // Legacy clients only connect without writing - still raise the window.
  QTimer::singleShot(200, this, [this, socket = QPointer<QLocalSocket>(socket)]() {
    if (socket && socket->state() == QLocalSocket::ConnectedState && !socket->bytesAvailable()) {
      showAndActivate();
    }
  });
}

void MainWindow::updateSendFilesAction()
{
  const bool enabledSetting = Settings::value(Settings::FileTransfer::Enabled).toBool() &&
                              !Settings::value(Settings::Bluetooth::Enabled).toBool();
  const bool started = m_coreProcess.isStarted();
  const auto connection = m_coreProcess.connectionState();
  bool canSend = false;
  if (enabledSetting && started) {
    if (m_coreProcess.mode() == CoreMode::Client) {
      canSend = connection == ConnectionState::Connected;
    } else if (m_coreProcess.mode() == CoreMode::Server) {
      canSend = !m_connectedClients.isEmpty();
    }
  }
  refreshConsole();
  m_actionSendFiles->setEnabled(canSend);
}

void MainWindow::sendFiles()
{
  if (!m_actionSendFiles->isEnabled()) {
    return;
  }

  const auto mode = m_coreProcess.mode();
  if (sender() == m_actionSendFiles && m_recipient->count() > 0) {
    QStringList labels;
    QMap<QString, QPair<QString, QString>> choices;
    for (int i = 0; i < m_recipient->count(); ++i) {
      const auto label = m_recipient->itemText(i);
      const auto name = m_recipient->itemData(i).toString();
      labels.append(label);
      choices.insert(label, {name, m_peerFiles->sessionFor(name)});
    }
    bool ok = true;
    const auto label = labels.size() == 1 ? labels.first()
                                          : QInputDialog::getItem(
                                                this, tr("Send files"), tr("Send to:"), labels,
                                                qMax(0, m_recipient->currentIndex()), false, &ok
                                            );
    if (!ok)
      return;
    const auto choice = choices.value(label);
    const auto index = m_recipient->findData(choice.first);
    if (mode != m_coreProcess.mode() || index < 0 || m_peerFiles->sessionFor(choice.first) != choice.second) {
      QMessageBox::warning(this, kAppName, tr("目标已断开或重新连接，请重新选择。"));
      return;
    }
    m_recipient->setCurrentIndex(index);
  }
  const auto target = m_recipient->currentData().toString();
  const auto session = m_peerFiles->sessionFor(target);
  if (m_recipient->currentIndex() < 0)
    return;
  const auto paths = QFileDialog::getOpenFileNames(this, tr("Select files to send"));
  if (paths.isEmpty()) {
    return;
  }
  if (mode != m_coreProcess.mode() || !m_actionSendFiles->isEnabled() || m_recipient->findData(target) < 0) {
    QMessageBox::warning(this, kAppName, tr("收件设备已离线，请重新选择。"));
    return;
  }
  if (mode == CoreMode::Client && !target.isEmpty()) {
    m_peerFiles->send(target, session, paths);
  } else if (!m_coreProcess.sendFiles(target, paths)) {
    QMessageBox::warning(this, kAppName, tr("Could not send files. Is DeskConnect running?"));
  }
}

void MainWindow::sendFilesFromPaths(const QStringList &paths)
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    QMessageBox::information(this, kAppName, tr("蓝牙直连目前仅支持键鼠，请关闭蓝牙直连后使用网络传输文件。"));
    return;
  }
  QStringList files;
  for (const auto &path : paths) {
    QFileInfo info(path);
    if (info.isFile()) {
      files.append(info.absoluteFilePath());
    }
  }
  if (files.isEmpty()) {
    QMessageBox::information(this, kAppName, tr("Please choose a file (folders are not supported)."));
    return;
  }

  showAndActivate();

  if (!Settings::value(Settings::FileTransfer::Enabled).toBool()) {
    QMessageBox::information(this, kAppName, tr("File transfer is disabled in settings."));
    return;
  }
  if (!m_coreProcess.isStarted()) {
    QMessageBox::information(this, kAppName, tr("Start DeskConnect before sending files."));
    return;
  }

  QString peer;
  if (m_coreProcess.mode() == CoreMode::Server) {
    if (m_connectedClients.isEmpty()) {
      QMessageBox::information(this, kAppName, tr("No client is connected."));
      return;
    }
    if (m_connectedClients.size() == 1) {
      peer = m_connectedClients.constFirst();
    } else {
      bool ok = false;
      peer = QInputDialog::getItem(this, tr("Send files"), tr("Send to:"), m_connectedClients, 0, false, &ok);
      if (!ok || peer.isEmpty()) {
        return;
      }
    }
  } else if (m_coreProcess.mode() == CoreMode::Client) {
    if (m_coreProcess.connectionState() != ConnectionState::Connected) {
      QMessageBox::information(this, kAppName, tr("Not connected to the server."));
      return;
    }
  } else {
    QMessageBox::information(this, kAppName, tr("Choose server or client mode and start before sending files."));
    return;
  }

  if (!m_coreProcess.sendFiles(peer, files)) {
    QMessageBox::warning(this, kAppName, tr("Could not send files. Is DeskConnect running?"));
  }
}

void MainWindow::remoteHostChanged(const QString &newRemoteHost)
{
  const auto host = newRemoteHost.trimmed();
  m_coreProcess.setAddress(host);
  // Address history also refreshes in server mode when direct Ethernet is
  // disabled. A server does not need a remote hostname to run.
  toggleCanRunCore(canRunCore());
  ui->btnRemoveHostname->setEnabled(!host.isEmpty() || ui->comboHostname->count() > 0);
  if (host.isEmpty()) {
    Settings::setValue(Settings::Client::RemoteHost);
  } else {
    Settings::setValue(Settings::Client::RemoteHost, host);
  }
}

void MainWindow::updateIpLabel(const QStringList &addresses)
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    ui->lblIpAddresses->setText(tr("蓝牙直连：%1").arg(Settings::value(Settings::Bluetooth::Peer).toString()));
    ui->lblIpAddresses->setToolTip(tr("通过蓝牙传输键鼠，无需 IP 地址。配置入口：编辑 → 蓝牙直连。"));
    return;
  }
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  if (directEthernetEnabled() && mode == CoreMode::Server) {
    const bool ready = m_ethernetBeacon->serverAddressReady();
    ui->lblIpAddresses->setText(
        ready ? tr("Using IP: %1").arg(EthernetBeacon::serverIp()) : tr("Preparing direct Ethernet address...")
    );
    ui->lblIpAddresses->setToolTip(
        ready ? tr("Connect the client to %1 over the Ethernet cable.").arg(EthernetBeacon::serverIp())
              : tr("Connect the cable and authorize the network address change if prompted.")
    );
    return;
  }

  static const auto colorText = QStringLiteral(R"(<span style="color:%1;">%2</span>)");
  const bool serverStarted = m_coreProcess.isStarted();
  const bool fixedIP = !Settings::value(Settings::Core::Interface).toString().isEmpty();

  if (!fixedIP && addresses.isEmpty() && !serverStarted || (serverStarted && m_serverStartSuggestedIP.isEmpty())) {
    ui->lblIpAddresses->setText(colorText.arg(palette().linkVisited().color().name(), tr("No IP Detected")));
    ui->lblIpAddresses->setToolTip(tr("Unable to detect an IP address. Check your network connection is active."));
    return;
  }

  QString labelText = fixedIP ? tr("Using IP: ") : tr("Suggested IP: ");
  QString toolTipText = tr("<p>If connecting via the hostname fails, try %1</p>");

  const bool filterIpList = (serverStarted || fixedIP);
  const QRegularExpression ipListFilter(filterIpList ? QStringLiteral("(%1)").arg(m_serverStartIPs.join("|")) : "");
  const QStringList ipList = addresses.filter(ipListFilter);

  bool IPValid = true;
  if (filterIpList && (m_serverStartSuggestedIP != m_currentIpAddress) || !ipList.contains(m_serverStartSuggestedIP)) {
    IPValid = !ipList.isEmpty();
  }

  if (IPValid) {
    m_currentIpAddress = ipList.first();
    labelText.append(m_currentIpAddress);
  } else {
    labelText.append(colorText.arg(palette().linkVisited().color().name(), m_serverStartSuggestedIP));
    toolTipText.append(tr("\nA bound IP is now invalid, you may need to restart the server."));
  }

  if (ipList.count() < 2 || fixedIP) {
    toolTipText = toolTipText.arg(tr("the suggested IP."));
  } else {
    toolTipText = toolTipText.arg(tr("one of the following IPs:<br/>%1").arg(ipList.join("<br/>")));
  }

  ui->lblIpAddresses->setText(labelText);
  ui->lblIpAddresses->setToolTip(mode == CoreMode::Server ? toolTipText : QString());
}

void MainWindow::updateTimeoutDelay(int newDelay)
{
  m_statusBar->setConnectionInterval(newDelay);
}

void MainWindow::setHelpFilePath()
{
  const QString appPath = QCoreApplication::applicationDirPath();
  QStringList candidates;

  if (deskflow::platform::isMac()) {
    candidates << QStringLiteral("%1/../Resources/docs/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/../../../../docs/HelpMain.md").arg(appPath);
  } else if (deskflow::platform::isWindows()) {
    // Portable / beside exe, then MSVC multi-config build tree, then install layout.
    candidates << QStringLiteral("%1/docs/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/share/doc/deskflow/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/share/doc/deskconnect/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/../docs/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/../../docs/HelpMain.md").arg(appPath);
  } else {
    candidates << QStringLiteral("%1/../share/doc/%2/HelpMain.md").arg(appPath, kAppId)
               << QStringLiteral("%1/../share/doc/deskconnect/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/../docs/HelpMain.md").arg(appPath)
               << QStringLiteral("%1/../../docs/HelpMain.md").arg(appPath);
  }

  for (const auto &raw : candidates) {
    const QString path = QDir::cleanPath(raw);
    if (QFile::exists(path)) {
      m_helpPath = QUrl::fromLocalFile(path);
      return;
    }
  }

  // Keep an empty URL; showHelpViewer falls back to built-in text (no browser).
  m_helpPath = QUrl();
}

void MainWindow::showHelpViewer() const
{
  HelpDialog dialogHelp(this->centralWidget(), m_helpPath);
  dialogHelp.exec();
}

bool MainWindow::canRunCore() const
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool())
    return m_coreProcess.mode() != Settings::CoreMode::None &&
           !Settings::value(Settings::Bluetooth::Peer).toString().isEmpty();
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;
  return ((isServer || isClient) && (isClient && !currentHostname().isEmpty()) || isServer);
}

QString MainWindow::currentHostname() const
{
  return ui->comboHostname->currentText().trimmed();
}

QMap<QString, QString> MainWindow::wifiHostMap()
{
  QMap<QString, QString> map;
  const auto entries = Settings::value(Settings::Client::RemoteHostByWifi).toStringList();
  for (const auto &entry : entries) {
    const auto sep = entry.indexOf(QLatin1Char('\x1f'));
    if (sep <= 0 || sep >= entry.size() - 1) {
      continue;
    }
    const auto ssid = entry.left(sep).trimmed();
    const auto host = entry.mid(sep + 1).trimmed();
    if (!ssid.isEmpty() && !host.isEmpty()) {
      map.insert(ssid, host);
    }
  }
  return map;
}

void MainWindow::saveWifiHostMap(const QMap<QString, QString> &map)
{
  QStringList entries;
  for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
    entries.append(QStringLiteral("%1\x1f%2").arg(it.key(), it.value()));
  }
  Settings::setValue(Settings::Client::RemoteHostByWifi, entries);
}

void MainWindow::bindHostToWifi(const QString &ssid, const QString &host)
{
  if (ssid.isEmpty() || host.isEmpty()) {
    return;
  }

  auto map = wifiHostMap();
  map.insert(ssid, host);
  saveWifiHostMap(map);
  qInfo() << "bound host" << host << "to wifi" << ssid;
}

void MainWindow::bindHostToCurrentWifi(const QString &host)
{
  bindHostToWifi(WifiInfo::currentSsid(), host);
}

void MainWindow::unbindHostFromWifiMap(const QString &host)
{
  if (host.isEmpty()) {
    return;
  }

  auto map = wifiHostMap();
  QStringList keysToRemove;
  for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
    if (it.value() == host) {
      keysToRemove.append(it.key());
    }
  }
  for (const auto &key : keysToRemove) {
    map.remove(key);
  }
  saveWifiHostMap(map);
}

QString MainWindow::hostForWifi(const QString &ssid)
{
  if (ssid.isEmpty()) {
    return {};
  }
  return wifiHostMap().value(ssid);
}

QString MainWindow::hostForCurrentWifi()
{
  return hostForWifi(WifiInfo::currentSsid());
}

void MainWindow::refreshHostnameForCurrentWifi()
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool())
    return;
  if (directEthernetEnabled()) {
    return;
  }
  if (m_coreProcess.mode() != CoreMode::Client) {
    return;
  }
  using enum ProcessState;
  if (m_coreProcess.processState() != Stopped) {
    return;
  }
  loadHostnameHistory();
}

void MainWindow::scheduleHostnameWifiRefresh()
{
  if (m_coreProcess.mode() != CoreMode::Client) {
    return;
  }
  // Immediate + delayed retries: after a Wi-Fi switch Windows may briefly report
  // the old SSID / no SSID, and the remembered host map needs the new one.
  refreshHostnameForCurrentWifi();
  QTimer::singleShot(400, this, [this] { refreshHostnameForCurrentWifi(); });
  QTimer::singleShot(1200, this, [this] { refreshHostnameForCurrentWifi(); });
}

void MainWindow::maybeAutoStartCore()
{
  using enum ProcessState;
  if (m_coreProcess.processState() != Stopped) {
    return;
  }
  if (directEthernetEnabled()) {
    return;
  }
  if (!Settings::value(Settings::Gui::AutoStartCore).toBool()) {
    return;
  }

  if (Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    if (canRunCore())
      startCore();
    return;
  }

  refreshHostnameForCurrentWifi();

  if (ui->rbModeClient->isChecked()) {
    const auto ssid = WifiInfo::currentSsid();
    if (!ssid.isEmpty() && hostForWifi(ssid).isEmpty()) {
      // Different Wi-Fi with no remembered IP — do not connect to another network's host.
      qInfo() << "skip auto-start; no remembered host for wifi" << ssid;
      return;
    }
    if (currentHostname().isEmpty()) {
      return;
    }
  }

  startCore();
}

void MainWindow::loadHostnameHistory()
{
  const QSignalBlocker blocker(ui->comboHostname);
  const auto typedHost = ui->comboHostname->currentText().trimmed();

  ui->comboHostname->clear();

  auto history = Settings::value(Settings::Client::RemoteHostHistory).toStringList();
  history.removeAll(QString());
  history.removeDuplicates();

  if (directEthernetEnabled()) {
    ui->comboHostname->setEditText(EthernetBeacon::serverIp());
    remoteHostChanged(EthernetBeacon::serverIp());
    const auto nic = NetworkMonitor::ethernetNic(NetworkMonitor::directClientIp());
    ui->comboHostname->setToolTip(
        nic ? tr("Waiting for the other computer on the Ethernet cable.\nThis computer: %1").arg(nic->ip)
            : tr("Ethernet cable is not ready. The wired adapter needs an IPv4 address.")
    );
    ui->btnRemoveHostname->setEnabled(ui->comboHostname->count() > 0 || !currentHostname().isEmpty());
    remoteHostChanged(currentHostname());
    return;
  }

  const auto currentSsid = WifiInfo::currentSsid();
  const auto wifiHost = hostForWifi(currentSsid);
  const bool wifiChanged = currentSsid != m_lastHostnameWifiSsid;
  m_lastHostnameWifiSsid = currentSsid;

  QString currentHost;

  if (!wifiHost.isEmpty()) {
    currentHost = wifiHost;
    history.removeAll(wifiHost);
    history.prepend(wifiHost);
    Settings::setValue(Settings::Client::RemoteHost, wifiHost);
    qInfo() << "auto-selected host" << currentHost << "for wifi" << currentSsid;
  } else if (!currentSsid.isEmpty()) {
    if (wifiChanged) {
      // Switched to a Wi-Fi with no remembered IP: leave empty.
      qInfo() << "no remembered host for wifi" << currentSsid << "; leaving host empty";
      currentHost.clear();
      Settings::setValue(Settings::Client::RemoteHost);
    } else {
      // Same Wi-Fi — keep what the user already typed (do not wipe on refresh).
      currentHost = typedHost;
    }
  } else {
    currentHost = typedHost.isEmpty() ? Settings::value(Settings::Client::RemoteHost).toString().trimmed()
                                      : typedHost;
    qDebug() << "current wifi ssid unavailable; keeping host" << currentHost;
  }

  if (!currentHost.isEmpty() && !history.contains(currentHost)) {
    history.prepend(currentHost);
  }

  ui->comboHostname->addItems(history);

  if (!currentHost.isEmpty()) {
    const auto index = ui->comboHostname->findText(currentHost);
    if (index >= 0) {
      ui->comboHostname->setCurrentIndex(index);
    } else {
      ui->comboHostname->setEditText(currentHost);
    }
  } else {
    ui->comboHostname->setCurrentIndex(-1);
    ui->comboHostname->setEditText(QString());
    if (auto *edit = ui->comboHostname->lineEdit()) {
      edit->clear();
    }
  }

  if (!currentSsid.isEmpty()) {
    ui->comboHostname->setToolTip(
        tr("Hostname or IP address of the server computer.\n"
           "Successfully connected addresses are remembered.\n"
           "Current Wi-Fi: %1")
            .arg(currentSsid)
    );
  } else {
    ui->comboHostname->setToolTip(
        tr("Hostname or IP address of the server computer.\n"
           "Successfully connected addresses are remembered.")
    );
  }

  ui->btnRemoveHostname->setEnabled(ui->comboHostname->count() > 0 || !currentHostname().isEmpty());
  remoteHostChanged(currentHostname());
}

void MainWindow::rememberSuccessfulHost()
{
  if (Settings::value(Settings::Bluetooth::Enabled).toBool())
    return;
  if (m_coreProcess.mode() != CoreMode::Client) {
    return;
  }

  const auto host = currentHostname();
  if (host.isEmpty()) {
    return;
  }

  auto history = Settings::value(Settings::Client::RemoteHostHistory).toStringList();
  history.removeAll(host);
  history.prepend(host);
  while (history.size() > m_maxHostnameHistory) {
    history.removeLast();
  }

  Settings::setValue(Settings::Client::RemoteHostHistory, history);
  Settings::setValue(Settings::Client::RemoteHost, host);

  if (!directEthernetEnabled()) {
    // Bind only to the Wi-Fi this session started on. If the user switched networks
    // while connected/reconnecting, do not overwrite the new Wi-Fi's remembered IP.
    const auto ssidNow = WifiInfo::currentSsid();
    const auto ssidToBind = !m_ssidWhenStarted.isEmpty() ? m_ssidWhenStarted : ssidNow;
    if (!ssidToBind.isEmpty() && (m_ssidWhenStarted.isEmpty() || ssidNow.isEmpty() || ssidNow == m_ssidWhenStarted)) {
      bindHostToWifi(ssidToBind, host);
    } else {
      qInfo() << "skip wifi host bind; session wifi" << m_ssidWhenStarted << "current" << ssidNow << "host" << host;
    }
  }

  const QSignalBlocker blocker(ui->comboHostname);
  const auto existing = ui->comboHostname->findText(host);
  if (existing >= 0) {
    ui->comboHostname->removeItem(existing);
  }
  ui->comboHostname->insertItem(0, host);
  ui->comboHostname->setCurrentIndex(0);
  ui->btnRemoveHostname->setEnabled(true);
}

void MainWindow::removeSelectedHostnameFromHistory()
{
  const auto host = currentHostname();
  if (host.isEmpty() && ui->comboHostname->count() == 0) {
    return;
  }

  auto history = Settings::value(Settings::Client::RemoteHostHistory).toStringList();
  history.removeAll(host);
  unbindHostFromWifiMap(host);

  const QSignalBlocker blocker(ui->comboHostname);
  const auto index = ui->comboHostname->findText(host);
  if (index >= 0) {
    ui->comboHostname->removeItem(index);
  }

  if (ui->comboHostname->count() > 0) {
    ui->comboHostname->setCurrentIndex(0);
  } else {
    ui->comboHostname->setCurrentIndex(-1);
    ui->comboHostname->clearEditText();
  }

  Settings::setValue(Settings::Client::RemoteHostHistory, history);
  const auto nextHost = currentHostname();
  if (nextHost.isEmpty()) {
    Settings::setValue(Settings::Client::RemoteHost);
  } else {
    Settings::setValue(Settings::Client::RemoteHost, nextHost);
  }

  ui->btnRemoveHostname->setEnabled(ui->comboHostname->count() > 0 || !nextHost.isEmpty());
  remoteHostChanged(nextHost);
}

bool MainWindow::directEthernetEnabled() const
{
  return Settings::value(Settings::Core::DirectEthernet).toBool();
}

void MainWindow::captureInterfaceForDirectEthernet()
{
  if (Settings::value(Settings::Core::DirectEthernetSaved).toBool()) {
    return;
  }
  Settings::setValue(
      Settings::Core::DirectEthernetSavedInterface, Settings::value(Settings::Core::Interface).toString()
  );
  Settings::setValue(Settings::Core::DirectEthernetSaved, true);
}

void MainWindow::restoreInterfaceAfterDirectEthernet()
{
  if (!Settings::value(Settings::Core::DirectEthernetSaved).toBool()) {
    return;
  }
  const auto saved = Settings::value(Settings::Core::DirectEthernetSavedInterface).toString();
  if (saved.isEmpty()) {
    Settings::setValue(Settings::Core::Interface, QVariant());
  } else {
    Settings::setValue(Settings::Core::Interface, saved);
  }
  Settings::setValue(Settings::Core::DirectEthernetSaved, QVariant());
  Settings::setValue(Settings::Core::DirectEthernetSavedInterface, QVariant());
}

void MainWindow::directEthernetToggled(bool checked)
{
  if (checked && Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    const QSignalBlocker blocker(ui->cbDirectEthernet);
    ui->cbDirectEthernet->setChecked(false);
    QMessageBox::information(this, kAppName, tr("请先在“编辑 → 蓝牙直连”中关闭蓝牙直连。"));
    return;
  }
  if (checked && NetworkMonitor::ethernetInterfaceName().isEmpty()) {
    const QSignalBlocker blocker(ui->cbDirectEthernet);
    ui->cbDirectEthernet->setChecked(false);
    QMessageBox::information(
        this, kAppName,
        tr("Direct Ethernet needs a connected wired adapter without an Internet or LAN connection. "
           "The available wired adapter is already connected to a network, or no cable is connected.")
    );
    return;
  }
  if (!checked)
    m_directPendingStart = false;
  Settings::setValue(Settings::Core::DirectEthernet, checked);
  Settings::save();
  if (checked) {
    m_directUserHold = false;
    captureInterfaceForDirectEthernet();
  }
  syncDirectEthernet();
  if (!checked && m_coreProcess.processState() != ProcessState::Stopped)
    m_coreProcess.restart();
}

void MainWindow::syncDirectEthernet()
{
  if (!directEthernetEnabled()) {
    m_directPendingStart = false;
    m_ethernetBeacon->stop();
    restoreInterfaceAfterDirectEthernet();
    loadHostnameHistory();
    updateNetworkInfo();
    return;
  }

  captureInterfaceForDirectEthernet();
  m_ethernetBeacon->start(m_coreProcess.mode() == CoreMode::Server);
  const auto nic = NetworkMonitor::ethernetNic(
      m_coreProcess.mode() == CoreMode::Server ? EthernetBeacon::serverIp() : NetworkMonitor::directClientIp()
  );
  if (!m_ethernetBeacon->addressReady() &&
      m_coreProcess.processState() != ProcessState::Stopped &&
      m_coreProcess.processState() != ProcessState::Stopping) {
    m_directPendingStart = true;
    m_coreProcess.stop();
  }
  if (m_coreProcess.mode() == CoreMode::Client) {
    {
      const QSignalBlocker blocker(ui->comboHostname);
      ui->comboHostname->setEditText(EthernetBeacon::serverIp());
    }
    remoteHostChanged(EthernetBeacon::serverIp());
    ui->comboHostname->setToolTip(
        nic ? tr("Waiting for the other computer on the Ethernet cable.\nThis computer: %1").arg(nic->ip)
            : tr("Ethernet cable is not ready. The wired adapter needs an IPv4 address.")
    );
  }
}

void MainWindow::onDirectNicChanged(const QString &ip)
{
  if (!directEthernetEnabled()) {
    return;
  }

  if (m_coreProcess.mode() == CoreMode::Server)
    updateNetworkInfo();

  if (ip.isEmpty()) {
    if (m_coreProcess.processState() != ProcessState::Stopped &&
        m_coreProcess.processState() != ProcessState::Stopping) {
      m_directPendingStart = true;
      m_coreProcess.stop();
    }
    if (m_coreProcess.mode() == CoreMode::Client) {
      ui->comboHostname->setToolTip(tr("Ethernet cable is not ready. The wired adapter needs an IPv4 address."));
    }
    return;
  }

  const auto previous = Settings::value(Settings::Core::Interface).toString();
  Settings::setValue(Settings::Core::Interface, ip);
  if (m_coreProcess.mode() == CoreMode::Client) {
    ui->comboHostname->setToolTip(tr("Waiting for the other computer on the Ethernet cable.\nThis computer: %1").arg(ip));
  }

  using enum ProcessState;
  if (m_coreProcess.processState() == Stopping) {
    m_directPendingStart = !m_directUserHold;
    return;
  }
  if (m_coreProcess.processState() != Stopped && previous != ip) {
    m_coreProcess.restart();
    return;
  }

  if (m_directUserHold || m_coreProcess.processState() != Stopped) {
    return;
  }
  if (m_coreProcess.mode() == CoreMode::Server || m_directPendingStart)
    startCore();
}

void MainWindow::onDirectPeerFound(const QString &ip)
{
  if (!directEthernetEnabled() || m_coreProcess.mode() != CoreMode::Client || ip != EthernetBeacon::serverIp()) {
    return;
  }

  const bool sameHost = currentHostname() == ip;
  if (!sameHost) {
    const QSignalBlocker blocker(ui->comboHostname);
    const auto existing = ui->comboHostname->findText(ip);
    if (existing >= 0) {
      ui->comboHostname->setCurrentIndex(existing);
    } else {
      ui->comboHostname->insertItem(0, ip);
      ui->comboHostname->setCurrentIndex(0);
    }
    remoteHostChanged(ip);
  }

  using enum ProcessState;
  if (m_directUserHold || m_coreProcess.processState() != Stopped) {
    return;
  }
  startCore();
}
