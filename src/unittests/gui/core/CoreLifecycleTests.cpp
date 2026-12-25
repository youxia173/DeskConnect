// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "gui/core/CoreProcess.h"
#include "common/ExitCodes.h"
#include "gui/widgets/StatusBar.h"
#include <QApplication>
#include <QLabel>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace deskflow::gui {
class CoreLifecycleTests : public QObject
{
  Q_OBJECT
  QTemporaryDir temp;
  using State = deskflow::core::ProcessState;

private Q_SLOTS:
  void initTestCase()
  {
    QVERIFY(temp.isValid());
    Settings::setSettingsFile(temp.filePath("settings.ini"));
  }

  //! Recover a failed capture without overriding an explicit stop.
  void inputWatchdogRestart()
  {
    ServerConfig config;
    CoreProcess core(config);
    core.setProcessState(State::Started);
    core.onProcessFinished(s_exitInputStall, QProcess::NormalExit);
    QCOMPARE(core.processState(), State::RetryPending);
    QVERIFY(core.m_retryTimer.isActive());
    core.setProcessState(State::Stopping);
    core.onProcessFinished(s_exitInputStall, QProcess::NormalExit);
    QCOMPARE(core.processState(), State::Stopped);
    QVERIFY(!core.m_retryTimer.isActive());
  }

  void inputLatency()
  {
    ServerConfig config;
    CoreProcess core(config);
    StatusBar bar;
    connect(&core, &CoreProcess::inputLatencyChanged, &bar, &StatusBar::setInputLatency);
    auto *label = bar.findChild<QLabel *>("inputLatency");
    QVERIFY(label && label->isHidden());
    auto sample = [&](const QString &us, const QString &value, const QString &color) {
      core.onCoreIpcMessageReceived("inputRttUs", us);
      QCOMPARE(label->text(), value == "--" ? QString("键鼠往返 --") : QString("TCP 往返 ") + value);
      QCOMPARE(label->property("latencyColor").toString(), color);
    };
    bar.setStatus(ConnectionState::Connected, State::Started, false);
    QVERIFY(!label->isHidden());
    QVERIFY(label->text().endsWith("--"));
    sample("480", "<1 ms", "#65e4a2");
    sample("50000", "50 ms", "#65e4a2");
    sample("50001", "51 ms", "#ffd36a");
    sample("100000", "100 ms", "#ffd36a");
    sample("100001", "101 ms", "#ff8585");
    sample("invalid", "--", "#c2c9d4");
    sample("6200", "7 ms", "#65e4a2");
    core.onCoreIpcMessageReceived("inputLatency", "1,12000,104000,154000,28000,6400,3200");
    QCOMPARE(label->text(), QString("键鼠往返 12 ms · 峰值 154 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#ff8585");
    QVERIFY(label->toolTip().contains("P95 104 ms"));
    QVERIFY(label->toolTip().contains("抖动 28 ms"));
    core.onCoreIpcMessageReceived("inputLatency", "2,150555,12000,12000,0,0,0");
    QVERIFY(label->text().startsWith("键鼠等待 ≥150 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#ff8585");
    core.onCoreIpcMessageReceived("inputLatency", "0,6000,41000,44000,24000,0,0");
    QCOMPARE(label->text(), QString("TCP 往返 6 ms · 峰值 44 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#ffd36a");
    core.onCoreIpcMessageReceived("inputLatency", "1,6000,8000,9000,1000,105000,0");
    QCOMPARE(label->property("latencyColor").toString(), "#ff8585");
    core.onCoreIpcMessageReceived("inputLatency", "1,6000,8000,9000,1000,0,0");
    QCOMPARE(label->property("latencyColor").toString(), "#65e4a2");
    QTRY_VERIFY_WITH_TIMEOUT(label->text().endsWith("--"), 5000);
    sample("2000", "2 ms", "#65e4a2");
    bar.setStatus(ConnectionState::Disconnected, State::Started, false);
    QVERIFY(label->isHidden());
    core.onCoreIpcMessageReceived("inputRttUs", "89000");
    bar.setStatus(ConnectionState::Connected, State::Started, false);
    QVERIFY(label->text().endsWith("--"));
    bar.setStatus(ConnectionState::Connected, State::Started, true);
    QVERIFY(label->isHidden());
    Settings::setValue(Settings::Bluetooth::Enabled, true);
    bar.setStatus(ConnectionState::Connected, State::Started, false);
    QVERIFY(label->isHidden());
    Settings::setValue(Settings::Bluetooth::Enabled, false);
  }

  void coalesceRestarts()
  {
    ServerConfig config;
    CoreProcess core(config);
    core.setMode(Settings::CoreMode::Client);
    core.m_appPath = temp.filePath("missing-core");
    QSignalSpy errors(&core, &CoreProcess::error);
    core.setProcessState(State::Stopping);
    core.restart();
    core.restart();
    core.start(Settings::ProcessMode::Desktop);
    QCOMPARE(errors.count(), 0);
    core.setProcessState(State::Stopped);
    QTRY_COMPARE(errors.count(), 1);
    QCoreApplication::processEvents();
    QCOMPARE(errors.count(), 1);
  }

  void cancelPendingStart()
  {
    ServerConfig config;
    CoreProcess core(config);
    core.setProcessState(State::Stopping);
    core.start();
    QVERIFY(core.m_startAfterStop);
    core.setProcessState(State::Stopped);
    core.stop(Settings::ProcessMode::Desktop);
    QVERIFY(!core.m_startAfterStop);
    core.setProcessState(State::RetryPending);
    core.stop(Settings::ProcessMode::Desktop);
    QCOMPARE(core.processState(), State::Stopped);
  }

  void stopUnresponsiveChild()
  {
    ServerConfig config;
    CoreProcess core(config);
    core.m_process = new QProcess(&core);
    auto *child = core.m_process;
    connect(child, &QProcess::finished, &core, &CoreProcess::onProcessFinished);
    child->start(QCoreApplication::applicationFilePath(), {"--sleep"});
    QVERIFY(child->waitForStarted());
    core.setProcessState(State::Started);
    core.start();
    QCOMPARE(core.processState(), State::Started);
    core.stop(Settings::ProcessMode::Desktop);
    QTRY_COMPARE_WITH_TIMEOUT(core.processState(), State::Stopped, 9000);
    QCOMPARE(child->state(), QProcess::NotRunning);
  }
};
} // namespace deskflow::gui

int main(int argc, char **argv)
{
  if (argc == 2 && QByteArray(argv[1]) == "--sleep") {
    QThread::sleep(15);
    return 0;
  }
  QApplication app(argc, argv);
  deskflow::gui::CoreLifecycleTests tests;
  return QTest::qExec(&tests, argc, argv);
}
#include "CoreLifecycleTests.moc"
