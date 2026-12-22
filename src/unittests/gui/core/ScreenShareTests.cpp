// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "common/Settings.h"
#include "gui/share/ScreenPanel.h"
#include "net/SecureUtils.h"
#include <QApplication>
#include <QBuffer>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class ScreenShareTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void coordinates()
  {
    const auto r = ScreenView::fit({1920, 1080}, {0, 40, 800, 600});
    QCOMPARE(r, QRect(0, 115, 800, 450));
    QCOMPARE(ScreenView::normalized(r, r.topLeft()), QPoint(0, 0));
    QCOMPARE(ScreenView::normalized(r, r.bottomRight()), QPoint(65535, 65535));
    QCOMPARE(ScreenView::normalized(r, {-200, 800}), QPoint(0, 65535));
  }
  void codec()
  {
    QImage source(3840, 2160, QImage::Format_RGB32);
    source.fill(Qt::blue);
    auto frame = ScreenPanel::decode(ScreenPanel::encode(source));
    QCOMPARE(frame.size(), QSize(1600, 900));
    QVERIFY(frame.pixelColor(0, 0).blue() > 240);
    QVERIFY(ScreenPanel::decode("broken").isNull());
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    source.save(&buf, "JPEG");
    QVERIFY(ScreenPanel::decode(buf.data()).isNull());
  }
  void focusAndPermission()
  {
    ScreenView view;
    view.show();
    QTest::qWait(20);
    QImage frame(800, 450, QImage::Format_RGB32);
    frame.fill(Qt::black);
    view.display(frame);
    auto *check = view.findChild<QCheckBox *>();
    QVERIFY(check && !check->isEnabled());
    QSignalSpy spy(&view, &ScreenView::input);
    QTest::keyClick(&view, Qt::Key_K);
    QCOMPARE(spy.count(), 0);
    view.allowControl(true);
    check->click();
    QTest::keyClick(&view, Qt::Key_K);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(0).at(1).toInt(), int(Qt::Key_K));
    QTest::keyClick(&view, Qt::Key_Escape);
    QVERIFY(!check->isChecked());
    QCOMPARE(spy.last().first().toChar(), QChar('R'));
    check->click();
    view.allowControl(false);
    QVERIFY(!check->isChecked() && !check->isEnabled());
    QTest::keyClick(&view, Qt::Key_F11);
    QVERIFY(view.isFullScreen());
  }
  void panelSession_data()
  {
    QTest::addColumn<bool>("control");
    QTest::newRow("view-only") << false;
#ifdef Q_OS_WIN
    QTest::newRow("control-permission") << true;
#endif
  }

  void panelSession()
  {
    QFETCH(bool, control);
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Capture only a synthetic offscreen desktop");
    QHostAddress ip;
    for (const auto &address : QNetworkInterface::allAddresses()) {
      if (address.protocol() == QAbstractSocket::IPv4Protocol && address.isPrivateUse() && !address.isLoopback()) {
        ip = address;
        break;
      }
    }
    if (ip.isNull())
      QSKIP("No private IPv4 interface");
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    Settings::setSettingsFile(temp.filePath("settings.ini"));
    Settings::setStateFile(temp.filePath("state.ini"));
    ScreenPanel sender(nullptr), receiver(nullptr);
    const auto bind = [&](ScreenPanel &peer, const QString &pem) {
      deskflow::generatePemSelfSignedCert(pem);
      const auto pin = QSslCertificate::fromPath(pem).first().digest(QCryptographicHash::Sha256).toHex();
      QJsonObject route{{"local", ip.toString()}, {"ip", ip.toString()}, {"pin", QString::fromLatin1(pin)}};
      peer.routes(QJsonDocument(QJsonObject{{"test", route}}).toJson());
      Settings::setValue(Settings::Security::Certificate, pem);
    };
    bind(sender, temp.filePath("watch.pem"));
    bind(receiver, temp.filePath("share.pem"));
    sender.show();
    receiver.show();
    sender.findChild<QCheckBox *>()->setChecked(control);
    sender.findChild<QPushButton *>("shareScreen")->click();
    Settings::setValue(Settings::Security::Certificate, temp.filePath("watch.pem"));
    receiver.findChild<QPushButton *>("watchScreen")->click();
    auto viewer = []() -> ScreenView * {
      for (auto *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->objectName() == "remoteScreen")
          return static_cast<ScreenView *>(w);
      return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(viewer() && viewer()->hasFrame(), 6000);
    auto *check = viewer()->findChild<QCheckBox *>();
    QCOMPARE(check->isEnabled(), control);
    if (control)
      check->click();
    sender.crossing(true);
    QTRY_VERIFY(!check->isEnabled());
    QVERIFY(!check->isChecked());
    sender.crossing(false);
    QTRY_COMPARE(check->isEnabled(), control);
    QVERIFY(!check->isChecked());
    sender.routes("{}");
    QTRY_VERIFY(!viewer());
    QVERIFY(receiver.findChild<QPushButton *>("watchScreen")->isEnabled());
  }
  void transport()
  {
    QHostAddress ip;
    for (const auto &addr : QNetworkInterface::allAddresses())
      if (addr.protocol() == QAbstractSocket::IPv4Protocol && addr.isPrivateUse() && !addr.isLoopback()) {
        ip = addr;
        break;
      }
    if (ip.isNull())
      QSKIP("No private IPv4 interface");
    QTemporaryDir temp;
    const auto local = temp.filePath("local.pem"), other = temp.filePath("other.pem");
    auto route = [ip](const QString &path) {
      deskflow::generatePemSelfSignedCert(path);
      auto pin = QSslCertificate::fromPath(path).first().digest(QCryptographicHash::Sha256).toHex();
      return QJsonObject{{"local", ip.toString()}, {"ip", ip.toString()}, {"pin", QString::fromLatin1(pin)}};
    };
    auto a = route(local), b = route(other);
    ScreenLink host, viewer;
    QSignalSpy start(&host, &ScreenLink::ready), incoming(&viewer, &ScreenLink::packet);
    QSignalSpy disconnected(&host, &ScreenLink::ended);
    QVERIFY(host.start(b, local, true));
    QVERIFY(viewer.start(a, other, false));
    QTRY_COMPARE_WITH_TIMEOUT(start.count(), 1, 6000);
    host.send('F', QByteArray(500000, 'f'));
    QTRY_COMPARE(incoming.count(), 1);
    QCOMPARE(incoming.at(0).at(1).toByteArray(), QByteArray(500000, 'f'));
    viewer.stop();
    QTRY_VERIFY(!host.active());
    QVERIFY(!disconnected.isEmpty());
    QVERIFY(host.start(a, local, true));
    QVERIFY(viewer.start(a, other, false));
    QTRY_VERIFY_WITH_TIMEOUT(!host.active(), 6000);
    QCOMPARE(start.count(), 1);
    viewer.stop();
  }
};
QTEST_MAIN(ScreenShareTests)
#include "ScreenShareTests.moc"
