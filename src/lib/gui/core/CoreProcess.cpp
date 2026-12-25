/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2024 - 2025 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "CoreProcess.h"

#include "common/ExitCodes.h"
#include "gui/ipc/CoreIpcClient.h"
#include "gui/ipc/DaemonIpcClient.h"

#if defined(Q_OS_MACOS)
#include "OSXHelpers.h"
#endif

#ifdef Q_OS_LINUX
#include <signal.h>
#include <sys/prctl.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaEnum>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QTextStream>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <memory>
#endif

namespace deskflow::gui {

#ifdef Q_OS_WIN
// Only the GUI owns this unnamed, non-inheritable job. Windows closes its
// handle even when the GUI crashes. Helpers launched by the core stay independent.
static bool bindDesktopCore(QProcess *process)
{
  using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
  Handle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
  if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return false;

  Handle child(OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(process->processId())), CloseHandle);
  if (!child || !AssignProcessToJobObject(job.get(), child.get()))
    return false;

  QObject::connect(process, &QProcess::finished, process, [job = std::move(job)]() mutable { job.reset(); });
  return true;
}
#endif

const int kRetryDelay = 1000;
const auto kLineSplitRegex = QRegularExpression("\r|\n|\r\n");

QString CoreProcess::processModeToString(const Settings::ProcessMode mode)
{
  return QVariant::fromValue(mode).toString().toLower();
}

QString CoreProcess::processStateToString(const CoreProcess::ProcessState state)
{
  return QVariant::fromValue(state).toString().toLower();
}

/**
 * @brief Wraps options that contain spaces in quotes
 *
 * Useful to handle things like paths with spaces (e.g. "C:\Program Files").
 *
 * Can also be used to create a representation of a command that can be pasted
 * into a terminal.
 */
QString CoreProcess::makeQuotedArgs(const QString &app, const QStringList &args)
{
  QStringList command = {app};
  command.append(args);

  static const auto quote = QStringLiteral("\"");
  static const auto space = QStringLiteral(" ");
  QStringList quoted;
  for (const auto &item : std::as_const(command)) {
    auto temp = item.simplified();
    if (const auto wrapped = (temp.startsWith(quote) && temp.endsWith(quote)); temp.contains(space) && !wrapped) {
      temp = QStringLiteral("%1%2%1").arg(quote, temp);
    }
    quoted.append(temp);
  }

  return quoted.join(space);
}

/**
 * @brief If IPv6, ensures the IP is surround in square brackets.
 */
QString CoreProcess::wrapIpv6(const QString &address)
{
  static const auto colon = QStringLiteral(":");
  static const auto openBracket = QStringLiteral("[");
  static const auto closeBracket = QStringLiteral("]");

  if (!address.contains(colon) || address.isEmpty()) {
    return address;
  }

  QString wrapped = address;

  if (!address.startsWith(openBracket)) {
    wrapped.prepend(openBracket);
  }

  if (!address.endsWith(closeBracket)) {
    wrapped.append(closeBracket);
  }

  return wrapped;
}

//
// CoreProcess
//

CoreProcess::CoreProcess(const ServerConfig &serverConfig)
    : m_serverConfig(serverConfig),
      m_daemonIpcClient{new ipc::DaemonIpcClient(this)}
{
  connect(&m_bluetoothTransport, &bluetooth::Transport::status, this, [this](const QString &message) {
    qInfo().noquote() << "[Bluetooth]" << message;
    Q_EMIT bluetoothStatus(message);
  });
  m_appPath = QStringLiteral("%1/%2").arg(QCoreApplication::applicationDirPath(), kCoreBinName);
  if (!QFile::exists(m_appPath)) {
    qCritical("core server binary does not exist");
  }

  connect(m_daemonIpcClient, &ipc::DaemonIpcClient::connected, this, &CoreProcess::daemonIpcClientConnected);
  connect(
      m_daemonIpcClient, &ipc::DaemonIpcClient::connectionFailed, this, &CoreProcess::daemonIpcClientConnectionFailed
  );
  connect(m_daemonIpcClient, &ipc::DaemonIpcClient::logPathReceived, this, &CoreProcess::setupDaemonLogTail);

  connect(&m_retryTimer, &QTimer::timeout, this, [this] {
    if (m_processState == ProcessState::RetryPending) {
      start();
    } else {
      qDebug("retry cancelled, process state is not retry pending");
    }
  });
}

void CoreProcess::onProcessReadyReadStandardOutput()
{
  if (m_process) {
    handleLogLines(QString::fromUtf8(m_process->readAllStandardOutput()));
  }
}

void CoreProcess::onProcessReadyReadStandardError()
{
  if (m_process) {
    handleLogLines(QString::fromUtf8(m_process->readAllStandardError()));
  }
}

void CoreProcess::daemonIpcClientConnected()
{
  applyLogLevel();
  m_daemonIpcClient->requestLogPath();
}

void CoreProcess::checkExistingProcess()
{
  qInfo("checking existing core");

  auto *client = new ipc::CoreIpcClient(this);
  // Always stop an existing core so this GUI can own the process and IPC.
  // Leaving it running left the UI stuck on "Start" with no connection state.
  connect(client, &ipc::CoreIpcClient::connected, this, [client] {
    qInfo("existing core found, asking it to stop so this GUI can take over");
    client->sendStop();
  });
  connect(client, &ipc::CoreIpcClient::versionMismatch, this, [client] {
    qInfo("existing core has mismatched version, asking it to stop");
    client->sendStop();
  });
  connect(client, &ipc::CoreIpcClient::serverShutdown, this, [this, client] {
    qInfo("existing core stopped successfully");
    client->deleteLater();
    setProcessState(ProcessState::RetryPending);
    m_retryTimer.setSingleShot(true);
    m_retryTimer.start(kRetryDelay);
  });
  connect(client, &ipc::CoreIpcClient::connectionFailed, this, [this, client] {
    qInfo("could not contact existing core, retrying start");
    client->deleteLater();
    setProcessState(ProcessState::RetryPending);
    m_retryTimer.setSingleShot(true);
    m_retryTimer.start(kRetryDelay);
  });
  client->connectToServer();
}

void CoreProcess::onProcessFinished(int exitCode, QProcess::ExitStatus)
{
  if (m_coreIpcClient) {
    m_coreIpcClient->disconnectFromServer();
    m_coreIpcClient->deleteLater();
    m_coreIpcClient = nullptr;
  }
  m_bluetoothTransport.stop();
  m_bluetoothSession.clear();
  using enum ProcessState;
  setConnectionState(ConnectionState::Disconnected);

  if (m_retryTimer.isActive()) {
    m_retryTimer.stop();
  }

  if (exitCode == s_exitInputStall && m_processState == Started) {
    qWarning("X11 input watchdog released stalled capture; restarting the core");
    setProcessState(RetryPending);
    m_retryTimer.setSingleShot(true);
    m_retryTimer.start(kRetryDelay);
    return;
  }

  if (exitCode != s_exitSuccess) {
    setProcessState(Stopped);
    if (exitCode == s_exitDuplicate) {
      checkExistingProcess();
      return;
    }
    qWarning("desktop process exited with code: %d", exitCode);
    return;
  }

  qDebug("desktop process exited normally");

  if (const auto wasStarted = m_processState == Started; wasStarted) {
    qDebug("desktop process was running, retrying in %d ms", kRetryDelay);
    setProcessState(RetryPending);
    m_retryTimer.setSingleShot(true);
    m_retryTimer.start(kRetryDelay);
  } else {
    setProcessState(Stopped);
  }
}

void CoreProcess::applyLogLevel()
{
  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  if (processMode == ProcessMode::Service) {
    qDebug() << "setting daemon log level:" << Settings::logLevelText();
    m_daemonIpcClient->sendLogLevel(Settings::logLevelText());
  }
}

void CoreProcess::startForegroundProcess(const QStringList &args)
{
  using enum ProcessState;

  if (m_processState != Starting) {
    qCritical("not starting core desktop process, unexpected process state");
    return;
  }

  // only make quoted args for printing the command for convenience; so that the
  // core command can be easily copy/pasted to the terminal for testing.
  const auto quoted = makeQuotedArgs(m_appPath, args);
  qInfo("running command: %s", qPrintable(quoted));

#ifdef Q_OS_LINUX
  m_process->setChildProcessModifier([] {
    // the core process becomes orphaned when the gui process exits abruptly (e.g. with kill -9),
    // so ensure the os also kills the core when that happens to the gui.
    prctl(PR_SET_PDEATHSIG, SIGTERM);
  });
#endif

  m_process->start(m_appPath, args);

  if (m_process->waitForStarted()) {
#ifdef Q_OS_WIN
    if (!bindDesktopCore(m_process)) {
      qWarning() << "Cannot bind desktop core to GUI lifetime, Windows error:" << GetLastError();
      m_process->kill();
      Q_EMIT error(Error::StartFailed);
      return;
    }
#endif
    setProcessState(Started);
  } else {
    m_bluetoothTransport.stop();
    m_bluetoothSession.clear();
    setProcessState(Stopped);
    Q_EMIT error(Error::StartFailed);
  }
}

void CoreProcess::startProcessFromDaemon()
{
  if (m_processState != ProcessState::Starting) {
    qCritical("not starting core process from daemon, unexpected process state");
    return;
  }

  const auto configFile = Settings::settingsFile();
  qInfo("sending start to daemon (config file: %s)", qPrintable(configFile));

  auto sendStart = [this, configFile] {
    m_daemonIpcClient->sendConfigFile(configFile);
    m_daemonIpcClient->sendStartProcess();
    setProcessState(ProcessState::Started);
  };

  if (m_daemonIpcClient->isConnected()) {
    sendStart();
  } else {
    connect(
        m_daemonIpcClient, &ipc::DaemonIpcClient::connected, this, sendStart,
        static_cast<Qt::ConnectionType>(Qt::SingleShotConnection | Qt::QueuedConnection)
    );
    m_daemonIpcClient->connectToServer();
  }
}

void CoreProcess::stopForegroundProcess()
{
  if (m_processState != ProcessState::Stopping) {
    qCritical("not stopping core desktop process, unexpected process state");
    return;
  }

  if (!m_process || m_process->state() == QProcess::NotRunning) {
    setProcessState(ProcessState::Stopped);
    return;
  }

  // Scope both deadlines to this child. A late timeout must never stop its successor.
  auto *child = m_process;
  const bool viaIpc = m_coreIpcClient && m_coreIpcClient->isConnected();
  qInfo("stopping desktop core pid=%lld via %s", qlonglong(child->processId()), viaIpc ? "IPC" : "terminate");
  QTimer::singleShot(5000, child, [this, child] {
    if (child == m_process && m_processState == ProcessState::Stopping && child->state() != QProcess::NotRunning) {
      qWarning() << "desktop core did not exit after terminate, killing pid" << child->processId();
      child->kill();
    }
  });
  if (viaIpc) {
    QTimer::singleShot(kRetryDelay, child, [this, child] {
      if (child == m_process && m_processState == ProcessState::Stopping && child->state() == QProcess::Running) {
        qWarning("desktop core did not exit after IPC stop, requesting termination");
        child->terminate();
      }
    });
    m_coreIpcClient->sendStop();
  } else {
    child->terminate();
  }
}

void CoreProcess::stopProcessFromDaemon()
{
  if (m_processState != ProcessState::Stopping) {
    qCritical("not stopping core process from daemon, unexpected process state");
    return;
  }

  auto sendStop = [this] {
    m_daemonIpcClient->sendStopProcess();
    setProcessState(ProcessState::Stopped);
  };

  if (m_daemonIpcClient->isConnected()) {
    sendStop();
  } else {
    connect(
        m_daemonIpcClient, &ipc::DaemonIpcClient::connected, this, sendStop,
        static_cast<Qt::ConnectionType>(Qt::SingleShotConnection | Qt::QueuedConnection)
    );
    m_daemonIpcClient->connectToServer();
  }
}

void CoreProcess::handleLogLines(const QString &text)
{
  const auto lines = text.split(kLineSplitRegex);
  for (const auto &line : lines) {
    if (line.isEmpty()) {
      continue;
    }

#if defined(Q_OS_MACOS)
    // HACK: macOS 10.13.4+ spamming error lines in logs making them
    // impossible to read and debug; giving users a red herring.
    if (line.contains("calling TIS/TSM in non-main thread environment")) {
      continue;
    }

    // the core process is not allowed to show the permission prompt
    // (called "notification permission") and the notification log line is emitted from
    // deep inside cocoa code in the core binary to stdout, so it can't be sent over
    // ipc from the core to the gui and instead the gui has to parse the core output.
    static const QString needle = "OSX Notification: ";
    if (line.contains(needle) && line.contains('|')) {
      const int delimiterPosition = line.indexOf('|');
      const int start = line.indexOf(needle);
      const QString title = line.mid(start + needle.length(), delimiterPosition - start - needle.length());
      const QString body = line.mid(delimiterPosition + 1, line.length() - delimiterPosition);
      if (!showOSXNotification(title, body)) {
        qDebug("osx notification was not shown");
      }
    }
#endif

    Q_EMIT logLine(line);
  }
}

void CoreProcess::start(std::optional<ProcessMode> processModeOption)
{
  if (m_processState == ProcessState::Stopping) {
    qInfo("deferring core start until shutdown completes");
    m_startAfterStop = true;
    m_pendingMode = processModeOption;
    return;
  }
  m_startAfterStop = false;
  if (m_processState == ProcessState::Started || m_processState == ProcessState::Starting) {
    qInfo("ignoring duplicate core start request");
    return;
  }
  m_retryTimer.stop();

  if (m_mode == Settings::CoreMode::None) {
    qCritical("not starting core process, no core mode set");
    return;
  }

  QMutexLocker locker(&m_processMutex);

  const auto currentMode = Settings::value(Settings::Core::ProcessMode).value<ProcessMode>();
  const auto processMode = processModeOption.value_or(currentMode);
  const auto coreMode = QVariant::fromValue(m_mode).toString().toLower();

  m_bluetoothTransport.stop();
  m_bluetoothSession.clear();
  const bool bluetoothEnabled = Settings::value(Settings::Bluetooth::Enabled).toBool();
  if (bluetoothEnabled) {
    QString reason;
    if (processMode != ProcessMode::Desktop)
      reason = tr("蓝牙直连需要桌面进程模式，请在偏好设置中更改。");
    else if (Settings::value(Settings::Core::DirectEthernet).toBool())
      reason = tr("蓝牙直连与网线直连不能同时启用。");
    else if (!Settings::value(Settings::Security::TlsEnabled).toBool() ||
             !Settings::value(Settings::Security::CheckPeers).toBool())
      reason = tr("蓝牙直连需要启用 TLS 加密和证书指纹验证。");
    if (!reason.isEmpty()) {
      setProcessState(ProcessState::Stopped);
      setConnectionState(ConnectionState::Disconnected);
      Q_EMIT bluetoothError(reason);
      return;
    }
  }

  qInfo().noquote() << QString("starting %1 process (%2 mode)").arg(coreMode, processModeToString(processMode));

  setProcessState(ProcessState::Starting);

#ifdef Q_OS_MACOS
  requestOSXNotificationPermission();
#endif

  setConnectionState(ConnectionState::Connecting);

  if (processMode == ProcessMode::Desktop) {
    if (m_process)
      m_process->deleteLater();
    m_process = new QProcess(this);
    connect(m_process, &QProcess::finished, this, &CoreProcess::onProcessFinished, Qt::UniqueConnection);
    connect(
        m_process, &QProcess::readyReadStandardOutput, this, &CoreProcess::onProcessReadyReadStandardOutput,
        Qt::UniqueConnection
    );
    connect(
        m_process, &QProcess::readyReadStandardError, this, &CoreProcess::onProcessReadyReadStandardError,
        Qt::UniqueConnection
    );
  }

  QStringList args = {coreMode};

  if (m_mode == Settings::CoreMode::Server) {
    const auto [hasNeededPermissions, configFilename] = persistServerConfig();
    if (configFilename.isEmpty()) {
      qCritical("not starting core process, no server config file");
      setProcessState(ProcessState::Stopped);
      setConnectionState(ConnectionState::Disconnected);
      Q_EMIT error(Error::StartFailed);
      return;
    }
    if (!hasNeededPermissions) {
      setProcessState(ProcessState::Stopped);
      setConnectionState(ConnectionState::Disconnected);
      Q_EMIT error(Error::StartFailed);
      return;
    }
    qInfo("core config file: %s", qPrintable(configFilename));
  }

  auto settingsFile = Settings::settingsFile();
  if (bluetoothEnabled) {
    QString reason;
    const bool server = m_mode == Settings::CoreMode::Server;
    if (!m_bluetoothTransport.start(server, Settings::value(Settings::Bluetooth::Peer).toString(), reason) ||
        !m_bluetoothSession.prepare(server, m_bluetoothTransport.port(), reason)) {
      m_bluetoothTransport.stop();
      m_bluetoothSession.clear();
      setProcessState(ProcessState::Stopped);
      setConnectionState(ConnectionState::Disconnected);
      qWarning().noquote() << "[Bluetooth]" << reason;
      Q_EMIT bluetoothError(reason);
      return;
    }
    settingsFile = m_bluetoothSession.settingsFile();
  }
  if (!settingsFile.isEmpty())
    args << QStringLiteral("--settings") << settingsFile;

  qDebug().noquote() << "log level:" << Settings::logLevelText();

  if (Settings::value(Settings::Log::ToFile).toBool()) {
    const auto logFile = Settings::value(Settings::Log::File).toString();
    QDir(QFileInfo(logFile).absolutePath()).mkpath(".");
    qInfo().noquote() << "log file:" << logFile;
  }

  // Wired before the start calls so it catches Started from both sync (desktop) and async (service) paths.
  connect(
      this, &CoreProcess::processStateChanged, this,
      [this](ProcessState state) {
        if (state != ProcessState::Started) {
          return;
        }

        // Delay briefly to give the core process time to start its IPC server.
        QTimer::singleShot(kRetryDelay, this, [this] {
          if (m_processState != ProcessState::Started) {
            return;
          }

          if (m_coreIpcClient) {
            m_coreIpcClient->disconnectFromServer();
            m_coreIpcClient->deleteLater();
            m_coreIpcClient = nullptr;
          }

          m_coreIpcClient = new ipc::CoreIpcClient(this);
          // Direct Ethernet / TLS handshake can delay the core IPC socket past
          // a single 1s wait. Keep retrying while the process is still running.
          m_coreIpcClient->setRetryLimit(20);
          m_coreIpcClient->setRetryIntervalMs(250);
          connect(m_coreIpcClient, &ipc::CoreIpcClient::commandReceived, this, &CoreProcess::onCoreIpcMessageReceived);
          connect(m_coreIpcClient, &ipc::CoreIpcClient::connected, this, [this] {
            if (m_mode == Settings::CoreMode::Client)
              peerPort(-1);
            refreshGameMouseKey();
            qDebug("connected to core ipc server");
          });
          connect(m_coreIpcClient, &ipc::CoreIpcClient::connectionFailed, this, [this] {
            Q_EMIT peerBind(QString());
            qWarning("failed to establish core ipc connection");
            if (m_processState == ProcessState::Started) {
              QTimer::singleShot(kRetryDelay, this, [this] {
                if (m_processState == ProcessState::Started && m_coreIpcClient &&
                    !m_coreIpcClient->isConnected()) {
                  m_coreIpcClient->connectToServer();
                }
              });
            }
          });
          connect(m_coreIpcClient, &ipc::CoreIpcClient::serverShutdown, this, [this, client = m_coreIpcClient] {
            Q_EMIT peerBind(QString());
            qDebug("core ipc server shut down cleanly");
            client->deleteLater();
            if (m_coreIpcClient == client)
              m_coreIpcClient = nullptr;
          });

          m_coreIpcClient->connectToServer();
        });
      },
      static_cast<Qt::ConnectionType>(Qt::SingleShotConnection | Qt::QueuedConnection)
  );

  if (processMode == ProcessMode::Desktop) {
    startForegroundProcess(args);
  } else if (processMode == ProcessMode::Service) {
    startProcessFromDaemon();
  }

  m_lastProcessMode = processMode;
}

void CoreProcess::stop(std::optional<ProcessMode> processModeOption)
{
  QMutexLocker locker(&m_processMutex);
  m_startAfterStop = false;
  m_retryTimer.stop();
  if (m_processState == ProcessState::Stopping)
    return;
  m_bluetoothTransport.stop();

  const auto currentMode = Settings::value(Settings::Core::ProcessMode).value<ProcessMode>();
  const auto processMode = processModeOption.value_or(currentMode);

  qInfo("stopping core process (%s mode)", qPrintable(processModeToString(processMode)));

  if (m_coreIpcClient && processMode != ProcessMode::Desktop) {
    m_coreIpcClient->disconnectFromServer();
    m_coreIpcClient->deleteLater();
    m_coreIpcClient = nullptr;
  }

  if (m_processState == ProcessState::Starting || m_processState == ProcessState::RetryPending) {
    setProcessState(ProcessState::Stopped);
  } else if (m_processState != ProcessState::Stopped) {
    setProcessState(ProcessState::Stopping);

    if (processMode == ProcessMode::Service) {
      stopProcessFromDaemon();
    } else if (processMode == ProcessMode::Desktop) {
      stopForegroundProcess();
    }

  } else {
    qWarning("core process already stopped");
  }

  setConnectionState(ConnectionState::Disconnected);
}

void CoreProcess::restart()
{
  if (m_processState != ProcessState::Stopped && m_processState != ProcessState::Stopping)
    stop(m_lastProcessMode);
  start();
}

void CoreProcess::cleanup()
{
  m_startAfterStop = false;
  m_retryTimer.stop();
  m_bluetoothTransport.stop();
  qInfo("cleaning up core process");

  const auto isDesktop = Settings::value(Settings::Core::ProcessMode).value<ProcessMode>() == ProcessMode::Desktop;
  const auto isRunning = m_processState == ProcessState::Started;
  if (isDesktop && isRunning) {
    stop();
  }
}

QPair<bool, QString> CoreProcess::persistServerConfig() const
{
  if (Settings::value(Settings::Server::ExternalConfig).toBool()) {
    return {Settings::isServerConfigFileReadable(), Settings::value(Settings::Server::ExternalConfigFile).toString()};
  }

  const auto configFilePath = Settings::defaultValue(Settings::Server::ExternalConfigFile).toString();
  QFile configFile(configFilePath);
  if (!configFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    qWarning() << "failed to open core config file for write:" << configFilePath;
    return {false, configFile.fileName()};
  }

  m_serverConfig.save(configFile);
  configFile.close();
  return {Settings::isServerConfigFileReadable(), configFile.fileName()};
}

void CoreProcess::setConnectionState(ConnectionState state)
{
  if (m_connectionState == state) {
    return;
  }

  m_connectionState = state;
  Q_EMIT connectionStateChanged(state);
}

void CoreProcess::setProcessState(ProcessState state)
{
  if (m_processState == state) {
    return;
  }

  qDebug(
      "core process state changed: %s -> %s", //
      qPrintable(processStateToString(m_processState)), qPrintable(processStateToString(state))
  );
  m_processState = state;
  Q_EMIT processStateChanged(state);
  if (state == ProcessState::Stopped && m_startAfterStop) {
    // stop() may still hold the mutex. Explicit stop/cleanup cancels this request.
    QTimer::singleShot(0, this, [this] {
      if (m_startAfterStop && m_processState == ProcessState::Stopped)
        start(m_pendingMode);
    });
  }
}

bool CoreProcess::sendFiles(const QString &peer, const QStringList &paths)
{
  if (!m_bluetoothSession.settingsFile().isEmpty())
    return false;
  if (!m_coreIpcClient || !m_coreIpcClient->isConnected()) {
    qWarning("cannot send files, core ipc is not connected");
    return false;
  }
  if (paths.isEmpty()) {
    return false;
  }

  QTemporaryFile manifest(QDir::temp().filePath(QStringLiteral("deskconnect-send-XXXXXX.txt")));
  manifest.setAutoRemove(false);
  if (!manifest.open()) {
    qWarning("cannot send files, failed to write manifest");
    return false;
  }

  QTextStream out(&manifest);
  out << QStringLiteral("peer=%1\n").arg(peer);
  for (const auto &path : paths) {
    out << path << '\n';
  }
  out.flush();
  const QString manifestPath = manifest.fileName();
  manifest.close();

  m_coreIpcClient->sendFiles(manifestPath);
  return true;
}

void CoreProcess::cancelFileTransfer()
{
  if (!m_coreIpcClient || !m_coreIpcClient->isConnected()) {
    qWarning("cannot cancel file transfer, core ipc is not connected");
    return;
  }
  m_coreIpcClient->cancelFileTransfer();
}

void CoreProcess::fileTransferFullSpeed()
{
  if (!m_coreIpcClient || !m_coreIpcClient->isConnected()) {
    qWarning("cannot boost file transfer, core ipc is not connected");
    return;
  }
  m_coreIpcClient->fileTransferFullSpeed();
}

void CoreProcess::refreshGameMouseKey()
{
  if (m_coreIpcClient && m_coreIpcClient->isConnected()) {
    m_coreIpcClient->gameMouseKey(Settings::value(Settings::Gui::GameMouseKey).toString());
    m_coreIpcClient->gameMouseMode(Settings::value(Settings::Gui::GameMouseMode).toInt());
  }
}

void CoreProcess::announceScreen(bool active)
{
  if (m_coreIpcClient && m_coreIpcClient->isConnected())
    m_coreIpcClient->announceScreen(active);
}

void CoreProcess::peerPort(int port)
{
  if (m_coreIpcClient && m_coreIpcClient->isConnected())
    m_coreIpcClient->peerPort(port);
}

void CoreProcess::onCoreIpcMessageReceived(const QString &command, const QString &args)
{
  if (command == "connectionState") {
    const auto metaEnum = QMetaEnum::fromType<ConnectionState>();
    bool ok = false;
    const auto state = static_cast<ConnectionState>(metaEnum.keyToValue(args.toUtf8().constData(), &ok));
    if (!ok) {
      qWarning("core ipc got unknown connection state: %s", args.toUtf8().constData());
      return;
    }
    setConnectionState(state);
  } else if (command == QLatin1String(deskflow::ClipboardProgress::command)) {
    if (const auto sample = deskflow::ClipboardProgress::fromIpc(args))
      Q_EMIT clipboardProgress(*sample);
  } else if (command == "inputLatency") {
    if (const auto sample = deskflow::InputLatency::fromIpc(args))
      Q_EMIT inputLatencyChanged(*sample);
    else
      qWarning("Invalid input latency sample");
  } else if (command == "inputRttUs") {
    // An older background service reports only a TCP snapshot.
    Q_EMIT inputLatencyChanged({deskflow::InputLatency::Source::Tcp, args.toUInt()});
  } else if (command == "peerBind") {
    Q_EMIT peerBind(args);
  } else if (command == "screenOffer") {
    Q_EMIT screenOffer(QByteArray::fromBase64(args.toLatin1(), QByteArray::Base64UrlEncoding));
  } else if (command == "screenRoutes") {
    Q_EMIT screenRoutes(QByteArray::fromBase64(args.toLatin1(), QByteArray::Base64UrlEncoding));
  } else if (command == "peerRoster") {
    Q_EMIT peerRoster(QByteArray::fromBase64(args.toLatin1(), QByteArray::Base64UrlEncoding));
  } else if (command == "gameMouse") {
    Q_EMIT gameMouseChanged(args == "1");
  } else if (command == "inputFocus") {
    Q_EMIT inputFocus(args);
  } else if (command == "connectedClients") {
    const auto clients = args.isEmpty() ? QStringList() : args.split(",");
    Q_EMIT connectedClientsChanged(clients);
  } else if (command == "secureSocket") {
    Q_EMIT secureSocket(true);
    if (args != m_secureSocketVersion) {
      m_secureSocketVersion = args;
      Q_EMIT securityLevelChanged(args);
    }
  } else if (command == "unrecognisedClient") {
    Q_EMIT unrecognisedClient(args);
  } else if (command == "connectionRefused") {
    const auto metaEnum = QMetaEnum::fromType<deskflow::core::ConnectionRefusal>();
    bool ok = false;
    const auto reason =
        static_cast<deskflow::core::ConnectionRefusal>(metaEnum.keyToValue(args.toUtf8().constData(), &ok));
    if (ok) {
      Q_EMIT connectionRefused(reason);
    } else {
      qWarning("core ipc got unknown connection refusal: %s", args.toUtf8().constData());
    }
  } else if (command == "retryIn") {
    Q_EMIT retryIn(args.toInt());
  } else if (command == "peerFingerprint") {
    Q_EMIT peerFingerprint(args);
  } else if (command == "missingKeyboardLayouts") {
    Q_EMIT missingKeyboardLayouts(args);
  } else if (command == "fileTransfer") {
    const auto parts = args.split(QLatin1Char('|'));
    const auto status = parts.value(0);
    if (status == QLatin1String("progress")) {
      // progress|send|name|fileIdx|fileCount|bytesDone|bytesTotal|bps|eta
      const bool sending = parts.value(1) != QLatin1String("recv");
      Q_EMIT fileTransferProgress(
          sending, parts.value(2), parts.value(3).toInt(), parts.value(4).toInt(), parts.value(5).toLongLong(),
          parts.value(6).toLongLong(), parts.value(7).toLongLong(), parts.value(8).toInt()
      );
    } else {
      const auto detail = parts.mid(1).join(QLatin1Char('|'));
      Q_EMIT fileTransferStatus(status, detail);
    }
  } else if (command == "fileReceived") {
    const auto parts = args.split(QLatin1Char('|'));
    Q_EMIT filesReceived(parts.value(0).toInt(), parts.mid(1).join(QLatin1Char('|')));
  }
}

bool CoreProcess::checkSecureSocket(const QString &line)
{
  static const QString tlsCheckString = "network encryption protocol: ";
  const auto index = line.indexOf(tlsCheckString, 0, Qt::CaseInsensitive);
  if (index == -1) {
    return false;
  }

  Q_EMIT secureSocket(true);
  if (const auto ssv = line.mid(index + tlsCheckString.size()); ssv != m_secureSocketVersion) {
    m_secureSocketVersion = ssv;
    Q_EMIT securityLevelChanged(ssv);
  }

  return true;
}

QString CoreProcess::correctedAddress(const QString &address) const
{
  return wrapIpv6(address.simplified());
}

QString CoreProcess::logFilePath() const
{
  if (m_daemonFileTail && Settings::value(Settings::Core::ProcessMode).value<ProcessMode>() == ProcessMode::Service)
    return m_daemonFileTail->filePath();
  return Settings::value(Settings::Log::File).toString();
}

void CoreProcess::setupDaemonLogTail(const QString &logPath)
{
  qDebug() << "daemon log path:" << logPath;

  if (QFileInfo logFile(logPath); !logFile.isFile()) {
    auto file = QFile(logPath);
    if (!file.open(QFile::ReadWrite)) {
      qCritical() << "daemon log path file can not be written:" << logPath;
      return;
    }
    file.write(""); // Create an empty file
  }

  if (m_daemonFileTail) {
    m_daemonFileTail->setWatchedFile(logPath);
  } else {
    m_daemonFileTail = new FileTail(logPath, this);
    connect(m_daemonFileTail, &FileTail::newLine, this, &CoreProcess::handleLogLines);
  }
}

void CoreProcess::clearSettings()
{
  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<ProcessMode>();
  if (processMode == ProcessMode::Desktop) {
    qDebug("no core settings to clear in desktop mode");
    return;
  }

  if (processMode != ProcessMode::Service) {
    qCritical("not clearing core settings, unexpected process mode");
    return;
  }

  qInfo("clearing core settings through daemon");
  m_daemonIpcClient->sendClearSettings();
}

void CoreProcess::retryDaemon()
{
  m_daemonIpcClient->connectToServer();
}

} // namespace deskflow::gui
