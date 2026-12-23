// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "gui/core/CoreProcess.h"
#include <QApplication>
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
