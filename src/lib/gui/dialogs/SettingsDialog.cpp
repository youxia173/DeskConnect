/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SettingsDialog.h"
#include "common/LogLevel.h"
#include "common/PlatformInfo.h"
#include "gui/StyleUtils.h"
#include "ui_SettingsDialog.h"

#include "common/I18N.h"
#include "common/MouseLocatorBinding.h"
#include "common/Settings.h"
#include "gui/Autostart.h"
#include "gui/TlsUtility.h"
#include "gui/WindowsFirewall.h"
#include "gui/WindowsShellContextMenu.h"
#include "gui/core/NetworkMonitor.h"
#include "gui/core/LinuxLoginSession.h"
#include "gui/widgets/KeySequenceWidget.h"
#include "gui/widgets/LogDock.h"
#include "gui/widgets/SettingsDialogButtonBox.h"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>

using namespace deskflow::gui;

SettingsDialog::SettingsDialog(QWidget *parent, const ServerConfig &serverConfig)
    : QDialog(parent),
      ui{std::make_unique<Ui::SettingsDialog>()},
      m_serverConfig(serverConfig),
      m_buttonBox{new SettingsDialogButtonBox(this)}
{

  ui->setupUi(this);
#ifdef Q_OS_LINUX
  ui->groupLinuxLogin->show();
#else
  ui->groupLinuxLogin->hide();
#endif
  layout()->addWidget(m_buttonBox);
  ui->tabWidget->setCurrentIndex(0);

  // these are enabled by the control next to them
  ui->lineCommandEnter->setEnabled(false);
  ui->lineCommandExit->setEnabled(false);

  // set up the language combo
  I18N::reDetectLanguages();
  ui->comboLanguage->addItems(I18N::detectedLanguages());
  ui->comboLanguage->setCurrentText(I18N::toNativeName(I18N::currentLanguage()));

  updateText();

  ui->btnClearAllSettings->setIcon(QIcon::fromTheme(QStringLiteral("edit-clear-all")));

  ui->comboTlsKeyLength->setItemIcon(0, QIcon::fromTheme(QStringLiteral("security-medium")));
  ui->comboTlsKeyLength->setItemIcon(1, QIcon::fromTheme(QIcon::ThemeIcon::SecurityHigh));
  ui->lblTlsCertInfo->setFixedSize(28, 28);

  ui->rbIconMono->setIcon(QIcon::fromTheme(QStringLiteral("%1-symbolic").arg(kRevFqdnName)));
  ui->rbIconColorful->setIcon(QIcon::fromTheme(kRevFqdnName));

  ui->btnAddFirewallRule->setVisible(WindowsFirewall::isSupported());
  if (WindowsFirewall::isSupported()) {
    ui->btnAddFirewallRule->setIcon(QIcon::fromTheme(QStringLiteral("security-high")));
  }
  ui->cbShellSendMenu->setVisible(WindowsShellContextMenu::isSupported());

  ui->keyMouseLocator->setEscapeCancels(true);
  ui->keyMouseLocator->setRejectLeftButton(true);
  ui->keyMouseLocator->setDeskflowMouseIds(true);
  ui->keyMouseLocator->setLocalizedDisplay(true);
  ui->keyMouseLocator->setRecordingText(tr("Press key or mouse button..."));
  // Keep out of dialog tab order so Tab / typing never lands in neighboring fields.
  ui->keyMouseLocator->setFocusPolicy(Qt::ClickFocus);

  ui->comboMouseLocatorStyle->clear();
  ui->comboMouseLocatorStyle->addItem(tr("Shrinking circle"), QStringLiteral("shrink"));
  ui->comboMouseLocatorStyle->addItem(tr("Ripple"), QStringLiteral("ripple"));
  ui->comboMouseLocatorStyle->addItem(tr("Crosshair"), QStringLiteral("crosshair"));
  ui->comboMouseLocatorStyle->addItem(tr("Spotlight"), QStringLiteral("spotlight"));
  ui->comboMouseLocatorStyle->addItem(tr("Pulse"), QStringLiteral("pulse"));
  ui->comboMouseLocatorStyle->addItem(tr("Blinking dot"), QStringLiteral("dot"));

  // force the first tab, since qt creator sets the active tab as the last one
  // the developer was looking at, and it's easy to accidentally save that.
  ui->tabWidget->setCurrentIndex(0);

  // Populate the list of IP addresses
  const auto validAddresses = NetworkMonitor::validAddresses();
  for (const auto &address : validAddresses) {
    QString ipString = address;
    if (ui->comboInterface->findText(ipString) == -1) {
      ui->comboInterface->addItem(ipString, ipString);
    }
  }

  if (const auto savedInterface = Settings::value(Settings::Core::Interface).toString();
      !savedInterface.isEmpty() && (ui->comboInterface->findData(savedInterface) == -1)) {
    ui->comboInterface->addItem(savedInterface, savedInterface);
  }

  loadFromConfig();
  logLevelChanged();

  adjustSize();
  QApplication::processEvents();
  setFixedHeight(height());
  setWindowFlags((windowFlags() | Qt::CustomizeWindowHint) & ~Qt::WindowMinMaxButtonsHint);

  setButtonBoxEnabledButtons();
  m_initialOtherControls = otherControlValues();
  initConnections();
}

void SettingsDialog::changeEvent(QEvent *e)
{
  QDialog::changeEvent(e);
  if (e->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    updateText();
  }
}

void SettingsDialog::initConnections() const
{
  connect(m_buttonBox, &SettingsDialogButtonBox::accepted, this, &SettingsDialog::accept);
  connect(m_buttonBox, &SettingsDialogButtonBox::rejected, this, &QDialog::reject);
  connect(m_buttonBox, &SettingsDialogButtonBox::reset, this, &SettingsDialog::loadFromConfig);
  connect(m_buttonBox, &SettingsDialogButtonBox::restoreDefault, this, &SettingsDialog::resetToDefault);

  connect(ui->cbRunEnterCommand, &QCheckBox::toggled, ui->lineCommandEnter, &QLineEdit::setEnabled);
  connect(ui->cbRunExitCommand, &QCheckBox::toggled, ui->lineCommandExit, &QLineEdit::setEnabled);
  connect(ui->cbFileTransferLimitSpeed, &QCheckBox::toggled, ui->sbFileTransferMaxSpeedMibs, &QSpinBox::setEnabled);
  connect(ui->cbFileTransferLimitSpeed, &QCheckBox::toggled, ui->lblFileTransferMaxSpeed, &QLabel::setEnabled);

  connect(ui->groupSecurity, &QGroupBox::toggled, this, &SettingsDialog::updateTlsControlsEnabled);
  connect(ui->groupService, &QGroupBox::toggled, this, &SettingsDialog::updateControls);
  connect(ui->btnClearAllSettings, &QPushButton::clicked, this, &SettingsDialog::resetAllSettings);
  connect(ui->btnTlsRegenCert, &QPushButton::clicked, this, &SettingsDialog::regenCertificates);
  connect(ui->comboTlsKeyLength, &QComboBox::currentIndexChanged, this, &SettingsDialog::updateRequestedKeySize);
  connect(ui->btnTlsCertPath, &QPushButton::clicked, this, &SettingsDialog::browseCertificatePath);
  connect(ui->btnBrowseLog, &QPushButton::clicked, this, &SettingsDialog::browseLogPath);
  connect(ui->btnSaveLogAs, &QPushButton::clicked, this, &SettingsDialog::requestSaveLog);
  connect(ui->btnOpenLogFolder, &QPushButton::clicked, this, [this] {
    LogDock::openLogFolder(ui->btnOpenLogFolder, ui->lineLogFilename->text());
  });
  connect(ui->btnBrowseFileTransferDir, &QPushButton::clicked, this, &SettingsDialog::browseFileTransferDir);
  connect(ui->btnAddFirewallRule, &QPushButton::clicked, this, &SettingsDialog::addFirewallRules);
  connect(ui->btnDefaultXorg, &QPushButton::clicked, this, &SettingsDialog::configureXorgLogin);
  connect(ui->groupLogToFile, &QGroupBox::toggled, this, &SettingsDialog::setLogToFile);
  connect(ui->comboLogLevel, &QComboBox::currentIndexChanged, this, &SettingsDialog::logLevelChanged);
  connect(ui->comboLanguage, &QComboBox::currentTextChanged, this, [](const QString &lang) {
    const auto shortName = I18N::nativeTo639Name(lang);
    I18N::setLanguage(shortName);
  });

  // Connect modifiable controls
  connect(ui->rbIconMono, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->sbPort, &QSpinBox::valueChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboLogLevel, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboInterface, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboTlsKeyLength, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboLanguage, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboTheme, &QComboBox::currentIndexChanged, this, [this] {
    applyAppTheme(ui->comboTheme->currentData().toString());
    setButtonBoxEnabledButtons();
  });
  connect(this, &QDialog::rejected, this, [] { applyAppTheme(); });
  connect(ui->rbAutoHide, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbPreventSleep, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbMouseLocator, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbMouseLocator, &QCheckBox::toggled, this, [this](bool checked) {
    const bool on = Settings::isWritable() && checked;
    ui->keyMouseLocator->setEnabled(on);
    ui->comboMouseLocatorStyle->setEnabled(on);
  });
  connect(ui->keyMouseLocator, &KeySequenceWidget::keySequenceChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboMouseLocatorStyle, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->rbCloseToTray, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbElevateDaemon, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->btnCheckUpdates, &QPushButton::clicked, this, &SettingsDialog::requestCheckUpdates);
  connect(ui->cbAutoUpdate, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbGuiDebug, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbShowVersion, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbLaunchAtLogin, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRequireClientCert, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupLogToFile, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupService, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupSecurity, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineLogFilename, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineTlsCertPath, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRunEnterCommand, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRunExitCommand, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineCommandEnter, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineCommandExit, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupFileTransfer, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineFileTransferDir, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->sbFileTransferMaxMb, &QSpinBox::valueChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbFileTransferLimitSpeed, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->sbFileTransferMaxSpeedMibs, &QSpinBox::valueChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbShellSendMenu, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(Settings::instance(), &Settings::settingsWritableChanged, this, &SettingsDialog::updateControls);
}

void SettingsDialog::regenCertificates()
{
  if (TlsUtility::generateCertificate()) {
    QMessageBox::information(this, tr("TLS Certificate Regenerated"), tr("TLS certificate regenerated successfully."));
    const auto certificate = Settings::value(Settings::Security::Certificate).toString();
    updateKeyLengthOnFile(certificate);
  }
}

void SettingsDialog::configureXorgLogin()
{
#ifdef Q_OS_LINUX
  const auto unavailable = defaultXorgUnavailableReason();
  if (!unavailable.isEmpty()) {
    QMessageBox::information(this, tr("Linux login session"),
                             tr("Could not set the default Xorg login: %1").arg(unavailable));
    return;
  }
  const QString pkexec = QStringLiteral("/usr/bin/pkexec");
  if (!QFileInfo(pkexec).isExecutable()) {
    QMessageBox::warning(this, tr("Linux login session"),
                         tr("Administrator authorization requires pkexec. Please install polkit and try again."));
    return;
  }
  ui->btnDefaultXorg->setEnabled(false);
  // Authorization may outlive the settings dialog. Keep the helper alive and
  // use a guarded UI pointer so closing the dialog cannot cause a crash.
  auto *process = new QProcess(qApp);
  const QPointer<SettingsDialog> dialog(this);
  connect(process, &QProcess::errorOccurred, qApp, [dialog, process](QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart)
      return;
    if (dialog)
      dialog->ui->btnDefaultXorg->setEnabled(true);
    QMessageBox::warning(dialog.data(), tr("Linux login session"),
                         tr("Could not set the default Xorg login: %1").arg(process->errorString()));
    process->deleteLater();
  });
  connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), qApp,
          [dialog, process](int code, QProcess::ExitStatus status) {
    if (dialog)
      dialog->ui->btnDefaultXorg->setEnabled(true);
    if (status == QProcess::NormalExit && code == 0) {
      QMessageBox::information(dialog.data(), tr("Linux login session"),
          tr("Xorg is now the default login session. Save your work and restart the computer to apply it."));
    } else if (status == QProcess::NormalExit && (code == 126 || code == 127)) {
      QMessageBox::information(dialog.data(), tr("Linux login session"),
                               tr("Administrator authorization was canceled or denied. The login setting was not applied."));
    } else {
      const auto detail = QString::fromUtf8(process->readAllStandardError()).trimmed();
      QMessageBox::warning(dialog.data(), tr("Linux login session"),
          tr("Could not set the default Xorg login: %1").arg(
              detail.isEmpty() ? tr("Helper exited with code %1.").arg(code) : detail));
    }
    process->deleteLater();
  });
  process->start(pkexec, {QCoreApplication::applicationFilePath(), QStringLiteral("--deskconnect-default-xorg")});
#endif
}

void SettingsDialog::browseCertificatePath()
{
  QString fileName = QFileDialog::getSaveFileName(
      this, tr("Select a TLS certificate to use..."), ui->lineTlsCertPath->text(), "Cert (*.pem)", nullptr,
      QFileDialog::DontConfirmOverwrite
  );

  if (!fileName.isEmpty()) {
    ui->lineTlsCertPath->setText(fileName);

    if (QFile(fileName).exists()) {
      updateKeyLengthOnFile(fileName);
    } else {
      qDebug("no tls certificate file at: %s", qUtf8Printable(fileName));
    }
  }
}

void SettingsDialog::browseLogPath()
{
  QString fileName =
      QFileDialog::getSaveFileName(this, tr("Save log file to..."), ui->lineLogFilename->text(), "Logs (*.log *.txt)");

  if (!fileName.isEmpty()) {
    ui->lineLogFilename->setText(fileName);
  }
}

void SettingsDialog::browseFileTransferDir()
{
  QString startDir = ui->lineFileTransferDir->text().trimmed();
  if (startDir.isEmpty()) {
    startDir = Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString();
  }
  const QString dir = QFileDialog::getExistingDirectory(this, tr("Select receive folder"), startDir);
  if (!dir.isEmpty()) {
    ui->lineFileTransferDir->setText(QDir(dir).absolutePath());
  }
}

void SettingsDialog::addFirewallRules()
{
  if (!WindowsFirewall::isSupported()) {
    return;
  }

  QString error;
  const int port = ui->sbPort->value();
  if (!WindowsFirewall::addAllowRules(port, &error)) {
    QMessageBox::warning(
        this, tr("Firewall"),
        error.isEmpty() ? tr("Failed to add firewall rules.") : error
    );
    return;
  }

  QMessageBox::information(
      this, tr("Firewall"),
      tr("Windows Firewall inbound rules were added for %1 (TCP port %2).\n"
         "You may need to restart the connection if it was blocked before.")
          .arg(kAppName)
          .arg(port)
  );
}

void SettingsDialog::setLogToFile(bool logToFile)
{
  ui->widgetLogFilename->setEnabled(logToFile);
}

void SettingsDialog::resetAllSettings()
{
  auto result = QMessageBox::question(
      this, tr("%1 Clear Settings").arg(kAppName),
      tr("<p>Are you sure you want to clear all settings and restart %1?</p> <p>This action cannot be undone.</p>")
          .arg(kAppName)
  );
  if (result == QMessageBox::Yes)
    Q_EMIT requestRemoveAllSettings();
}

void SettingsDialog::updateText()
{
  setThemeChoices(ui->comboTheme);
  const auto logLevels = LogLevel::logLevelNames().count();
  const QStringList toolTips = {tr("Required messages"),        tr("Non-fatal errors"), tr("General warnings"),
                                tr("General events [Default]"), tr("Debug entries"),    tr("Verbose debug output")};
  if (ui->comboLogLevel->count() == 0) {
    const auto logLevelOptions = LogLevel::logLevelOptions();
    for (int i = 0; i < logLevels; i++) {
      ui->comboLogLevel->addItem(LogLevel::toString(i));
      ui->comboLogLevel->setItemData(i, logLevelOptions.at(i), Qt::UserRole);
      ui->comboLogLevel->setItemData(i, toolTips.at(i), Qt::ToolTipRole);
    }
  } else {
    for (int i = 0; i < logLevels; i++) {
      ui->comboLogLevel->setItemData(i, LogLevel::toString(i), Qt::DisplayRole);
      ui->comboLogLevel->setItemData(i, toolTips.at(i), Qt::ToolTipRole);
    }
  }
}

// Compare the displayed controls, since a legacy configuration can contain
// values normalized by the settings form before the user makes any edits.
QVariantList SettingsDialog::otherControlValues() const
{
  QVariantList values;
  for (auto *button : findChildren<QAbstractButton *>())
    if (button->isCheckable())
      values.append(button->isChecked());
  for (auto *group : findChildren<QGroupBox *>())
    if (group->isCheckable())
      values.append(group->isChecked());
  for (auto *combo : findChildren<QComboBox *>())
    if (combo != ui->comboTheme)
      values.append(combo->currentIndex());
  for (auto *edit : findChildren<QLineEdit *>())
    values.append(edit->text());
  values.append(MouseLocatorBinding::fromSequence(ui->keyMouseLocator->keySequence()));
  return values;
}

void SettingsDialog::accept()
{
  if (ui->comboTheme->currentData().toString() != themeId() && otherControlValues() == m_initialOtherControls) {
    m_savedThemeOnly = true;
    Settings::setValue(Settings::Gui::Theme, ui->comboTheme->currentData().toString());
    QDialog::accept();
    return;
  }
  Settings::setValue(Settings::Core::Port, ui->sbPort->value());
  Settings::setValue(Settings::Core::Interface, ui->comboInterface->currentData());
  Settings::setValue(Settings::Log::Level, ui->comboLogLevel->currentData());
  Settings::setValue(Settings::Log::ToFile, ui->groupLogToFile->isChecked());
  Settings::setValue(Settings::Log::File, ui->lineLogFilename->text());
  Settings::setValue(Settings::Daemon::Elevate, ui->cbElevateDaemon->isChecked());
  Settings::setValue(Settings::Gui::Autohide, ui->rbAutoHide->isChecked());
  Settings::setValue(Settings::Gui::AutoUpdateCheck, ui->cbAutoUpdate->isChecked());
  Settings::setValue(Settings::Core::PreventSleep, ui->cbPreventSleep->isChecked());
  Settings::setValue(Settings::Core::MouseLocator, ui->cbMouseLocator->isChecked());
  Settings::setValue(
      Settings::Core::MouseLocatorBinding, MouseLocatorBinding::fromSequence(ui->keyMouseLocator->keySequence())
  );
  Settings::setValue(Settings::Core::MouseLocatorStyle, ui->comboMouseLocatorStyle->currentData().toString());
  Settings::setValue(Settings::Security::Certificate, ui->lineTlsCertPath->text());
  Settings::setValue(Settings::Security::KeySize, ui->comboTlsKeyLength->currentText().toInt());
  Settings::setValue(Settings::Security::TlsEnabled, ui->groupSecurity->isChecked());
  Settings::setValue(Settings::Gui::CloseToTray, ui->rbCloseToTray->isChecked());
  Settings::setValue(Settings::Gui::SymbolicTrayIcon, ui->rbIconMono->isChecked());
  Settings::setValue(Settings::Security::CheckPeers, ui->cbRequireClientCert->isChecked());
  Settings::setValue(Settings::Core::Language, I18N::nativeTo639Name(ui->comboLanguage->currentText()));
  Settings::setValue(Settings::Gui::Theme, ui->comboTheme->currentData().toString());
  Settings::setValue(Settings::Log::GuiDebug, ui->cbGuiDebug->isChecked());
  Settings::setValue(Settings::Gui::ShowVersionInTitle, ui->cbShowVersion->isChecked());
  Settings::setValue(Settings::Gui::LaunchAtLogin, ui->cbLaunchAtLogin->isChecked());
  Settings::setValue(Settings::Core::EnableEnterCommand, ui->cbRunEnterCommand->isChecked());
  Settings::setValue(Settings::Core::EnableExitCommand, ui->cbRunExitCommand->isChecked());
  Settings::setValue(Settings::Core::ScreenEnterCommand, ui->lineCommandEnter->text());
  Settings::setValue(Settings::Core::ScreenExitCommand, ui->lineCommandExit->text());
  Settings::setValue(Settings::FileTransfer::Enabled, ui->groupFileTransfer->isChecked());
  {
    QString dir = ui->lineFileTransferDir->text().trimmed();
    if (dir.isEmpty()) {
      dir = Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString();
    }
    ui->lineFileTransferDir->setText(QDir(dir).absolutePath());
    Settings::setValue(Settings::FileTransfer::ReceiveDir, ui->lineFileTransferDir->text());
  }
  Settings::setValue(Settings::FileTransfer::MaxSizeMb, ui->sbFileTransferMaxMb->value());
  Settings::setValue(Settings::FileTransfer::LimitSpeed, ui->cbFileTransferLimitSpeed->isChecked());
  Settings::setValue(Settings::FileTransfer::MaxSpeedMibs, ui->sbFileTransferMaxSpeedMibs->value());
  Settings::setValue(Settings::Gui::ShellSendMenu, ui->cbShellSendMenu->isChecked());

  Settings::ProcessMode mode;
  if (ui->groupService->isChecked())
    mode = Settings::ProcessMode::Service;
  else
    mode = Settings::ProcessMode::Desktop;
  Settings::setValue(Settings::Core::ProcessMode, mode);

  if (Autostart::isSupported()) {
    Autostart::setEnabled(ui->cbLaunchAtLogin->isChecked());
  }

  if (WindowsShellContextMenu::isSupported()) {
    QString shellError;
    if (!WindowsShellContextMenu::setEnabled(ui->cbShellSendMenu->isChecked(), &shellError)) {
      QMessageBox::warning(
          this, tr("Explorer menu"),
          shellError.isEmpty() ? tr("Failed to update Explorer context menu.") : shellError
      );
    }
  }

  QDialog::accept();
}

void SettingsDialog::loadFromConfig()
{
  ui->sbPort->setValue(Settings::value(Settings::Core::Port).toInt());
  ui->comboLogLevel->setCurrentIndex(
      ui->comboLogLevel->findData(Settings::logLevelText(), Qt::UserRole, Qt::MatchFixedString)
  );
  ui->groupLogToFile->setChecked(Settings::value(Settings::Log::ToFile).toBool());
  ui->lineLogFilename->setText(Settings::value(Settings::Log::File).toString());
  ui->cbPreventSleep->setChecked(Settings::value(Settings::Core::PreventSleep).toBool());
  ui->cbMouseLocator->setChecked(Settings::value(Settings::Core::MouseLocator).toBool());
  ui->keyMouseLocator->setKeySequence(
      MouseLocatorBinding::toSequence(Settings::value(Settings::Core::MouseLocatorBinding).toString())
  );
  {
    const auto style = Settings::value(Settings::Core::MouseLocatorStyle).toString();
    const int styleIndex = ui->comboMouseLocatorStyle->findData(style);
    ui->comboMouseLocatorStyle->setCurrentIndex(styleIndex >= 0 ? styleIndex : 0);
  }
  {
    const auto theme = themeId();
    const int themeIndex = ui->comboTheme->findData(theme);
    ui->comboTheme->setCurrentIndex(themeIndex);
  }
  ui->groupFileTransfer->setChecked(Settings::value(Settings::FileTransfer::Enabled).toBool());
  {
    QString dir = Settings::value(Settings::FileTransfer::ReceiveDir).toString().trimmed();
    if (dir.isEmpty()) {
      dir = Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString();
    }
    ui->lineFileTransferDir->setText(QDir(dir).absolutePath());
  }
  ui->sbFileTransferMaxMb->setValue(Settings::value(Settings::FileTransfer::MaxSizeMb).toInt());
  ui->cbFileTransferLimitSpeed->setChecked(Settings::value(Settings::FileTransfer::LimitSpeed).toBool());
  ui->sbFileTransferMaxSpeedMibs->setValue(Settings::value(Settings::FileTransfer::MaxSpeedMibs).toInt());
  ui->sbFileTransferMaxSpeedMibs->setEnabled(ui->cbFileTransferLimitSpeed->isChecked());
  ui->lblFileTransferMaxSpeed->setEnabled(ui->cbFileTransferLimitSpeed->isChecked());
  ui->cbShellSendMenu->setChecked(Settings::value(Settings::Gui::ShellSendMenu).toBool());
  ui->cbElevateDaemon->setChecked(Settings::value(Settings::Daemon::Elevate).toBool());
  ui->cbAutoUpdate->setChecked(Settings::value(Settings::Gui::AutoUpdateCheck).toBool());
  ui->cbGuiDebug->setChecked(Settings::value(Settings::Log::GuiDebug).toBool());
  ui->cbShowVersion->setChecked(Settings::value(Settings::Gui::ShowVersionInTitle).toBool());
  ui->cbLaunchAtLogin->setChecked(Settings::value(Settings::Gui::LaunchAtLogin).toBool());
  ui->cbLaunchAtLogin->setEnabled(Autostart::isSupported());
  ui->cbLaunchAtLogin->setVisible(Autostart::isSupported());
  ui->cbRunEnterCommand->setChecked(Settings::value(Settings::Core::EnableEnterCommand).toBool());
  ui->cbRunExitCommand->setChecked(Settings::value(Settings::Core::EnableExitCommand).toBool());
  ui->lineCommandEnter->setText(Settings::value(Settings::Core::ScreenEnterCommand).toString());
  ui->lineCommandExit->setText(Settings::value(Settings::Core::ScreenExitCommand).toString());

  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  ui->groupService->setChecked(processMode == Settings::ProcessMode::Service);

  if (!deskflow::platform::isWindows())
    ui->groupService->setVisible(false);

  if (Settings::value(Settings::Gui::SymbolicTrayIcon).toBool())
    ui->rbIconMono->setChecked(true);
  else
    ui->rbIconColorful->setChecked(true);

  const auto autoHide = Settings::value(Settings::Gui::Autohide).toBool();
  ui->rbAutoHide->setChecked(autoHide);
  ui->rbShowOnStart->setChecked(!autoHide);

  const auto closeToTray = Settings::value(Settings::Gui::CloseToTray).toBool();
  ui->rbCloseToTray->setChecked(closeToTray);
  ui->rbExitOnClose->setChecked(!closeToTray);

  ui->lblDebugWarning->setVisible(
      Settings::value(Settings::Log::Level).toInt() > static_cast<int>(LogLevel::Level::Info)
  );

  ui->comboInterface->setCurrentText(Settings::value(Settings::Core::Interface).toString());
  if (ui->comboInterface->currentIndex() <= 0) {
    ui->comboInterface->setCurrentIndex(0);
    m_interfaceSetOnLoad = false;
  } else {
    m_interfaceSetOnLoad = true;
  }

  qDebug() << "load from config done";

  updateControls();
}

void SettingsDialog::updateTlsControls()
{
  const auto certificate = Settings::value(Settings::Security::Certificate).toString();
  if (QFile(certificate).exists()) {
    updateKeyLengthOnFile(certificate);
  }

  ui->comboTlsKeyLength->setCurrentText(Settings::value(Settings::Security::KeySize).toString());

  ui->lineTlsCertPath->setText(certificate);
  ui->cbRequireClientCert->setChecked(Settings::value(Settings::Security::CheckPeers).toBool());
  ui->groupSecurity->setChecked(TlsUtility::isEnabled());

  ui->groupSecurity->setEnabled(Settings::isWritable());

  updateTlsControlsEnabled();
}

void SettingsDialog::updateTlsControlsEnabled()
{
  const auto writable = Settings::isWritable();
  const auto tlsChecked = ui->groupSecurity->isChecked();

  auto enabled = writable && tlsChecked;
  ui->lblTlsKeyLength->setEnabled(enabled);
  ui->comboTlsKeyLength->setEnabled(enabled);
  ui->lblTlsCert->setEnabled(enabled);
  ui->widgetTlsCert->setEnabled(enabled);
  ui->btnTlsRegenCert->setEnabled(enabled);
  ui->cbRequireClientCert->setEnabled(enabled && !isClientMode());
}

bool SettingsDialog::isClientMode() const
{
  return Settings::value(Settings::Core::CoreMode) == Settings::CoreMode::Client;
}

void SettingsDialog::updateKeyLengthOnFile(const QString &path)
{
  if (!QFile(path).exists()) {
    qCritical("tls certificate file not found: %s", qUtf8Printable(path));
    return;
  }

  auto length = TlsUtility::getCertKeyLength(path);
  auto labelIcon = QPixmap(QIcon::fromTheme(QIcon::ThemeIcon::SecurityLow).pixmap(24, 24));
  if (length == 2048)
    labelIcon = QPixmap(QIcon::fromTheme(QStringLiteral("security-medium")).pixmap(24, 24));
  if (length == 4096)
    labelIcon = QPixmap(QIcon::fromTheme(QIcon::ThemeIcon::SecurityHigh).pixmap(24, 24));

  ui->lblTlsCertInfo->setPixmap(labelIcon);
  ui->lblTlsCertInfo->setToolTip(QStringLiteral("Key length: %1 bits").arg(QString::number(length)));
}

void SettingsDialog::updateControls()
{
  const bool writable = Settings::isWritable();
  const bool serviceChecked = ui->groupService->isChecked();
  const bool logToFile = ui->groupLogToFile->isChecked();

  ui->sbPort->setEnabled(writable);
  ui->btnAddFirewallRule->setEnabled(writable && WindowsFirewall::isSupported());
  ui->cbShellSendMenu->setEnabled(writable && WindowsShellContextMenu::isSupported());
  ui->comboInterface->setEnabled(writable);
  ui->comboLogLevel->setEnabled(writable);
  ui->groupLogToFile->setEnabled(writable);
  ui->comboLanguage->setEnabled(writable);
  ui->comboTheme->setEnabled(writable);
  ui->cbShowVersion->setEnabled(writable);
  ui->cbGuiDebug->setEnabled(writable);
  ui->rbIconColorful->setEnabled(writable);
  ui->rbIconMono->setEnabled(writable);
  ui->rbAutoHide->setEnabled(writable);
  ui->rbShowOnStart->setEnabled(writable);
  ui->btnClearAllSettings->setEnabled(writable);
  ui->cbAutoUpdate->setEnabled(writable);
  ui->cbPreventSleep->setEnabled(writable);
  ui->cbMouseLocator->setEnabled(writable);
  ui->keyMouseLocator->setEnabled(writable && ui->cbMouseLocator->isChecked());
  ui->comboMouseLocatorStyle->setEnabled(writable && ui->cbMouseLocator->isChecked());
  ui->lineTlsCertPath->setEnabled(writable);
  ui->comboTlsKeyLength->setEnabled(writable);
  ui->rbCloseToTray->setEnabled(writable);
  ui->rbExitOnClose->setEnabled(writable);
  ui->cbRunEnterCommand->setEnabled(writable);
  ui->cbRunExitCommand->setEnabled(writable);
  ui->lineCommandEnter->setEnabled(writable && ui->cbRunEnterCommand->isChecked());
  ui->lineCommandExit->setEnabled(writable && ui->cbRunExitCommand->isChecked());

  // Portable mode only ever applies to Windows.
  // Daemon options should only be available on Windows when *not* in portable mode.
  if (!Settings::isPortableMode()) {
    ui->groupService->setEnabled(writable);
    ui->cbElevateDaemon->setEnabled(writable && serviceChecked);
  } else if (ui->groupService->isVisibleTo(ui->tabAdvanced)) {
    ui->groupService->setVisible(false);
  }

  ui->widgetLogFilename->setEnabled(writable && logToFile);

  updateTlsControls();
}

void SettingsDialog::updateRequestedKeySize() const
{
  if (ui->comboTlsKeyLength->currentText() == Settings::value(Settings::Security::KeySize).toString())
    return;
  Settings::setValue(Settings::Security::KeySize, ui->comboTlsKeyLength->currentText());
}

void SettingsDialog::logLevelChanged()
{
  ui->lblDebugWarning->setVisible(ui->comboLogLevel->currentIndex() > static_cast<int>(LogLevel::Level::Info));
}

bool SettingsDialog::isModified() const
{
  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  const bool ignoreInterface = !m_interfaceSetOnLoad && (ui->comboInterface->currentIndex() == 0);
  QString storedReceiveDir = Settings::value(Settings::FileTransfer::ReceiveDir).toString().trimmed();
  if (storedReceiveDir.isEmpty()) {
    storedReceiveDir = Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString();
  }
  storedReceiveDir = QDir(storedReceiveDir).absolutePath();

  bool modified =
      (ui->sbPort->value() != Settings::value(Settings::Core::Port).toInt()) ||
      (ui->comboLogLevel->currentData() != Settings::logLevelText()) ||
      (ui->groupLogToFile->isChecked() != Settings::value(Settings::Log::ToFile).toBool()) ||
      (ui->lineLogFilename->text() != Settings::value(Settings::Log::File).toString()) ||
      (ui->rbAutoHide->isChecked() != Settings::value(Settings::Gui::Autohide).toBool()) ||
      (ui->cbPreventSleep->isChecked() != Settings::value(Settings::Core::PreventSleep).toBool()) ||
      (ui->cbMouseLocator->isChecked() != Settings::value(Settings::Core::MouseLocator).toBool()) ||
      (MouseLocatorBinding::fromSequence(ui->keyMouseLocator->keySequence()) !=
       Settings::value(Settings::Core::MouseLocatorBinding).toString()) ||
      (ui->comboMouseLocatorStyle->currentData().toString() !=
       Settings::value(Settings::Core::MouseLocatorStyle).toString()) ||
      (ui->rbCloseToTray->isChecked() != Settings::value(Settings::Gui::CloseToTray).toBool()) ||
      (ui->cbElevateDaemon->isChecked() != Settings::value(Settings::Daemon::Elevate).toBool()) ||
      (ui->cbAutoUpdate->isChecked() != Settings::value(Settings::Gui::AutoUpdateCheck).toBool()) ||
      (ui->cbGuiDebug->isChecked() != Settings::value(Settings::Log::GuiDebug).toBool()) ||
      (ui->cbShowVersion->isChecked() != Settings::value(Settings::Gui::ShowVersionInTitle).toBool()) ||
      (ui->cbLaunchAtLogin->isChecked() != Settings::value(Settings::Gui::LaunchAtLogin).toBool()) ||
      (ui->rbIconMono->isChecked() != Settings::value(Settings::Gui::SymbolicTrayIcon).toBool()) ||
      (ui->groupService->isChecked() != (processMode == Settings::ProcessMode::Service)) ||
      (ui->lineTlsCertPath->text() != Settings::value(Settings::Security::Certificate).toString()) ||
      (ui->comboTlsKeyLength->currentText() != Settings::value(Settings::Security::KeySize).toString()) ||
      (ui->groupSecurity->isChecked() != Settings::value(Settings::Security::TlsEnabled).toBool()) ||
      (ui->cbRequireClientCert->isChecked() != Settings::value(Settings::Security::CheckPeers).toBool()) ||
      (ui->cbRunEnterCommand->isChecked() != Settings::value(Settings::Core::EnableEnterCommand).toBool()) ||
      (ui->cbRunExitCommand->isChecked() != Settings::value(Settings::Core::EnableExitCommand).toBool()) ||
      (ui->lineCommandEnter->text() != Settings::value(Settings::Core::ScreenEnterCommand).toString()) ||
      (ui->lineCommandExit->text() != Settings::value(Settings::Core::ScreenExitCommand).toString()) ||
      (ui->groupFileTransfer->isChecked() != Settings::value(Settings::FileTransfer::Enabled).toBool()) ||
      (ui->lineFileTransferDir->text() != storedReceiveDir) ||
      (ui->sbFileTransferMaxMb->value() != Settings::value(Settings::FileTransfer::MaxSizeMb).toInt()) ||
      (ui->cbFileTransferLimitSpeed->isChecked() != Settings::value(Settings::FileTransfer::LimitSpeed).toBool()) ||
      (ui->sbFileTransferMaxSpeedMibs->value() != Settings::value(Settings::FileTransfer::MaxSpeedMibs).toInt()) ||
      (ui->cbShellSendMenu->isChecked() != Settings::value(Settings::Gui::ShellSendMenu).toBool()) ||
      (ui->comboTheme->currentData().toString() != themeId()) ||
      (I18N::nativeTo639Name(ui->comboLanguage->currentText()) != Settings::value(Settings::Core::Language).toString());

  if (!ignoreInterface)
    modified = modified || ui->comboInterface->currentText() != Settings::value(Settings::Core::Interface).toString();
  return modified;
}

bool SettingsDialog::isDefault() const
{
  const auto processMode = Settings::defaultValue(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  const auto logLevelIndex =
      static_cast<int>(LogLevel::fromOption(Settings::defaultValue(Settings::Log::Level).toString()));

  return (
      (ui->sbPort->value() == Settings::defaultValue(Settings::Core::Port).toInt()) &&
      (ui->comboLogLevel->currentIndex() == logLevelIndex) &&
      (ui->groupLogToFile->isChecked() == Settings::defaultValue(Settings::Log::ToFile).toBool()) &&
      (ui->lineLogFilename->text() == Settings::defaultValue(Settings::Log::File).toString()) &&
      (ui->rbAutoHide->isChecked() == Settings::defaultValue(Settings::Gui::Autohide).toBool()) &&
      (ui->cbPreventSleep->isChecked() == Settings::defaultValue(Settings::Core::PreventSleep).toBool()) &&
      (ui->cbMouseLocator->isChecked() == Settings::defaultValue(Settings::Core::MouseLocator).toBool()) &&
      (MouseLocatorBinding::fromSequence(ui->keyMouseLocator->keySequence()) ==
       Settings::defaultValue(Settings::Core::MouseLocatorBinding).toString()) &&
      (ui->comboMouseLocatorStyle->currentData().toString() ==
       Settings::defaultValue(Settings::Core::MouseLocatorStyle).toString()) &&
      (ui->rbCloseToTray->isChecked() == Settings::defaultValue(Settings::Gui::CloseToTray).toBool()) &&
      (ui->cbElevateDaemon->isChecked() == Settings::defaultValue(Settings::Daemon::Elevate).toBool()) &&
      (ui->cbAutoUpdate->isChecked() == Settings::defaultValue(Settings::Gui::AutoUpdateCheck).toBool()) &&
      (ui->cbGuiDebug->isChecked() == Settings::defaultValue(Settings::Log::GuiDebug).toBool()) &&
      (ui->cbShowVersion->isChecked() == Settings::defaultValue(Settings::Gui::ShowVersionInTitle).toBool()) &&
      (ui->cbLaunchAtLogin->isChecked() == Settings::defaultValue(Settings::Gui::LaunchAtLogin).toBool()) &&
      (ui->rbIconMono->isChecked() == Settings::defaultValue(Settings::Gui::SymbolicTrayIcon).toBool()) &&
      (ui->groupService->isChecked() == (processMode == Settings::ProcessMode::Service)) &&
      (ui->comboInterface->currentIndex() == 0) &&
      (ui->lineTlsCertPath->text() == Settings::defaultValue(Settings::Security::Certificate).toString()) &&
      (ui->comboTlsKeyLength->currentText() == Settings::defaultValue(Settings::Security::KeySize).toString()) &&
      (ui->groupSecurity->isChecked() == Settings::defaultValue(Settings::Security::TlsEnabled).toBool()) &&
      (ui->cbRequireClientCert->isChecked() == Settings::defaultValue(Settings::Security::CheckPeers).toBool()) &&
      (ui->lineCommandEnter->text() == Settings::defaultValue(Settings::Core::ScreenEnterCommand).toString()) &&
      (ui->lineCommandExit->text() == Settings::defaultValue(Settings::Core::ScreenExitCommand).toString()) &&
      (ui->cbRunEnterCommand->isChecked() == Settings::defaultValue(Settings::Core::EnableEnterCommand).toBool()) &&
      (ui->cbRunExitCommand->isChecked() == Settings::defaultValue(Settings::Core::EnableExitCommand).toBool()) &&
      (ui->groupFileTransfer->isChecked() == Settings::defaultValue(Settings::FileTransfer::Enabled).toBool()) &&
      (ui->lineFileTransferDir->text() ==
       QDir(Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString()).absolutePath()) &&
      (ui->sbFileTransferMaxMb->value() == Settings::defaultValue(Settings::FileTransfer::MaxSizeMb).toInt()) &&
      (ui->cbFileTransferLimitSpeed->isChecked() ==
       Settings::defaultValue(Settings::FileTransfer::LimitSpeed).toBool()) &&
      (ui->sbFileTransferMaxSpeedMibs->value() ==
       Settings::defaultValue(Settings::FileTransfer::MaxSpeedMibs).toInt()) &&
      (ui->cbShellSendMenu->isChecked() == Settings::defaultValue(Settings::Gui::ShellSendMenu).toBool()) &&
      (ui->comboTheme->currentData().toString() == Settings::defaultValue(Settings::Gui::Theme).toString()) &&
      (I18N::nativeTo639Name(ui->comboLanguage->currentText()) ==
       Settings::defaultValue(Settings::Core::Language).toString())
  );
}

void SettingsDialog::resetToDefault()
{
  ui->sbPort->setValue(Settings::defaultValue(Settings::Core::Port).toInt());
  ui->comboLogLevel->setCurrentIndex(
      static_cast<int>(LogLevel::fromOption(Settings::defaultValue(Settings::Log::Level).toString()))
  );
  ui->groupLogToFile->setChecked(Settings::defaultValue(Settings::Log::ToFile).toBool());
  ui->lineLogFilename->setText(Settings::defaultValue(Settings::Log::File).toString());
  ui->cbPreventSleep->setChecked(Settings::defaultValue(Settings::Core::PreventSleep).toBool());
  ui->cbMouseLocator->setChecked(Settings::defaultValue(Settings::Core::MouseLocator).toBool());
  ui->keyMouseLocator->setKeySequence(
      MouseLocatorBinding::toSequence(Settings::defaultValue(Settings::Core::MouseLocatorBinding).toString())
  );
  {
    const auto style = Settings::defaultValue(Settings::Core::MouseLocatorStyle).toString();
    const int styleIndex = ui->comboMouseLocatorStyle->findData(style);
    ui->comboMouseLocatorStyle->setCurrentIndex(styleIndex >= 0 ? styleIndex : 0);
  }
  ui->cbElevateDaemon->setChecked(Settings::defaultValue(Settings::Daemon::Elevate).toBool());
  ui->cbAutoUpdate->setChecked(Settings::defaultValue(Settings::Gui::AutoUpdateCheck).toBool());
  ui->cbGuiDebug->setChecked(Settings::defaultValue(Settings::Log::GuiDebug).toBool());
  ui->cbShowVersion->setChecked(Settings::defaultValue(Settings::Gui::ShowVersionInTitle).toBool());
  ui->cbLaunchAtLogin->setChecked(Settings::defaultValue(Settings::Gui::LaunchAtLogin).toBool());
  ui->cbRunEnterCommand->setChecked(Settings::defaultValue(Settings::Core::EnableEnterCommand).toBool());
  ui->cbRunExitCommand->setChecked(Settings::defaultValue(Settings::Core::EnableExitCommand).toBool());
  ui->lineCommandEnter->setText(Settings::defaultValue(Settings::Core::ScreenEnterCommand).toString());
  ui->lineCommandExit->setText(Settings::defaultValue(Settings::Core::ScreenExitCommand).toString());
  ui->groupFileTransfer->setChecked(Settings::defaultValue(Settings::FileTransfer::Enabled).toBool());
  ui->lineFileTransferDir->setText(
      QDir(Settings::defaultValue(Settings::FileTransfer::ReceiveDir).toString()).absolutePath()
  );
  ui->sbFileTransferMaxMb->setValue(Settings::defaultValue(Settings::FileTransfer::MaxSizeMb).toInt());
  ui->cbFileTransferLimitSpeed->setChecked(Settings::defaultValue(Settings::FileTransfer::LimitSpeed).toBool());
  ui->sbFileTransferMaxSpeedMibs->setValue(Settings::defaultValue(Settings::FileTransfer::MaxSpeedMibs).toInt());
  ui->sbFileTransferMaxSpeedMibs->setEnabled(ui->cbFileTransferLimitSpeed->isChecked());
  ui->lblFileTransferMaxSpeed->setEnabled(ui->cbFileTransferLimitSpeed->isChecked());
  ui->cbShellSendMenu->setChecked(Settings::defaultValue(Settings::Gui::ShellSendMenu).toBool());

  const auto autoHide = Settings::defaultValue(Settings::Gui::Autohide).toBool();
  ui->rbCloseToTray->setChecked(autoHide);
  ui->rbExitOnClose->setChecked(!autoHide);

  const auto closeToTray = Settings::defaultValue(Settings::Gui::CloseToTray).toBool();
  ui->rbCloseToTray->setChecked(closeToTray);
  ui->rbExitOnClose->setChecked(!closeToTray);

  const auto processMode = Settings::defaultValue(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  ui->groupService->setChecked(processMode == Settings::ProcessMode::Service);

  if (!deskflow::platform::isWindows())
    ui->groupService->setVisible(false);

  if (Settings::defaultValue(Settings::Gui::SymbolicTrayIcon).toBool())
    ui->rbIconMono->setChecked(true);
  else
    ui->rbIconColorful->setChecked(true);

  ui->lblDebugWarning->setVisible(false);

  ui->comboInterface->setCurrentIndex(0);

  const auto defaultLang = Settings::defaultValue(Settings::Core::Language).toString();
  ui->comboLanguage->setCurrentText(I18N::toNativeName(defaultLang));
  I18N::setLanguage(defaultLang);

  {
    const auto theme = Settings::defaultValue(Settings::Gui::Theme).toString();
    const int themeIndex = ui->comboTheme->findData(theme);
    ui->comboTheme->setCurrentIndex(themeIndex);
  }

  qDebug() << "reset to default values";
  updateControls();
  setButtonBoxEnabledButtons();
}

void SettingsDialog::setButtonBoxEnabledButtons() const
{
  const bool modified = isModified();
  m_buttonBox->enableSave(modified);
  m_buttonBox->enableReset(modified);
  m_buttonBox->enableRestoreDefaults(!isDefault());
}

SettingsDialog::~SettingsDialog() = default;
