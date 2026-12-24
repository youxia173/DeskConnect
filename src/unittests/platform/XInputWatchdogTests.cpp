// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "arch/Arch.h"
#include "base/EventQueue.h"
#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/unix/AppUtilUnix.h"
#include "deskflow/Clipboard.h"
#include "platform/XInputWatchdog.h"
#include <QtEndian>
#include <QCoreApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include "platform/XWindowsScreen.h"

namespace {
constexpr int testTimeoutMs = 6000;
constexpr auto margin = std::chrono::milliseconds(700);

//! Exercise the real capture path exclusively on the test's private X server.
//! @param[in] stall Simulate a blocked switch when true, otherwise exercise idle input.
//! @return Success for a healthy run. The watchdog must terminate the stalled run.
int runCapture(bool stall)
{
  Arch arch;
  arch.init();
  Log log;
  QTemporaryDir temp;
  if (!temp.isValid() || !qEnvironmentVariableIsSet("DC_TEST_PRIVATE_DISPLAY"))
    return s_exitFailed;
  Settings::setSettingsFile(temp.filePath("settings.ini"));
  Settings::setStateFile(temp.filePath("state.ini"));
  EventQueue events;
  AppUtilUnix util(&events);
  XWindowsScreen screen(qgetenv("DC_TEST_PRIVATE_DISPLAY").constData(), true, &events);
  screen.enable();
  if (!screen.canLeave())
    return s_exitFailed;
  if (stall) {
    std::this_thread::sleep_for(XInputWatchdog::timeout + margin);
    return s_exitFailed;
  }
  screen.updateKeyMap();
  screen.updateKeyState();
  screen.leave();

  // Synthetic 32-bit DIB matching the 9,576,052-byte incident on the wire.
  constexpr int header = 40, width = 2100, height = 1140, bitsPerPixel = 32;
  std::string dib(header + width * height * (bitsPerPixel / 8), '\0');
  qToLittleEndian<quint32>(header, dib.data());
  qToLittleEndian<quint32>(width, dib.data() + 4);
  qToLittleEndian<quint32>(height, dib.data() + 8);
  qToLittleEndian<quint16>(1, dib.data() + 12);
  qToLittleEndian<quint16>(bitsPerPixel, dib.data() + 14);
  Clipboard image, restored;
  image.open(0);
  image.empty();
  image.add(IClipboard::Format::Bitmap, dib);
  image.close();
  if (!screen.setClipboard(kClipboardClipboard, &image) || !screen.getClipboard(kClipboardClipboard, &restored) ||
      restored.marshall() != image.marshall())
    return s_exitFailed;
  const auto wait = std::chrono::duration<double>(XInputWatchdog::timeout + margin).count();
  auto *timer = events.newOneShotTimer(wait, nullptr);
  events.addHandler(EventTypes::Timer, timer, [&](const auto &) { events.addEvent(Event(EventTypes::Quit)); });
  events.loop();
  screen.enter();
  std::this_thread::sleep_for(XInputWatchdog::timeout + margin);
  screen.disable();
  return s_exitSuccess;
}
} // namespace

class XInputWatchdogTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  //! Confirm an idle healthy loop and a disarmed watchdog survive the deadline.
  void renewAndDisarm()
  {
    XInputWatchdog guard;
    const auto end = std::chrono::steady_clock::now() + XInputWatchdog::timeout + margin;
    while (std::chrono::steady_clock::now() < end) {
      guard.arm();
      std::this_thread::sleep_for(XInputWatchdog::heartbeat);
    }
    guard.disarm();
    std::this_thread::sleep_for(XInputWatchdog::timeout + margin);
  }

  //! Ensure the independent timeout fires even with no event dispatch.
  void stalledLoop()
  {
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {"--stall"});
    QVERIFY(child.waitForFinished(testTimeoutMs));
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QCOMPARE(child.exitCode(), s_exitInputStall);
  }

  //! Verify both device grabs before and after timeout using a second X client.
  void privateDisplayRecovery()
  {
    const auto xvfb = QStandardPaths::findExecutable("Xvfb");
    if (xvfb.isEmpty())
      QSKIP("Install Xvfb for the isolated X11 grab test");
    QProcess display;
    display.start(xvfb, {"-displayfd", "1", "-noreset", "-nolisten", "tcp", "-screen", "0", "800x600x24"});
    QVERIFY(display.waitForReadyRead(testTimeoutMs));
    bool ok = false;
    const int number = display.readLine().trimmed().toInt(&ok);
    QVERIFY(ok);
    const auto name = QByteArray(":") + QByteArray::number(number);
    std::unique_ptr<Display, decltype(&XCloseDisplay)> probe(XOpenDisplay(name.constData()), XCloseDisplay);
    QVERIFY(probe);
    auto *d = probe.get();
    auto keyboard = [d] { return XGrabKeyboard(d, DefaultRootWindow(d), False, GrabModeAsync, GrabModeAsync, CurrentTime); };
    auto pointer = [d] {
      return XGrabPointer(d, DefaultRootWindow(d), False, 0, GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    };
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("DC_TEST_PRIVATE_DISPLAY", name);
    env.insert("DISPLAY", name);
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    child.start(QCoreApplication::applicationFilePath(), {"--grab-stall"});
    QVERIFY(child.waitForStarted());
    auto captured = [&] {
      const int key = keyboard();
      const int mouse = pointer();
      XUngrabKeyboard(d, CurrentTime);
      XUngrabPointer(d, CurrentTime);
      XSync(d, False);
      return key == AlreadyGrabbed && mouse == AlreadyGrabbed;
    };
    QTRY_VERIFY_WITH_TIMEOUT(captured(), 2000);
    QVERIFY(child.waitForFinished(testTimeoutMs));
    QCOMPARE(child.exitCode(), s_exitInputStall);
    QCOMPARE(keyboard(), GrabSuccess);
    QCOMPARE(pointer(), GrabSuccess);
    XUngrabKeyboard(d, CurrentTime);
    XUngrabPointer(d, CurrentTime);
    XSync(d, False);
    child.start(QCoreApplication::applicationFilePath(), {"--grab-idle"});
    QVERIFY(child.waitForFinished(2 * testTimeoutMs));
    QCOMPARE(child.exitCode(), s_exitSuccess);
    probe.reset();
    display.terminate();
    QVERIFY(display.waitForFinished(testTimeoutMs));
  }
};

//! Dispatch a child scenario or the watchdog suite.
//! @param[in] argc Argument count.
//! @param[in] argv Test arguments.
//! @return Test result or watchdog exit status.
int main(int argc, char **argv)
{
  QCoreApplication app(argc, argv);
  const auto mode = app.arguments().value(1);
  if (mode == "--stall") {
    XInputWatchdog guard;
    guard.arm();
    std::this_thread::sleep_for(XInputWatchdog::timeout + margin);
    return s_exitFailed;
  }
  if (mode == "--grab-stall" || mode == "--grab-idle")
    return runCapture(mode == "--grab-stall");
  XInputWatchdogTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "XInputWatchdogTests.moc"
