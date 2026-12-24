// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "common/Settings.h"
#include "common/UrlConstants.h"
#include "gui/VersionChecker.h"
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QTest>

class VersionCheckerTests : public QObject
{
  Q_OBJECT
  using Package = ReleaseInfo::Package;
  const QString hash = QString(64, 'a');
  const QString msi = "DeskConnect-1.28.7.0-win-x64.msi";
  const QString base = kUrlDownload + "/download/v1.28.7/";

private Q_SLOTS:
  void startupDefaults()
  {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QStandardPaths::setTestModeEnabled(true);
    const auto key = Settings::Gui::AutoUpdateCheck;
    QVERIFY(Settings::defaultValue(key).toBool());
    for (const auto &mode : {"new", "legacy", "off", "on"}) {
      const QString profile(mode);
      const QString path = temp.filePath(profile + ".ini");
      QSettings config(path, QSettings::IniFormat);
      if (profile != "new")
        config.setValue(Settings::Core::ComputerName, "test");
      if (profile == "on" || profile == "off")
        config.setValue(key, profile == "on");
      config.sync();
      Settings::setSettingsFile(path);
      const bool expected = profile == "new" || profile == "on";
      QCOMPARE(Settings::value(key).toBool(), expected);
      Settings::save();
      config.sync();
      QVERIFY(config.contains(key));
      QCOMPARE(config.value(key).toBool(), expected);
    }
  }

  void stableRelease()
  {
    QJsonObject asset{{"name", msi}, {"browser_download_url", base + msi}, {"size", 123}, {"digest", "sha256:" + hash}};
    QJsonObject doc{{"tag_name", "v1.28.7"}, {"draft", false}, {"prerelease", false},
                    {"body", "<!-- generated -->\n修复了连接问题\n**Full Changelog**: https://github.com/a/b"},
                    {"assets", QJsonArray{asset}}};
    auto parse = [&] { return ReleaseInfo::fromGitHub(QJsonDocument(doc).toJson(), Package::WindowsMsi); };
    const auto result = parse();
    QCOMPARE(result.notes, QStringLiteral("修复了连接问题"));
    QCOMPARE(result.sha256.size(), 32);
    QCOMPARE(result.size, 123);
    QVERIFY(result.newerThan("1.28.6.19"));
    QVERIFY(result.newerThan("1.28.7.0-beta.1"));
    QVERIFY(!result.newerThan("1.28.7"));
    QVERIFY(!result.newerThan("1.28.7.0"));
    QVERIFY(!result.newerThan("1.28.7.3"));
    QVERIFY(!result.newerThan("1.28.10"));
    asset["browser_download_url"] = "https://example.org/" + msi;
    doc["assets"] = QJsonArray{asset};
    QVERIFY(parse().sha256.isEmpty());
    asset["browser_download_url"] = base + msi;
    asset["digest"] = "sha256:broken";
    doc["assets"] = QJsonArray{asset};
    QVERIFY(parse().sha256.isEmpty());
    for (const auto &key : {"draft", "prerelease"}) {
      doc[key] = true;
      QVERIFY(parse().version.isEmpty());
      doc[key] = false;
    }
    for (const auto &tag : {"", "v1", "v1.28.7-beta", "v1.29.0/other", "v1.28.8-bluetooth.2"}) {
      doc["tag_name"] = tag;
      QVERIFY(parse().version.isEmpty());
    }
  }

  void rateLimitFallback()
  {
    const QUrl url(base + "SHA256SUMS.txt");
    const auto sums = (hash + "  deskconnect_1.28.7_amd64.deb\n" + hash + "  " + msi + "\n" + hash +
                       "  DeskConnect-1.28.7-linux-x86_64.AppImage\n").toUtf8();
    for (auto platform : {Package::Debian, Package::AppImage, Package::WindowsMsi}) {
      auto info = ReleaseInfo::fromChecksums(url, sums, platform);
      QCOMPARE(info.version, "1.28.7");
      QCOMPARE(info.sha256.size(), 32);
      QCOMPARE(info.downloadUrl().toString(), base + info.fileName);
    }
    QVERIFY(ReleaseInfo::fromChecksums(url, sums, Package::Unsupported).sha256.isEmpty());
    QVERIFY(ReleaseInfo::fromChecksums(QUrl("https://example.org/v1.28.7/SHA256SUMS.txt"), sums, Package::Debian).version.isEmpty());
    QVERIFY(ReleaseInfo::fromChecksums(url, "invalid", Package::Debian).version.isEmpty());
  }

  void manualLiveCheck()
  {
    if (!qEnvironmentVariableIsSet("DC_TEST_LIVE_UPDATE"))
      QSKIP("Set DC_TEST_LIVE_UPDATE to test the public GitHub endpoint");
    QWidget parent;
    VersionChecker checker;
    QSignalSpy spy(&checker, &VersionChecker::checkFinished);
    checker.checkLatest(&parent);
    QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 40000);
    for (auto *label : parent.findChildren<QLabel *>()) {
      qInfo() << label->text();
      if (label->text().contains("正式版") && label->text().contains("v1."))
        return;
    }
    QFAIL("No stable version in the manual check dialog");
  }
};

QTEST_MAIN(VersionCheckerTests)
#include "VersionCheckerTests.moc"
