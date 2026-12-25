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
    auto *peak = bar.findChild<QLabel *>("inputPeak");
    auto *wait = bar.findChild<QLabel *>("inputWait");
    QVERIFY(label && label->isHidden());
    QVERIFY(peak && peak->isHidden());
    QVERIFY(wait && wait->isHidden());
    auto sample = [&](const QString &us, const QString &value, const QString &color) {
      core.onCoreIpcMessageReceived("inputRttUs", us);
      QCOMPARE(label->text(), value == "--" ? QString("键鼠 P95 --") : QString("TCP 往返 ") + value);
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
    QVERIFY(peak->isHidden());
    // High instantaneous jitter, dispatch and timer lag must not recolor P95.
    core.onCoreIpcMessageReceived("inputLatency", "1,10000,50000,85000,28000,105000,159000,27000");
    QCOMPARE(label->text(), QString("键鼠 P95 50 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#65e4a2");
    QVERIFY(!peak->isHidden());
    QCOMPARE(peak->text(), QString("峰值 85 ms"));
    QCOMPARE(peak->property("latencyColor").toString(), "#ffd36a");
    QVERIFY(label->toolTip().contains("当前往返 10 ms"));
    QVERIFY(label->toolTip().contains("平均 27 ms"));
    QVERIFY(label->toolTip().contains("抖动 28 ms"));
    QCOMPARE(peak->toolTip(), label->toolTip());
    core.onCoreIpcMessageReceived("inputLatency", "1,101000,100000,100001,0,0,0");
    QCOMPARE(label->text(), QString("键鼠 P95 100 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#ffd36a");
    QCOMPARE(peak->property("latencyColor").toString(), "#ff8585");
    QVERIFY(!label->toolTip().contains("平均"));
    core.onCoreIpcMessageReceived("inputLatency", "2,150555,12000,12000,0,0,0");
    QCOMPARE(label->text(), QString("键鼠 P95 12 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#65e4a2");
    QCOMPARE(peak->property("latencyColor").toString(), "#65e4a2");
    QVERIFY(!wait->isHidden());
    QCOMPARE(wait->text(), QString("等待 ≥150 ms"));
    QCOMPARE(wait->property("latencyColor").toString(), "#ff8585");
    core.onCoreIpcMessageReceived("inputLatency", "2,5300000,0,0,0,0,0");
    QCOMPARE(label->text(), QString("键鼠 P95 --"));
    QVERIFY(peak->isHidden());
    core.onCoreIpcMessageReceived("inputLatency", "0,6000,41000,140000,24000,0,0");
    QVERIFY(wait->isHidden());
    QCOMPARE(label->text(), QString("TCP P95 41 ms"));
    QCOMPARE(label->property("latencyColor").toString(), "#65e4a2");
    QCOMPARE(peak->property("latencyColor").toString(), "#ff8585");
    QTRY_VERIFY_WITH_TIMEOUT(label->text().endsWith("--"), 5000);
    QVERIFY(peak->isHidden());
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
