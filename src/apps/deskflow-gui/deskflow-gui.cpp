/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/Constants.h"
#include "common/ExitCodes.h"
#include "common/I18N.h"
#include "common/PlatformInfo.h"
#include "common/UrlConstants.h"
#include "common/VersionInfo.h"
#include "gui/Diagnostic.h"
#include "gui/MainWindow.h"
#include "gui/Messages.h"
#include "gui/StyleUtils.h"
#include "gui/WindowsShellContextMenu.h"
#include "common/Settings.h"

#ifdef Q_OS_LINUX
#include "gui/core/LinuxLoginSession.h"
#include <cstring>
#include <QTextStream>
#endif

#if defined(Q_OS_WIN)
#include "gui/core/DirectEthernetAddress.h"
#include "gui/core/NetworkMonitor.h"
#include <charconv>
#include <cstring>
#include <system_error>
#endif

#include <QApplication>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QNetworkInterface>
#include <QLocalSocket>
#include <QMessageBox>
#include <QSharedMemory>
#include <QTimer>
#ifdef Q_OS_WIN
#include <QDir>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#endif

#if defined(Q_OS_MACOS)
#include <Carbon/Carbon.h>
#include <cstdlib>
#endif

#if defined(Q_OS_UNIX) && defined(QT_DEBUG)
#include <QLoggingCategory>
#endif

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
#include "platform/XDGPortalRegistry.h"
#endif

using namespace deskflow::gui;

#if defined(Q_OS_MACOS)
bool checkMacAssistiveDevices();
#endif

const static auto kHeader = QStringLiteral("%1: %2\n").arg(kAppName, kDisplayVersion);

int main(int argc, char *argv[])
{
#ifdef Q_OS_LINUX
  // A fixed-purpose privileged helper, before GUI and single-instance setup.
  if (argc >= 2 && std::strcmp(argv[1], "--deskconnect-default-xorg") == 0) {
    QCoreApplication helperApp(argc, argv);
    if (argc != 2)
      return s_exitArgs;
    QString error;
    if (!configureDefaultXorg(error)) {
      QTextStream(stderr) << error << Qt::endl;
      return s_exitFailed;
    }
    return s_exitSuccess;
  }
#endif
#if defined(Q_OS_WIN)
  // Short-lived elevated child. Handle this before QApplication, the single-
  // instance check and all GUI initialization; it must never open a window.
  if (argc >= 2 && std::strcmp(argv[1], "--deskconnect-add-direct-ethernet-address") == 0) {
    QCoreApplication helperApp(argc, argv);
    if (argc != 4)
      return s_exitArgs;
    int interfaceIndex = 0;
    const auto *begin = argv[2];
    const auto *end = begin + std::strlen(begin);
    const auto [next, error] = std::from_chars(begin, end, interfaceIndex);
    if (error != std::errc{} || next != end || interfaceIndex <= 0)
      return s_exitArgs;
    if (std::strcmp(argv[3], "server") != 0 && std::strcmp(argv[3], "client") != 0)
      return s_exitArgs;
    if (QNetworkInterface::interfaceFromIndex(interfaceIndex).name() != NetworkMonitor::ethernetInterfaceName())
      return s_exitArgs;
    return addWindowsDirectAddress(interfaceIndex, std::strcmp(argv[3], "server") == 0);
  }
#endif
#if defined(Q_OS_UNIX) && defined(QT_DEBUG)
  // Fixes Fedora bug where qDebug() messages aren't printed.
  QLoggingCategory::setFilterRules(QStringLiteral("*.debug=true\nqt.*=false"));
#endif

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
  if (QT_VERSION < QT_VERSION_CHECK(6, 10, 0))
    deskflow::platform::setAppId();
#endif

  QCoreApplication::setApplicationName(kAppName);
  QCoreApplication::setOrganizationName(kAppName);
  QCoreApplication::setApplicationVersion(kVersion);
  QCoreApplication::setOrganizationDomain(kOrgDomain); // used in prefix, can't be a url
  QGuiApplication::setDesktopFileName(kRevFqdnName);

  QApplication app(argc, argv);

  // Ensure the I18N object is made before strings
  QTextStream(stdout) << "initial language: " << I18N::currentLanguage() << '\n';

  // Add Command Line Options
  auto helpOption = QCommandLineOption({"h", "help"}, "Display Help on the command line");
  auto versionOption = QCommandLineOption({"v", "version"}, "Display version information");
  auto resetOption = QCommandLineOption("reset", "Reset all settings");
  auto sendFileOption = QCommandLineOption(
      QStringLiteral("send-file"), QStringLiteral("Send a file via the running DeskConnect instance"),
      QStringLiteral("path")
  );

  QCommandLineParser parser;
  parser.setSingleDashWordOptionMode(QCommandLineParser::ParseAsLongOptions);
  parser.addOption(helpOption);
  parser.addOption(versionOption);
  parser.addOption(resetOption);
  parser.addOption(sendFileOption);
#ifdef Q_OS_LINUX
  parser.addOption(QCommandLineOption("snip", "Select and annotate a screenshot"));
  parser.addOption(QCommandLineOption("pin-image", "Pin the clipboard image"));
#endif
  parser.parse(QCoreApplication::arguments());

  if (!parser.errorText().isEmpty()) {
    qCritical().noquote() << parser.errorText() << "\nUse --help for more information.";
    return s_exitArgs;
  }

  if (parser.isSet(helpOption)) {
    QTextStream(stdout) << kHeader << QStringLiteral("  %1\n\n").arg(kAppDescription)
                        << parser.helpText().replace(QApplication::applicationFilePath(), kAppId);
    return s_exitSuccess;
  }

  if (parser.isSet(versionOption)) {
    QTextStream(stdout) << kHeader << kCopyright << Qt::endl;
    return s_exitSuccess;
  }

  const QStringList sendFilePaths = parser.values(sendFileOption);

  const auto shmId = QStringLiteral("%1-gui").arg(kAppFileId);
  // Create a shared memory segment with a unique key
  // This is to prevent a new instance from running if one is already running
  QSharedMemory sharedMemory(shmId);

  // Attempt to attach first and detach in order to clean up stale shm chunks
  // This can happen if the previous instance was killed or crashed
  if (sharedMemory.attach())
    sharedMemory.detach();

#ifdef Q_OS_WIN
  else if (app.arguments().size() == 1 && !IsUserAnAdmin() && Settings::value("startup/runAsAdmin").toBool()) {
    // Only relaunch a normal interactive startup. Never forward shell arguments.
    const auto exe = QDir::toNativeSeparators(app.applicationFilePath()).toStdWString();
    const auto dir = QDir::toNativeSeparators(app.applicationDirPath()).toStdWString();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpDirectory = dir.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&info))
      return s_exitSuccess;
    qWarning() << "Administrator startup declined or failed, continuing normally:" << GetLastError();
    app.setProperty("adminStartupDeclined", true);
  }
#endif

  // If we can create 1 byte of SHM we are the only instance
  if (!sharedMemory.create(1)) {
    // Talk to the running instance (raise window and/or send files)
    QLocalSocket socket;
    socket.connectToServer(shmId, QLocalSocket::ReadWrite);
    if (!socket.waitForConnected(2000)) {
      QMessageBox::information(nullptr, kAppName, QObject::tr("%1 is already running").arg(kAppName));
      return s_exitDuplicate;
    }
#ifdef Q_OS_LINUX
    if (parser.isSet("snip") || parser.isSet("pin-image")) {
      socket.write(parser.isSet("snip") ? "SNIP\n" : "PIN_IMAGE\n");
      socket.waitForBytesWritten(2000);
      socket.disconnectFromServer();
      return 0;
    }
#endif
    if (sendFilePaths.isEmpty()) {
      socket.write("SHOW\n");
    } else {
      for (const auto &path : sendFilePaths) {
        socket.write(QByteArray("SENDFILE|") + path.toUtf8() + '\n');
      }
    }
    socket.flush();
    socket.waitForBytesWritten(2000);
    socket.disconnectFromServer();
    return s_exitDuplicate;
  }

  if (!deskflow::platform::isMac() && qEnvironmentVariable("XDG_CURRENT_DESKTOP") != QLatin1String("KDE")) {
    QApplication::setStyle("fusion");
  }

  applyAppTheme();

  qInstallMessageHandler(deskflow::gui::messages::messageHandler);
  qInfo("%s v%s", kAppName, kDisplayVersion);

#if defined(Q_OS_MACOS)

  if (app.applicationDirPath().startsWith("/Volumes/")) {
    QString msgBody = QStringLiteral(
        "Please drag %1 to the Applications folder, "
        "and open it from there."
    );
    QMessageBox::information(nullptr, kAppName, msgBody.arg(kAppName));
    return 1;
  }

  if (!checkMacAssistiveDevices()) {
    return 1;
  }
#endif

  // --no-reset
  if (parser.isSet(resetOption)) {
    diagnostic::clearSettings(false);
  }

  // Keep Explorer menu command path up to date when enabled.
  if (WindowsShellContextMenu::isSupported() && Settings::value(Settings::Gui::ShellSendMenu).toBool()) {
    WindowsShellContextMenu::setEnabled(true);
  }

  MainWindow mainWindow;
  applyAppTheme();
  mainWindow.open();
#ifdef Q_OS_LINUX
  if (parser.isSet("snip") || parser.isSet("pin-image")) {
    QTimer::singleShot(400, &mainWindow, [&mainWindow, pin = !parser.isSet("snip")] {
      Q_EMIT mainWindow.captureRequested(pin);
    });
  }
#endif

  if (!sendFilePaths.isEmpty()) {
    QTimer::singleShot(400, &mainWindow, [&mainWindow, sendFilePaths]() { mainWindow.sendFilesFromPaths(sendFilePaths); });
  }

  return QApplication::exec();
}

#if defined(Q_OS_MACOS)
bool checkMacAssistiveDevices()
{
  // new in mavericks, applications are trusted individually
  // with use of the accessibility api. this call will show a
  // prompt which can show the security/privacy/accessibility
  // tab, with a list of allowed applications. deskflow should
  // show up there automatically, but will be unchecked.

  if (AXIsProcessTrusted()) {
    return true;
  }

  const void *keys[] = {kAXTrustedCheckOptionPrompt};
  const void *trueValue[] = {kCFBooleanTrue};
  CFDictionaryRef options = CFDictionaryCreate(nullptr, keys, trueValue, 1, nullptr, nullptr);

  bool result = AXIsProcessTrustedWithOptions(options);
  CFRelease(options);
  return result;
}
#endif
