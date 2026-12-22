/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LoggerTests.h"
#include "common/Settings.h"

#include "gui/Logger.h"
#include "gui/widgets/LogDock.h"
#include "gui/widgets/LogWidget.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

using namespace deskflow::gui;

void LoggerTests::initTestCase()
{
  QDir dir;
  QVERIFY(dir.mkpath(m_settingsPath));

  QFile oldSettings(m_settingsFile);
  if (oldSettings.exists())
    oldSettings.remove();

  Settings::setSettingsFile(m_settingsFile);
  Settings::setStateFile(m_stateFile);
}

void LoggerTests::newLine()
{
  QSignalSpy spy(Logger::instance(), &Logger::newLine);
  QVERIFY(spy.isValid());

  Settings::setValue(Settings::Log::GuiDebug, true);
  Logger::instance()->handleMessage(QtDebugMsg, "stub", "test");

  QCOMPARE(spy.count(), 1);
  QVERIFY(qvariant_cast<QString>(spy.takeFirst().at(0)).contains("test"));
  Settings::setValue(Settings::Log::GuiDebug, false);
}

void LoggerTests::noNewLine()
{
  bool newLineEmitted = false;

  QSignalSpy spy(Logger::instance(), &Logger::newLine);
  QVERIFY(spy.isValid());

  Settings::setValue(Settings::Log::GuiDebug, false);
  Logger::instance()->handleMessage(QtDebugMsg, "stub", "test");
  QCOMPARE(spy.count(), 0);
  QVERIFY(!newLineEmitted);
}

void LoggerTests::openLogFolder()
{
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto folder = temp.filePath(QStringLiteral("日志 #1"));
  QVERIFY(QDir().mkpath(folder));
  QSignalSpy spy(this, &LoggerTests::folderOpened);
  QDesktopServices::setUrlHandler("file", this, "folderOpened");
  LogDock::openLogFolder(nullptr, folder + "/not-created.log");
  LogDock::openLogFolder(nullptr, folder);
  QDesktopServices::unsetUrlHandler("file");
  QCOMPARE(spy.count(), 2);
  for (const auto &args : spy)
    QCOMPARE(args.first().toUrl().toLocalFile(), folder);
}

void LoggerTests::saveLogAs()
{
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  QFile source(temp.filePath("source.log"));
  QVERIFY(source.open(QIODevice::WriteOnly));
  const QByteArray bytes = QByteArray(600000, 'x') + "\r\n末尾";
  QCOMPARE(source.write(bytes), bytes.size());
  source.close();
  QFile copy(temp.filePath("日志 副本.log"));
  QVERIFY(LogDock::exportLog(source.fileName(), copy.fileName(), true, {}).isEmpty());
  QVERIFY(copy.open(QIODevice::ReadOnly));
  QCOMPARE(copy.readAll(), bytes);
  copy.close();
  LogWidget widget;
  widget.appendLine("尚未显示");
  const auto panel = widget.snapshot().toUtf8();
  QCOMPARE(panel, QByteArray("尚未显示"));
  QVERIFY(!LogDock::exportLog(source.fileName(), source.fileName(), false, panel).isEmpty());
  QVERIFY(LogDock::exportLog(source.fileName(), copy.fileName(), false, panel).isEmpty());
  QVERIFY(copy.open(QIODevice::ReadOnly));
  QCOMPARE(copy.readAll(), panel);
  QVERIFY(source.open(QIODevice::ReadOnly));
  QCOMPARE(source.readAll(), bytes);
}

QTEST_MAIN(LoggerTests)
