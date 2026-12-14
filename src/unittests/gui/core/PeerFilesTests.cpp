// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "gui/peer/PeerFiles.h"
#include "net/SecureUtils.h"
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QSignalSpy>
#include <QTest>

class PeerFilesTests : public QObject
{
  Q_OBJECT
  QTemporaryDir dir;
  PeerFiles a, b;
  QHostAddress ip;
  QJsonObject alice, bob;
  QString path, destination;
  QByteArray contents;
  QJsonObject endpoint(PeerFiles &service, const QString &name)
  {
    const auto pem = dir.filePath(name + ".pem");
    deskflow::generatePemSelfSignedCert(pem);
    const auto port = service.start(ip, pem, dir.filePath(name), 4 << 20, 2 << 20);
    auto pin = QSslCertificate::fromPath(pem).first().digest(QCryptographicHash::Sha256).toHex();
    return {
        {"name", name},
        {"session", name + "-connection"},
        {"ip", ip.toString()},
        {"port", port},
        {"pin", QString::fromLatin1(pin)}
    };
  }
  QByteArray roster(const QJsonObject &self, const QJsonArray &entries)
  {
    return QJsonDocument(QJsonObject{{"v", 1}, {"self", self["session"]}, {"peers", entries}}).toJson();
  }
private Q_SLOTS:
  void initTestCase()
  {
    for (const auto &addr : QNetworkInterface::allAddresses())
      if (addr.protocol() == QAbstractSocket::IPv4Protocol && addr.isPrivateUse() && !addr.isLoopback()) {
        ip = addr;
        break;
      }
    if (ip.isNull())
      QSKIP("Needs a private IPv4 interface; no wildcard or loopback bypass");
    QVERIFY(dir.isValid());
    alice = endpoint(a, "Atlas");
    bob = endpoint(b, "ThinkPad");
    QVERIFY(a.isListening());
    QVERIFY(b.isListening());
    path = dir.filePath("sample.bin");
    destination = dir.filePath("ThinkPad");
    contents = QByteArray(1024 * 1024, 'x');
    contents[0] = '\0';
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(contents), contents.size());
  }
  void init()
  {
    a.updateRoster(roster(alice, {alice, bob}));
    b.updateRoster(roster(bob, {alice, bob}));
    QCOMPARE(a.recipients(), QStringList{"ThinkPad"});
  }
  void transfer_data()
  {
    QTest::addColumn<QString>("action");
    for (const auto *name : {"accept", "reject", "cancel", "disconnect"})
      QTest::newRow(name) << QString(name);
  }
  void transfer()
  {
    QFETCH(QString, action);
    const auto before = QDir(destination).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QSignalSpy invited(&b, &PeerFiles::invitation), sent(&a, &PeerFiles::finished), received(&b, &PeerFiles::finished);
    a.send("ThinkPad", bob["session"].toString(), {path});
    QTRY_COMPARE_WITH_TIMEOUT(invited.size(), 1, 5000);
    QCOMPARE(invited[0][1].toString(), "Atlas");
    QCOMPARE(invited[0][2].toStringList(), QStringList{"sample.bin"});
    QCOMPARE(QDir(destination).entryList(QDir::Dirs | QDir::NoDotAndDotDot), before);
    b.respond(invited[0][0].toString(), action != "reject");
    if (action == "cancel" || action == "disconnect") {
      QTRY_VERIFY_WITH_TIMEOUT(
          QDir(destination).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() > before.size(), 2000
      );
      auto stagedBytes = [&] {
        auto entries = QDir(destination).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &old : before)
          entries.removeAll(old);
        return entries.isEmpty() ? qint64(0) : QFileInfo(destination + "/" + entries.first() + "/sample.bin").size();
      };
      QTRY_VERIFY_WITH_TIMEOUT(stagedBytes() > 0 && stagedBytes() < contents.size(), 2000);
      if (action == "cancel")
        a.cancel();
      else
        b.updateRoster(roster(bob, {bob}));
    }
    QTRY_COMPARE_WITH_TIMEOUT(sent.size(), 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(received.size(), 1, 5000);
    QCOMPARE(sent[0][0].toBool(), action == "accept");
    QCOMPARE(received[0][0].toBool(), action == "accept");
    auto after = QDir(destination).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    if (action == "accept") {
      for (const auto &name : before)
        after.removeAll(name);
      QCOMPARE(after.size(), 1);
      QFile file(destination + "/" + after.first() + "/sample.bin");
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), contents);
    } else
      QCOMPARE(before, after);
  }
  void noCapabilityOrStaleSelection()
  {
    a.updateRoster(roster(alice, {alice}));
    QVERIFY(a.recipients().isEmpty());
    QSignalSpy invited(&b, &PeerFiles::invitation);
    a.send("ThinkPad", "outdated", {path});
    QVERIFY(!a.busy());
    QCOMPARE(invited.size(), 0);
  }
  void unreachable()
  {
    const auto before = QDir(destination).entryList();
    QTcpServer closed;
    QVERIFY(closed.listen(ip));
    auto listed = bob;
    listed["port"] = closed.serverPort();
    closed.close();
    a.updateRoster(roster(alice, {alice, listed}));
    QCOMPARE(a.recipients(), QStringList{"ThinkPad"});
    QSignalSpy sent(&a, &PeerFiles::finished), invited(&b, &PeerFiles::invitation);
    a.send("ThinkPad", bob["session"].toString(), {path});
    QTRY_COMPARE_WITH_TIMEOUT(sent.size(), 1, 5000);
    QVERIFY(!sent[0][0].toBool());
    QVERIFY(sent[0][1].toString().contains("直传不可用"));
    QCOMPARE(invited.size(), 0);
    QCOMPARE(QDir(destination).entryList(), before);
  }
  void reconnectedWithSameName()
  {
    auto reconnected = bob;
    reconnected["session"] = "new-registration";
    a.updateRoster(roster(alice, {alice, reconnected}));
    QSignalSpy invited(&b, &PeerFiles::invitation);
    a.send("ThinkPad", bob["session"].toString(), {path});
    QVERIFY(!a.busy());
    QCOMPARE(invited.size(), 0);
  }
  void pinMismatch()
  {
    auto other = bob;
    other["pin"] = QString(64, '0');
    a.updateRoster(roster(alice, {alice, other}));
    QSignalSpy sent(&a, &PeerFiles::finished), invited(&b, &PeerFiles::invitation);
    a.send("ThinkPad", bob["session"].toString(), {path});
    QTRY_COMPARE_WITH_TIMEOUT(sent.size(), 1, 5000);
    QVERIFY(!sent[0][0].toBool());
    QCOMPARE(invited.size(), 0);
  }
};
QTEST_GUILESS_MAIN(PeerFilesTests)
#include "PeerFilesTests.moc"
