// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "common/Settings.h"
#include "common/GameMouseKey.h"
#include <QKeySequenceEdit>
#include <QLabel>
#include "gui/share/WebShare.h"
#include "gui/share/ShareQuality.h"
#include "gui/share/VideoCodec.h"
#include "gui/share/SystemAudio.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <QPainter>
#include "gui/share/ScreenPanel.h"
#include "net/ScreenRoute.h"
#include "net/SecureUtils.h"
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QLineEdit>
#include <QSpinBox>
#include <QBuffer>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QPushButton>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QTest>
#ifdef Q_OS_WIN
#include <QtConcurrent/QtConcurrentRun>
#include <windows.h>
#endif

static QHostAddress screenTestAddress()
{
  QHostAddress fallback;
  for (const auto &nic : QNetworkInterface::allInterfaces()) {
    if (!nic.flags().testFlag(QNetworkInterface::IsRunning))
      continue;
    for (const auto &entry : nic.addressEntries()) {
      const auto ip = entry.ip();
      if (ip.isLinkLocal() || !deskflow::screenRouteAllowed(ip, ip))
        continue;
      if (nic.type() == QNetworkInterface::Wifi || nic.type() == QNetworkInterface::Ethernet)
        return ip;
      fallback = ip;
    }
  }
  return fallback;
}

class ScreenShareTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void screenTlsBackend()
  {
    QVERIFY2(QSslSocket::supportsSsl(), "Screen sharing requires a functional Qt TLS backend");
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto path = temp.filePath("test.pem");
    deskflow::generatePemSelfSignedCert(path);
    QFile pem(path);
    QVERIFY(pem.open(QIODevice::ReadOnly));
    const auto bytes = pem.readAll();
    QVERIFY(!QSslCertificate::fromData(bytes).isEmpty());
    QVERIFY(!QSslKey(bytes, QSsl::Rsa).isNull());
  }

  void screenRoutePolicy()
  {
    const QHostAddress local("40.40.105.105"), peer("40.40.105.156");
    QNetworkAddressEntry entry;
    entry.setIp(local);
    entry.setPrefixLength(24);
    QVERIFY(deskflow::screenSubnetContains(entry, local, peer));
    QVERIFY(!deskflow::screenSubnetContains(entry, local, QHostAddress("40.40.106.156")));
    QVERIFY(!deskflow::screenSubnetContains(entry, local, QHostAddress("40.40.105.255")));
    QVERIFY(!deskflow::screenSubnetContains(entry, local, QHostAddress("40.40.105.0")));
    QVERIFY(!deskflow::screenSubnetContains(entry, peer, local));
    entry.setIp(peer);
    QVERIFY(deskflow::screenSubnetContains(entry, peer, local));
    for (int prefix : {0, 25, 32}) {
      entry.setPrefixLength(prefix);
      QVERIFY(!deskflow::screenSubnetContains(entry, peer, local));
    }
    entry.setPrefixLength(23);
    QVERIFY(deskflow::screenSubnetContains(entry, peer, QHostAddress("40.40.104.105")));
    QVERIFY(deskflow::screenRouteAllowed(QHostAddress("10.2.1.5"), QHostAddress("192.168.1.7")));
    QVERIFY(deskflow::screenRouteAllowed(QHostAddress("169.254.248.1"), QHostAddress("169.254.248.2")));
    for (const auto *ip : {"127.0.0.1", "0.0.0.0", "224.0.0.1", "255.255.255.255", "::1", "10.1.2.3", "169.254.248.1"}) {
      QVERIFY(!deskflow::screenRouteAllowed(local, QHostAddress(ip)));
      QVERIFY(!deskflow::screenRouteAllowed(QHostAddress(ip), local));
    }
  }

  void videoRoundTrip()
  {
    if (!VideoCodec::available())
      QSKIP("Built without FFmpeg");
    VideoCodec encoder, decoder;
    for (int i = 0; i < 12; ++i) {
      const QSize size = i < 8 ? QSize(1280, 720) : QSize(640, 480);
      QImage image(size, QImage::Format_RGB32);
      image.fill(i % 2 ? Qt::red : Qt::green);
      bool key = false;
      auto bytes = encoder.encode(image, ShareQuality::Original, key);
      QVERIFY(!bytes.isEmpty());
      if (!i || i == 8)
        QVERIFY(key);
      const auto result = decoder.decode(bytes);
      QCOMPARE(result.size(), size);
      const QColor color = result.pixelColor(100, 100);
      QVERIFY(i % 2 ? color.red() > 200 : color.green() > 200);
    }
  }

  void framePacing()
  {
    QCOMPARE(ShareQuality::nextCaptureMs(1024, 10), 24);
    QCOMPARE(ShareQuality::nextCaptureMs(1024, 45), 1);
    QCOMPARE(ShareQuality::nextCaptureMs(1024 * 1024, 40), 60);
    QCOMPARE(ShareQuality::nextCaptureMs(1024 * 1024, 40, 2), 60);
    QCOMPARE(ShareQuality::nextCaptureMs(1024 * 1024, 40, 8), 293);
    ScreenPanel panel(nullptr);
    panel.m_ready = panel.m_serving = panel.m_ack = true;
    panel.m_ackClock.start();
    panel.m_nextFrame = "queued";
    panel.m_queuedClock.start();
    panel.receive('A', {});
    QVERIFY(panel.m_ack);
    QVERIFY(panel.m_nextFrame.isEmpty());
    QVERIFY(panel.m_timer.isActive());
    panel.m_nextFrame = "expired";
    panel.m_queuedClock.start();
    QTest::qSleep(95);
    panel.receive('A', {});
    QVERIFY(!panel.m_ack);
    QVERIFY(panel.m_nextFrame.isEmpty());
    panel.finish("test");
    QVERIFY(!panel.m_timer.isActive());
  }

  void webDialog()
  {
    if (qApp->platformName() != "offscreen")
      return;
    ScreenPanel panel(nullptr);
    panel.show();
    auto *open = panel.findChild<QPushButton *>("openWebShare");
    auto *endWeb = panel.findChild<QPushButton *>("endWebShare");
    auto *row = panel.findChild<QWidget *>("webStatusRow");
    QVERIFY(open && endWeb && row && !row->isVisible());
    open->click();
    QVERIFY(panel.m_web);
    auto &dialog = *panel.m_web;
    auto network = dialog.findChild<QComboBox *>("webNetwork");
    auto pin = dialog.findChild<QLineEdit *>("webPin");
    auto start = dialog.findChild<QPushButton *>("webStart");
    auto port = dialog.findChild<QSpinBox *>();
    QVERIFY(network && pin && start && port);
    QCOMPARE(pin->text().size(), 6);
    pin->setText("abcdef");
    network->clear();
    network->addItem("test", "127.0.0.1");
    network->setItemData(0, 8, Qt::UserRole + 1);
    QTcpServer reserve;
    QVERIFY(reserve.listen(QHostAddress::LocalHost, 0));
    port->setValue(reserve.serverPort());
    reserve.close();
    start->setEnabled(true);
    dialog.show();
    start->click();
    QVERIFY(!network->isEnabled());
    // Optional browser test of the real share dialog on Qt's virtual display.
    // It must never capture a physical desktop, use a portal or stream system audio.
    if (const auto dir = qEnvironmentVariable("DC_WEB_UI_DIR"); !dir.isEmpty()) {
      QVERIFY(qApp->platformName() == "offscreen");
      QVERIFY(!dialog.findChild<QCheckBox *>()->isChecked());
      QFile url(dir + "/url.txt");
      QVERIFY(url.open(QIODevice::WriteOnly));
      url.write("http://127.0.0.1:" + QByteArray::number(port->value()));
      url.close();
      dialog.close();
      QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(dir + "/done"), 60000);
      QVERIFY(row->isVisible());
      endWeb->click();
      QVERIFY(!row->isVisible() && network->isEnabled());
      return;
    }
    QTcpSocket s;
    s.connectToHost(QHostAddress::LocalHost, port->value());
    QVERIFY(s.waitForConnected(2000));
    s.write("GET / HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port->value()) + "\r\n\r\n");
    QTRY_VERIFY(s.peek(65536).contains("</html>"));
    const auto page = s.readAll();
    QVERIFY(page.contains("200 OK"));
    QVERIFY(!page.contains("abcdef"));
    if (qEnvironmentVariableIsSet("DC_TEST_OUTPUT")) {
      QTcpSocket viewer;
      viewer.connectToHost(QHostAddress::LocalHost, port->value());
      QVERIFY(viewer.waitForConnected(2000));
      viewer.write("POST /watch HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port->value()) +
                   "\r\nX-DeskConnect: view\r\nContent-Length: 6\r\n\r\nabcdef");
      QTRY_VERIFY(viewer.bytesAvailable());
      const auto status = QByteArray::fromHex("5300000001");
      QVERIFY(viewer.readAll().contains(status + char(0)));
      auto sound = dialog.findChild<QCheckBox *>();
      QVERIFY(sound && sound->isEnabled());
      sound->click();
      QTRY_VERIFY(viewer.peek(1000000).contains(status + char(1)));
      QTest::qWait(1500);
      const auto packets = viewer.readAll();
      QVERIFY(packets.contains(QByteArray::fromHex("410000")));
      sound->click();
      QTRY_VERIFY(viewer.peek(1000000).contains(status + char(0)));
    }
    QVERIFY(page.contains("id=\"latency\""));
    QTcpSocket clock;
    clock.connectToHost(QHostAddress::LocalHost, port->value());
    QVERIFY(clock.waitForConnected(2000));
    clock.write("GET /clock HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port->value()) +
                "\r\nX-DeskConnect: clock\r\n\r\n");
    QTRY_VERIFY(clock.peek(2048).contains("200 OK"));
    bool numeric = false;
    clock.readAll().split('\n').last().toLongLong(&numeric);
    QVERIFY(numeric);
    QTcpSocket live;
    live.connectToHost(QHostAddress::LocalHost, port->value());
    QVERIFY(live.waitForConnected(2000));
    live.write("POST /watch HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port->value()) +
               "\r\nX-DeskConnect: view\r\nContent-Length: 6\r\n\r\nabcdef");
    QTRY_VERIFY(live.peek(4096).contains("200 OK"));
    dialog.close();
    QVERIFY(!dialog.isVisible());
    QVERIFY(!network->isEnabled());
    QCOMPARE(pin->text(), QString("abcdef"));
    QDialog *banner = nullptr;
    for (auto *w : QApplication::topLevelWidgets())
      if (w->findChild<QPushButton *>("manageWebShare"))
        banner = qobject_cast<QDialog *>(w);
    QVERIFY(banner);
    banner->close();
    QVERIFY(!banner->isVisible());
    QVERIFY(row->isVisible() && endWeb->isVisible());
    open->click();
    QCOMPARE(panel.m_web, &dialog);
    QCOMPARE(pin->text(), QString("abcdef"));
    dialog.close();
    dialog.showBanner();
    QVERIFY(banner->isVisible());
    banner->findChild<QPushButton *>("manageWebShare")->click();
    QVERIFY(dialog.isVisible());
    QTest::keyClick(&dialog, Qt::Key_Escape);
    QVERIFY(!dialog.isVisible());
    QCOMPARE(live.state(), QAbstractSocket::ConnectedState);
    QTest::keyClick(banner, Qt::Key_Escape, Qt::AltModifier);
    QTRY_COMPARE(live.state(), QAbstractSocket::UnconnectedState);
    QVERIFY(network->isEnabled());
    QVERIFY(pin->text() != "abcdef");
    QVERIFY(!row->isVisible());
    open->click();
    start->click();
    dialog.close();
    QVERIFY(row->isVisible());
    endWeb->click();
    QVERIFY(!row->isVisible() && network->isEnabled());
    QVERIFY(reserve.listen(QHostAddress::LocalHost, port->value()));
  }

  // Opt-in hardware test. Only count samples, never save or forward audio.
  void outputMonitor()
  {
    if (!qEnvironmentVariableIsSet("DC_TEST_OUTPUT"))
      return;
    SystemAudio audio;
    QSignalSpy errors(&audio, &SystemAudio::failed);
    int peak = 0, frames = 0;
    connect(&audio, &SystemAudio::samples, this, [&](const QByteArray &data) {
      audio.consumed();
      frames += data.size() / 4;
      for (int i = 0; i + 1 < data.size(); i += 2)
        peak = qMax(peak, qAbs(int(qFromLittleEndian<qint16>(data.constData() + i))));
    });
    audio.start();
    QTest::qWait(2800);
    audio.stop();
    qInfo() << "Output frames and peak" << frames << peak;
    QVERIFY(errors.isEmpty());
    QVERIFY(peak > 0);
  }

  void webResolution()
  {
    for (auto size : {QSize(1920, 1200), QSize(2560, 1440), QSize(3840, 2160), QSize(2160, 3840)}) {
      QImage source(size, QImage::Format_RGB32);
      source.fill(Qt::white);
      for (int x = 0; x < 100; x += 2)
        for (int y = 0; y < 100; ++y)
          source.setPixelColor(x, y, Qt::black);
      auto frame = QImage::fromData(ShareQuality::encode(source));
      QCOMPARE(frame.size(), size);
      QVERIFY(frame.pixelColor(20, 30).red() < 10);
      QVERIFY(frame.pixelColor(21, 30).red() > 245);
    }
  }

  void webAccess()
  {
    WebStream server;
    QVERIFY(!server.start(QHostAddress::AnyIPv4, 8, 0, "123456"));
    QVERIFY(server.start(QHostAddress::LocalHost, 8, 0, "123456"));
    auto join = [&](QTcpSocket &s, QByteArray code) {
      s.connectToHost(QHostAddress::LocalHost, server.serverPort());
      QVERIFY(s.waitForConnected(2000));
      s.write("POST /watch HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server.serverPort()) +
              "\r\nX-DeskConnect: view\r\nContent-Length: " + QByteArray::number(code.size()) + "\r\n\r\n" + code);
      QTRY_VERIFY(s.bytesAvailable() > 0);
    };
    QTcpSocket invalid, a, b, blocked;
    join(invalid, "000000");
    QVERIFY(invalid.readAll().contains("401 Unauthorized"));
    QCOMPARE(server.count(), 0);
    join(a, "123456");
    QCOMPARE(server.count(), 1);
    const auto first = server.viewers().first().id;
    const auto ticket = server.invitation().section("#join=", 1).toLatin1();
    QCOMPARE(ticket.size(), 32);
    join(b, ticket);
    QCOMPARE(server.count(), 2);
    server.mute(first);
    server.broadcast('S', QByteArray(1, 1));
    server.broadcast('A', "sound");
    server.broadcast('F', "image", 1234);
    QTRY_VERIFY(a.peek(4096).contains("image") && b.peek(4096).contains("image"));
    QVERIFY(a.peek(4096).contains(QByteArray::fromHex("530000000103")));
    QVERIFY(b.peek(4096).contains(QByteArray::fromHex("530000000101")));
    QVERIFY(a.peek(4096).contains(QByteArray::fromHex("5400000004") + "1234" + QByteArray::fromHex("4600000005") + "image"));
    QVERIFY(!a.readAll().contains("sound"));
    QVERIFY(b.readAll().contains("sound"));
    server.ban(first);
    QTRY_COMPARE(server.count(), 0);
    join(blocked, "123456");
    QVERIFY(blocked.readAll().contains("403 Forbidden"));
    server.stop();
    QVERIFY(server.invitation().isEmpty());
    QVERIFY(server.start(QHostAddress::LocalHost, 8, 0, "123456"));
    QTcpSocket expired;
    join(expired, ticket);
    QVERIFY(expired.readAll().contains("401 Unauthorized"));
    for (int i = 1; i < 7; ++i) {
      QTcpSocket attempt;
      join(attempt, "000000");
      QVERIFY(attempt.readAll().contains(i < 6 ? "401 Unauthorized" : "429 Too Many Requests"));
    }
  }

  void webSignalingAndCapacity()
  {
    WebStream server;
    QVERIFY(server.start(QHostAddress::LocalHost, 8, 0, "123456"));
    auto send = [&](QTcpSocket &s, const QByteArray &path, const QByteArray &body) {
      s.connectToHost(QHostAddress::LocalHost, server.serverPort());
      QVERIFY(s.waitForConnected(2000));
      s.write("POST /" + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server.serverPort()) +
              "\r\nX-DeskConnect: " + (path == "rtc" ? "rtc" : "view") +
              "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
      QTRY_VERIFY(s.bytesAvailable() > 0);
    };
    QTcpSocket malformed, invalid, full, replacement;
    send(malformed, "rtc", "123456");
    QVERIFY(malformed.readAll().contains("400 Bad Request"));
    send(invalid, "rtc", server.invitation().section("#join=", 1).toLatin1() + "F");
    QVERIFY(invalid.readAll().contains("403 Forbidden"));
    QCOMPARE(server.count(), 0);
    QTcpSocket clients[8];
    for (auto &client : clients) {
      send(client, "watch", "123456");
      QVERIFY(client.readAll().contains("200 OK"));
    }
    QCOMPARE(server.count(), 8);
    send(full, "watch", "123456");
    QVERIFY(full.readAll().contains("503 Busy"));
    clients[0].abort();
    QTRY_COMPARE(server.count(), 7);
    send(replacement, "watch", "123456");
    QVERIFY(replacement.readAll().contains("200 OK"));
    server.stop();
    QCOMPARE(server.count(), 0);
  }

  void webOpus()
  {
    WebAudioEncoder audio;
    if (!audio.available())
      QSKIP("No libopus encoder, web audio will use PCM");
    QVERIFY(audio.encode(QByteArray(3839, 0)).isEmpty());
    for (int i = 0; i < 20; ++i) {
      auto packet = audio.encode(QByteArray(3840, char(i)));
      QVERIFY(!packet.isEmpty());
      QVERIFY(packet.size() < 1200);
    }
  }

  // Optional loopback fixture for browser tests. Never reads the desktop or audio devices.
  void webFixture()
  {
    const auto dir = qEnvironmentVariable("DC_WEB_TEST_DIR");
    if (dir.isEmpty())
      return;
    WebStream server;
    QVERIFY(server.start(QHostAddress::LocalHost, 8, 0, "123456"));
    QImage image(2560, 1440, QImage::Format_RGB32);
    image.fill(Qt::blue);
    auto frame = ShareQuality::encode(image);
    QVERIFY(WebShare::qr(server.url()).save(dir + "/qr.png"));
    QFile file(dir + "/url.txt");
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(server.url().toUtf8());
    file.close();
    file.setFileName(dir + "/invite.txt");
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(server.invitation().toUtf8());
    file.close();
    VideoCodec codec;
    QTimer timer, audioTimer;
    int counter = 0, sample = 0;
    bool muteApplied = false;
    auto soundOn = [&] { return !QFile::exists(dir + "/silent"); };
    auto status = [&] { server.broadcast('S', QByteArray(1, char(soundOn()))); };
    connect(&server, &WebStream::changed, this, status);
    connect(&timer, &QTimer::timeout, this, [&] {
      if (const auto watchers = server.viewers(); !watchers.isEmpty()) {
        if (QFile::exists(dir + "/mute") != muteApplied) {
          muteApplied = !muteApplied;
          const auto first = std::min_element(watchers.begin(), watchers.end(),
              [](auto a, auto b) { return a.id < b.id; });
          server.mute(first->id);
        }
        if (QFile::exists(dir + "/ban"))
          server.ban(watchers.first().id);
      }
      if (QFile::exists(dir + "/fallback"))
        server.fallbackAll();
      if (server.hasVideoPeers()) {
        const auto stamp = server.elapsedMs();
        if (server.takeKeyRequest())
          codec.restart();
        bool key = false;
        {
          QPainter painter(&image);
          painter.fillRect(0, 0, image.width(), 30, Qt::blue);
          painter.fillRect(counter * 14 % 2400, 0, 160, 30, Qt::white);
        }
        auto data = codec.encode(image, QFile::exists(dir + "/smooth") ? ShareQuality::Smooth : ShareQuality::Original, key);
        if (data.isEmpty())
          server.fallbackAll();
        else
          server.video(data, stamp, key);
      }
      if (server.jpegViewers() && counter % 3 == 0)
        server.broadcast('F', frame);
      if (++counter % 10 == 0) {
        status();
        QFile state(dir + "/state.txt");
        if (state.open(QIODevice::WriteOnly)) {
          for (auto v : server.viewers())
            state.write(QByteArray::number(v.id) + (v.rtc ? " RTC" : " JPEG") + (v.muted ? " muted\n" : "\n"));
        }
      }
    });
    connect(&audioTimer, &QTimer::timeout, this, [&] {
      if (!server.count() || !soundOn())
        return;
      QByteArray tone(960 * 4, 0);
      for (int i = 0; i < 960; ++i) {
        const auto value = qint16(820 * std::sin(sample++ * 6.283185307179586 * 440 / 48000));
        qToLittleEndian(value, tone.data() + i * 4);
        qToLittleEndian(value, tone.data() + i * 4 + 2);
      }
      server.broadcast('A', tone);
    });
    timer.setTimerType(Qt::PreciseTimer);
    audioTimer.setTimerType(Qt::PreciseTimer);
    timer.start(33);
    audioTimer.start(20);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(dir + "/done"), 60000);
    server.stop();
  }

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
    ScreenPanel panel(nullptr);
    WebShare web(nullptr);
    for (QWidget *widget : QList<QWidget *>{&panel, &web}) {
      auto *box = widget->findChild<QComboBox *>("shareQuality");
      QVERIFY(box);
      QCOMPARE(ShareQuality::selected(box), ShareQuality::Original);
      const QList<QSize> expected{{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
      QCOMPARE(box->count(), expected.size());
      for (int i = 0; i < box->count(); ++i) {
        box->setCurrentIndex(i);
        auto data = ShareQuality::encode(source, ShareQuality::selected(box));
        QCOMPARE(ScreenPanel::decode(data).size(), expected.at(i));
      }
    }
    auto frame = ScreenPanel::decode(ShareQuality::encode(source, ShareQuality::Original, true));
    QCOMPARE(frame.size(), QSize(1600, 900));
    QVERIFY(frame.pixelColor(0, 0).blue() > 240);
    QVERIFY(ScreenPanel::decode("broken").isNull());
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    QImage oversized(4097, 100, QImage::Format_RGB32);
    oversized.fill(Qt::black);
    oversized.save(&buf, "JPEG");
    QVERIFY(ScreenPanel::decode(buf.data()).isNull());
  }
  void portraitAndSmallSource()
  {
    QImage image(1440, 2560, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QCOMPARE(ScreenPanel::decode(ShareQuality::encode(image, ShareQuality::HD)).size(), QSize(1080, 1920));
    auto old = ScreenPanel::decode(ShareQuality::encode(image, ShareQuality::Original, true));
    QCOMPARE(old.height(), 1000);
    QVERIFY(old.width() <= 1600);
    const auto smallImage = image.copy(0, 0, 640, 400);
    QCOMPARE(ScreenPanel::decode(ShareQuality::encode(smallImage, ShareQuality::Smooth)).size(), smallImage.size());
  }

  void focusAndPermission()
  {
    ScreenView view;
    view.show();
    QTest::qWait(20);
    if (!view.isActiveWindow())
      QApplication::setActiveWindow(&view);
    view.setFocus();
    QVERIFY(view.isActiveWindow());
    QImage frame(800, 450, QImage::Format_RGB32);
    frame.fill(Qt::black);
    view.display(frame);
    auto *check = view.findChild<QCheckBox *>();
    QVERIFY(check && !check->isEnabled());
    QSignalSpy spy(&view, &ScreenView::input);
    QTest::keyClick(&view, Qt::Key_K);
    QCOMPARE(spy.count(), 0);
    view.allowControl(true);
    QTRY_VERIFY_WITH_TIMEOUT(check->isChecked(), 1000);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == "windows") {
      // Address only the synthetic viewer, never send keys to the foreground desktop.
      QVERIFY(PostMessageW(reinterpret_cast<HWND>(view.winId()), WM_HOTKEY, 0x4d49, MAKELPARAM(MOD_ALT, VK_ESCAPE)));
      QTRY_VERIFY_WITH_TIMEOUT(!check->isChecked(), 1000);
      QCOMPARE(spy.last().first().toChar(), QChar('R'));
      spy.clear();
      check->click();
    }
#endif
    QTest::keyClick(&view, Qt::Key_K);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(0).at(1).toInt(), int(Qt::Key_K));
    QTest::keyClick(&view, Qt::Key_Escape);
    QVERIFY(check->isChecked());
    QCOMPARE(spy.count(), 4);
    QCOMPARE(spy.last().at(1).toInt(), int(Qt::Key_Escape));
    spy.clear();
    QTest::keyClick(&view, Qt::Key_Escape, Qt::AltModifier);
    QVERIFY(!check->isChecked());
    for (const auto &args : spy)
      QVERIFY(args.at(1).toInt() != int(Qt::Key_Escape));
    view.allowControl(true);
    view.display(frame);
    QVERIFY(!check->isChecked());
    QCOMPARE(spy.last().first().toChar(), QChar('R'));
    check->click();
    view.allowControl(false);
    QVERIFY(!check->isChecked() && !check->isEnabled());
    QTest::keyClick(&view, Qt::Key_F11);
    QVERIFY(view.isFullScreen());
  }
  void gameShortcutSettings()
  {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    Settings::setSettingsFile(temp.filePath("game.ini"));
    ScreenPanel panel(nullptr);
    auto *edit = panel.findChild<QKeySequenceEdit *>("gameMouseKey");
    QVERIFY(edit);
    QCOMPARE(edit->keySequence(), QKeySequence("Ctrl+Shift+F9"));
    auto *mode = panel.findChild<QComboBox *>("gameMouseMode");
    QVERIFY(mode && mode->currentIndex() == 0);
    mode->setCurrentIndex(2);
    QCOMPARE(Settings::value(Settings::Gui::GameMouseMode).toInt(), 2);
    mode->setCurrentIndex(0);
    QSignalSpy changes(&panel, &ScreenPanel::gameShortcutChanged);
    edit->setKeySequence(QKeySequence("Ctrl+F8"));
    QCOMPARE(changes.size(), 1);
    QCOMPARE(Settings::value(Settings::Gui::GameMouseKey).toString(), QString("Ctrl+F8"));
    edit->setKeySequence(QKeySequence("Alt+Esc"));
    QCOMPARE(edit->keySequence(), QKeySequence("Ctrl+F8"));
    edit->setKeySequence(QKeySequence("Ctrl+Alt+P"));
    QCOMPARE(edit->keySequence(), QKeySequence("Ctrl+F8"));
    panel.crossGameChanged(true);
    QVERIFY(!edit->isEnabled());
    panel.reset();
    QVERIFY(edit->isEnabled());
    edit->clear();
    QVERIFY(Settings::value(Settings::Gui::GameMouseKey).toString().isEmpty());
  }

  void gameMouse()
  {
    if (qApp->platformName() != "offscreen")
      QSKIP("Synthetic pointer test only");
    ScreenView view;
    view.configureGame(QKeySequence("Ctrl+Shift+F9"), true);
    view.show();
    QTest::qWait(20);
    QApplication::setActiveWindow(&view);
    view.setFocus();
    view.display(QImage(800, 450, QImage::Format_RGB32));
    view.allowControl(true);
    auto *control = view.findChild<QCheckBox *>();
    QTRY_VERIFY(control->isChecked());
    QSignalSpy spy(&view, &ScreenView::input);
    const auto toggle = [&] { QTest::keyClick(&view, Qt::Key_F9, Qt::ControlModifier | Qt::ShiftModifier); };
    const auto center = view.contentsRect().center();
    const auto move = [&](QPoint pos) {
      QMouseEvent e(QEvent::MouseMove, pos, view.mapToGlobal(pos), Qt::NoButton, Qt::RightButton, {});
      QApplication::sendEvent(&view, &e);
    };
    // Transition during a right drag must not release buttons or inject a warp.
    QTest::mousePress(&view, Qt::RightButton, {}, center);
    spy.clear();
    view.reportCapture(true);
    move(center);
    move(center + QPoint(14, 3));
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.first()[0].toChar(), QChar('D'));
    view.reportCapture(false);
    QTest::mouseRelease(&view, Qt::RightButton, {}, center);
    QCOMPARE(spy.last()[0].toChar(), QChar('B'));
    QCOMPARE(spy.last()[2].toInt(), 0);
    for (const auto &event : spy)
      QVERIFY(event[0].toChar() != QChar('R'));
    view.reportCapture(true);
    toggle();
    view.reportCapture(true);
    move(center);
    QCOMPARE(spy.last()[0].toChar(), QChar('M'));
    view.reportCapture(false);
    view.reportCapture(true);
    QTest::qWait(1900);
    move(center);
    QCOMPARE(spy.last()[0].toChar(), QChar('M'));
    spy.clear();
    toggle();
    for (const auto &event : spy)
      QVERIFY(event.at(1).toInt() != int(Qt::Key_F9));
    spy.clear();
    move(center);
    QCOMPARE(spy.size(), 0);
    for (auto button : {Qt::RightButton, Qt::MiddleButton}) {
      spy.clear();
      QTest::mousePress(&view, button, {}, center);
      move(center + QPoint(30, -7));
      move(center + QPoint(30, -7));
      move(center);
      QTest::mouseRelease(&view, button, {}, center);
      QCOMPARE(spy.size(), 4);
      QCOMPARE(spy[0][0].toChar(), QChar('B'));
      QCOMPARE(spy[1][0].toChar(), QChar('D'));
      QCOMPARE(spy[1][1].toInt(), 30);
      QCOMPARE(spy[1][2].toInt(), -7);
      QCOMPARE(spy[2][0].toChar(), QChar('D'));
      QCOMPARE(spy[2][1].toInt(), -30);
      QCOMPARE(spy[2][2].toInt(), 7);
      QCOMPARE(spy[3][0].toChar(), QChar('B'));
    }
    toggle();
    move(center);
    QCOMPARE(spy.last()[0].toChar(), QChar('M'));
    toggle();
    view.allowControl(false);
    QCOMPARE(spy.last()[0].toChar(), QChar('R'));
    QVERIFY(!control->isChecked());
    view.allowControl(true);
    control->click();
    move(center);
    QCOMPARE(spy.last()[0].toChar(), QChar('M'));
    view.configureGame(QKeySequence("Ctrl+Shift+F9"), false);
    toggle();
    move(center);
    QCOMPARE(spy.last()[0].toChar(), QChar('M'));
  }

  void releaseShortcutAndFocus()
  {
    ScreenView view(QKeySequence::fromString("Ctrl+Shift+F10", QKeySequence::PortableText));
    view.show();
    QTest::qWait(20);
    auto *check = view.findChild<QCheckBox *>();
    view.allowControl(true);
    QVERIFY(!check->isChecked());
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    view.display(frame);
    QTRY_VERIFY(check->isChecked());
    QTest::keyClick(&view, Qt::Key_F10, Qt::ControlModifier | Qt::ShiftModifier);
    QVERIFY(!check->isChecked());
    check->click();
    QVERIFY(check->isChecked());
    QFocusEvent lost(QEvent::FocusOut);
    QApplication::sendEvent(&view, &lost);
    QVERIFY(!check->isChecked());
    view.allowControl(false);
    view.allowControl(true);
    view.display(frame);
    QVERIFY(!check->isChecked());
  }

#ifdef Q_OS_WIN
  void nativeTrayClose()
  {
    if (qApp->platformName() != "windows")
      return;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    Settings::setSettingsFile(temp.filePath("settings.ini"));
    Settings::setStateFile(temp.filePath("state.ini"));
    Settings::setValue(Settings::Log::File, temp.filePath("share.log"));
    struct TrayWindow : QWidget {
      int closes = 0;
      bool spontaneous = false;
      void closeEvent(QCloseEvent *event) override
      {
        ++closes;
        spontaneous = event->spontaneous();
        event->ignore();
        hide();
      }
    } host;
    ScreenPanel sender(&host);
    host.setWindowFlags(Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
    host.setAttribute(Qt::WA_ShowWithoutActivating);
    host.setWindowOpacity(0);
    host.resize(720, 400);
    host.show();
    QTest::qWait(80);
    auto hwnd = reinterpret_cast<HWND>(host.winId());
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    QVERIFY(IsWindowVisible(hwnd));
    QVERIFY(IsWindowEnabled(hwnd));
    QCOMPARE(sender.window(), &host);
    RECT bounds{};
    QVERIFY(GetWindowRect(hwnd, &bounds));
    auto locate = [&](int hit) {
      for (int dy = 8; dy < 80; dy += 4)
        for (int dx = 8; dx < 320; dx += 5) {
          const QPoint point(bounds.right - dx, bounds.top + dy);
          if (SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x(), point.y())) == hit)
            return point;
        }
      return QPoint();
    };
    const auto close = locate(HTCLOSE);
    QVERIFY(!close.isNull());
    QVERIFY(!sender.captionClick(0, close, true));
    QVERIFY(sender.captionClick(host.winId(), close, true));
    QVERIFY(sender.captionClick(0, close, false));
    QVERIFY(sender.captionClick(host.winId(), close, true));
    sender.releaseRemoteInput();
    QVERIFY(!sender.captionClick(host.winId(), close, false));
    QTest::qWait(30);
    QCOMPARE(host.closes, 0);
    QVERIFY(sender.captionClick(host.winId(), close, true));
    QVERIFY(sender.captionClick(host.winId(), close, false));
    QTRY_COMPARE_WITH_TIMEOUT(host.closes, 1, 1200);
    QVERIFY(host.spontaneous);
    QVERIFY(host.isHidden());
  }

  void desktopWorker()
  {
    if (!qEnvironmentVariableIsSet("DC_TEST_SCREEN_WORKER") || qApp->platformName() != "windows")
      return;
    // Local, opt-in timing check. No connection, no image files.
    auto job = QtConcurrent::run([] {
      QElapsedTimer timer;
      timer.start();
      auto image = ScreenPanel::capturePrimaryDesktop();
      const auto captured = timer.elapsed();
      const auto bytes = ShareQuality::encode(image);
      qInfo() << "Desktop worker" << image.size() << "capture ms" << captured << "total ms" << timer.elapsed();
      return !image.isNull() && !bytes.isEmpty();
    });
    QTRY_VERIFY_WITH_TIMEOUT(job.isFinished(), 6000);
    QVERIFY(job.result());
  }

  void relativeInput()
  {
    ScreenInput input;
    input.m_submit = [](INPUT &i) {
      return i.type == INPUT_MOUSE && i.mi.dwFlags == MOUSEEVENTF_MOVE && i.mi.dx == -19 && i.mi.dy == 24;
    };
    QVERIFY(input.open());
    input.apply('D', -19, 24, {});
    QCOMPARE(input.stats().accepted, 1u);
    input.apply('D', 0, 0, {});
    input.apply('D', 200000, 0, {});
    QCOMPARE(input.stats().rejected, 0u);
  }

  void rejectedInput()
  {
    ScreenInput input;
    input.m_submit = [](INPUT &) { SetLastError(ERROR_ACCESS_DENIED); return false; };
    QVERIFY(input.open());
    input.apply('B', Qt::LeftButton, 1, {});
    QCOMPARE(input.stats().rejected, 1u);
    QCOMPARE(input.stats().error, DWORD(ERROR_ACCESS_DENIED));
    input.m_submit = [](INPUT &) { return true; };
    input.apply('B', Qt::LeftButton, 1, {});
    QCOMPARE(input.stats().accepted, 1u);
    input.m_submit = [](INPUT &) { return false; };
    input.apply('B', Qt::LeftButton, 0, {});
    QCOMPARE(input.stats().rejected, 2u);
    input.m_submit = [](INPUT &) { return true; };
    input.release();
    QCOMPARE(input.stats().accepted, 2u);
    input.release();
    QCOMPARE(input.stats().accepted, 2u);
  }
#endif

  void screenOffers()
  {
    ScreenPanel host(nullptr);
    auto device = [](const QString &ip, QChar c) {
      return QJsonObject{{"ip", ip}, {"local", "192.168.2.79"}, {"pin", QString(64, c)}};
    };
    const QString desktop = "DESKTOP-R81M6PI", gpd = "GPDPocket4youxia173";
    auto a = device("192.168.2.230", 'a'), b = device("192.168.2.176", 'b');
    const auto routes = [&](const QJsonObject &devices) { host.routes(QJsonDocument(devices).toJson()); };
    const auto offer = [&](const QString &name, QJsonObject route, bool active) {
      route["name"] = name;
      route["active"] = active;
      host.screenOffer(QJsonDocument(route).toJson());
    };
    routes({{desktop, a}, {gpd, b}});
    QCOMPARE(host.m_devices->currentData().toString(), desktop);
    host.m_allow->setChecked(true);
    offer(gpd, a, true); // wrong identity
    offer("unknown", b, true);
    QCOMPARE(host.m_offers.size(), 0);
    offer(gpd, b, true);
    QCOMPARE(host.m_devices->currentData().toString(), gpd);
    QVERIFY(host.m_devices->currentText().contains("共享中"));
    QVERIFY(host.m_watch->isEnabled() && !host.m_allow->isChecked());
    QVERIFY(!host.m_link.active() && !host.m_view);
    host.m_devices->setCurrentIndex(0);
    offer(gpd, b, true);
    QCOMPARE(host.m_devices->currentData().toString(), desktop);
    offer(desktop, a, true);
    QCOMPARE(host.m_offers.size(), 2);
    QVERIFY(host.m_devices->itemText(0).contains("共享中"));
    QVERIFY(host.m_devices->itemText(1).contains("共享中"));
    offer(desktop, a, false);
    QCOMPARE(host.m_devices->currentData().toString(), gpd);
    host.m_offers[gpd] = QDeadlineTimer(0);
    host.expireOffers();
    QVERIFY(!host.m_devices->currentText().contains("共享中"));
    QVERIFY(!host.m_offerExpiry.isActive());
    host.m_devices->setCurrentIndex(0);
    host.m_serving = true;
    offer(gpd, b, true);
    QCOMPARE(host.m_devices->currentData().toString(), desktop);
    host.finish({});
    QCOMPARE(host.m_devices->currentData().toString(), gpd);
    routes({{desktop, a}, {gpd, device("192.168.2.176", 'c')}});
    offer(gpd, b, true);
    QVERIFY(host.m_offers.isEmpty());
    offer(desktop, a, true);
    routes({{gpd, b}});
    QVERIFY(host.m_offers.isEmpty());
    QVERIFY(!host.m_devices->currentText().contains("共享中"));
  }

  void latencyIndicator()
  {
    ScreenView view;
    auto *label = view.findChild<QLabel *>("screenLatency");
    QVERIFY(label);
    QVERIFY(label->text().contains("--"));
    view.enableLatency(true);
    view.allowControl(false);
    view.show();
    QImage image(100, 100, QImage::Format_RGB32);
    image.fill(Qt::darkGray);
    auto sample = [&](int ms, const QString &color) {
      view.display(image, "H.264 / TLS", ScreenLink::nowMs() - ms);
      view.repaint();
      QTRY_COMPARE_WITH_TIMEOUT(label->property("latencyColor").toString(), color, 1200);
      QVERIFY(label->text().endsWith(" ms"));
      QVERIFY(label->styleSheet().contains(color));
    };
    sample(5, "#65e4a2");
    sample(72, "#ffd36a");
    sample(152, "#ff8585");
    const auto value = label->text();
    view.repaint();
    QTest::qWait(360);
    QCOMPARE(label->text(), value);
    QTRY_COMPARE_WITH_TIMEOUT(label->text(), QString("等待画面"), 4000);
    sample(3, "#65e4a2");
    view.enableLatency(false);
    QVERIFY(label->text().contains("--"));
  }

  void panelSession_data()
  {
    QTest::addColumn<bool>("control");
    QTest::addColumn<bool>("legacyHost");
    QTest::newRow("view-only") << false << false;
    QTest::newRow("legacy-host") << false << true;
#ifdef Q_OS_WIN
    QTest::newRow("control-permission") << true << false;
#endif
  }

  void panelSession()
  {
    QFETCH(bool, control);
    QFETCH(bool, legacyHost);
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Capture only a synthetic offscreen desktop");
    const auto ip = screenTestAddress();
    if (ip.isNull())
      QSKIP("No suitable IPv4 interface for native screen sharing");
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    Settings::setSettingsFile(temp.filePath("settings.ini"));
    Settings::setStateFile(temp.filePath("state.ini"));
    ScreenPanel sender(nullptr), receiver(nullptr);
    const auto bind = [&](ScreenPanel &peer, const QString &pem) {
      deskflow::generatePemSelfSignedCert(pem);
      const auto pin = QSslCertificate::fromPath(pem).first().digest(QCryptographicHash::Sha256).toHex();
      QJsonObject route{{"local", ip.toString()}, {"ip", ip.toString()}, {"pin", QString::fromLatin1(pin)}};
      if (&peer == &sender)
        peer.routes(QJsonDocument(QJsonObject{{QString(), route}}).toJson());
      else {
        auto other = route;
        other["pin"] = QString(64, 'a');
        peer.routes(QJsonDocument(QJsonObject{{"a", other}, {"test", route}}).toJson());
      }
      Settings::setValue(Settings::Security::Certificate, pem);
    };
    bind(sender, temp.filePath("watch.pem"));
    bind(receiver, temp.filePath("share.pem"));
#ifdef Q_OS_WIN
    // This test never injects into the real desktop.
    sender.m_input.m_submit = [](INPUT &) { return true; };
#endif
    sender.show();
    receiver.show();
    sender.findChild<QCheckBox *>()->setChecked(control);
    QSignalSpy announced(&sender, &ScreenPanel::announceScreen);
    connect(&sender, &ScreenPanel::announceScreen, &receiver, [&](bool active) {
      auto route = receiver.m_routes.value("test").toObject();
      route["name"] = "test";
      route["active"] = active;
      receiver.screenOffer(QJsonDocument(route).toJson());
    });
    QCOMPARE(receiver.m_devices->currentData().toString(), QString("a"));
    sender.start(true);
    QVERIFY(sender.m_link.isListening());
    QCOMPARE(receiver.m_devices->currentData().toString(), QString("test"));
    QVERIFY(!receiver.m_link.active());
    sender.finish("cancel");
    QVERIFY(receiver.m_offers.isEmpty());
    QCOMPARE(announced.count(), 2);
    receiver.m_devices->setCurrentIndex(0);
    sender.findChild<QCheckBox *>()->setChecked(control);
    if (legacyHost)
      qputenv("DC_SHARE_JPEG", "1");
    sender.findChild<QPushButton *>("shareScreen")->click();
    if (legacyHost)
      qunsetenv("DC_SHARE_JPEG");
    Settings::setValue(Settings::Security::Certificate, temp.filePath("watch.pem"));
    QCOMPARE(receiver.m_devices->currentData().toString(), QString("test"));
    receiver.findChild<QPushButton *>("watchScreen")->click();
    auto viewer = []() -> ScreenView * {
      for (auto *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->objectName() == "remoteScreen")
          return static_cast<ScreenView *>(w);
      return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(viewer() && viewer()->hasFrame(), 6000);
    QVERIFY(!sender.m_announceTimer.isActive());
    QVERIFY(receiver.m_offers.isEmpty());
    QVERIFY(!announced.last().at(0).toBool());
    auto *delay = viewer()->findChild<QLabel *>("screenLatency");
    QVERIFY(delay && delay->isVisible());
    QTRY_VERIFY_WITH_TIMEOUT(delay->text().endsWith(" ms"), 2500);
    QVERIFY(delay->geometry().right() < viewer()->width());
    if (legacyHost) {
      QVERIFY(!receiver.m_link.supportsVideo());
      QVERIFY(viewer()->windowTitle().contains("JPEG"));
    }
    auto *quality = sender.findChild<QComboBox *>("shareQuality");
    QVERIFY(quality && quality->isEnabled());
    const auto initialFrames = receiver.m_frames;
    sender.showMinimized();
    QVERIFY(sender.isMinimized());
    quality->setCurrentIndex(0);
    QTRY_VERIFY_WITH_TIMEOUT(receiver.m_frames >= initialFrames + 2, 4000);
    QVERIFY(viewer() && viewer()->windowTitle().contains("×"));
    const auto beforeHide = receiver.m_frames;
    sender.hide();
    QTRY_VERIFY_WITH_TIMEOUT(receiver.m_frames >= beforeHide + 2, 4000);
    QVERIFY(sender.isHidden());
    auto *check = viewer()->findChild<QCheckBox *>();
    QCOMPARE(check->isEnabled(), control);
    QCOMPARE(check->isChecked(), control);
#ifdef Q_OS_WIN
    if (control) {
      const auto accepted = sender.m_input.stats().accepted;
      QTest::mouseClick(viewer(), Qt::LeftButton, Qt::NoModifier, viewer()->contentsRect().center());
      QTRY_VERIFY(sender.m_input.stats().accepted >= accepted + 4);
      QVERIFY(sender.m_input.m_buttons.isEmpty());
      sender.m_captureTimer.stop();
      sender.m_link.send('G', QByteArray(1, 1));
      QTRY_VERIFY(viewer()->findChild<QLabel *>("gameMouseIndicator")->text().contains("已开启"));
      sender.m_link.send('G', QByteArray(1, 0));
      QTRY_VERIFY(!viewer()->findChild<QLabel *>("gameMouseIndicator")->text().contains("已开启"));
      receiver.sendInput('D', -7, 12);
      QTRY_COMPARE(sender.m_relativeCount, 1u);
      QCOMPARE(sender.m_relativeX, -7);
      QCOMPARE(sender.m_relativeY, 12);
    }
#endif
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
  void datagramRepair()
  {
    const auto key = VideoDatagrams::random(32);
    const auto bytes = VideoDatagrams::random(23651);
    auto fragments = VideoDatagrams::split(key, 42, bytes);
    QVERIFY(fragments.size() > 18);
    VideoDatagrams receiver;
    auto damaged = fragments.at(0);
    damaged[24] ^= 7;
    QVERIFY(receiver.accept(key, 42, damaged).isEmpty());
    QVERIFY(receiver.accept(key, 41, fragments.first()).isEmpty());
    fragments.removeAt(11);
    fragments.removeAt(0);
    std::reverse(fragments.begin(), fragments.end());
    QByteArray recovered;
    for (const auto &packet : fragments) {
      const auto ready = receiver.accept(key, 42, packet);
      if (!ready.isEmpty())
        recovered = ready;
    }
    QCOMPARE(recovered, bytes);
  }

  void mixedAudience()
  {
    if (QGuiApplication::platformName() != "offscreen" || !VideoCodec::available())
      QSKIP("H.264 offscreen only");
    const auto ip = screenTestAddress();
    if (ip.isNull())
      QSKIP("No suitable IPv4 interface for native screen sharing");
    QTemporaryDir temp;
    Settings::setSettingsFile(temp.filePath("settings.ini"));
    Settings::setStateFile(temp.filePath("state.ini"));
    auto identity = [&](QString name) {
      auto path = temp.filePath(name);
      deskflow::generatePemSelfSignedCert(path);
      auto pin = QSslCertificate::fromPath(path).first().digest(QCryptographicHash::Sha256).toHex();
      return QJsonObject{{"local", ip.toString()}, {"ip", ip.toString()}, {"pin", QString::fromLatin1(pin)}};
    };
    auto host = identity("host.pem"), a = identity("a.pem"), b = identity("b.pem");
    ScreenPanel sender(nullptr), current(nullptr), legacy(nullptr);
    sender.routes(QJsonDocument(QJsonObject{{"a", a}, {"b", b}}).toJson());
    current.routes(QJsonDocument(QJsonObject{{"host", host}}).toJson());
    legacy.routes(QJsonDocument(QJsonObject{{"host", host}}).toJson());
    QCOMPARE(sender.m_devices->count(), 3);
    sender.m_devices->setCurrentIndex(2);
    QVERIFY(!sender.m_allow->isEnabled());
    Settings::setValue(Settings::Security::Certificate, temp.filePath("host.pem"));
    sender.start(true);
    Settings::setValue(Settings::Security::Certificate, temp.filePath("a.pem"));
    current.start(false);
    QTRY_VERIFY_WITH_TIMEOUT(current.m_frames >= 3, 6000);
    QVERIFY(current.m_video);
    Settings::setValue(Settings::Security::Certificate, temp.filePath("b.pem"));
    qputenv("DC_SHARE_JPEG", "1");
    legacy.start(false);
    qunsetenv("DC_SHARE_JPEG");
    const auto before = current.m_frames;
    QTRY_VERIFY_WITH_TIMEOUT(legacy.m_frames >= 3 && current.m_frames > before, 6000);
    QCOMPARE(sender.m_viewers.size(), 2);
    QTRY_VERIFY(current.m_view && current.m_view->findChild<QLabel *>("screenLatency")->text().endsWith(" ms"));
    QTRY_VERIFY(legacy.m_view && legacy.m_view->findChild<QLabel *>("screenLatency")->text().endsWith(" ms"));
    QVERIFY(!legacy.m_video && !legacy.m_link.supportsVideo());
    QVERIFY(!legacy.m_control && !current.m_control && !sender.m_control);
    current.m_link.send('M', QByteArray(8, 0));
    sender.routes(QJsonDocument(QJsonObject{{"a", a}}).toJson());
    QTRY_VERIFY(!legacy.m_ready);
    const auto remaining = current.m_frames;
    QTRY_VERIFY(current.m_frames > remaining);
    QCOMPARE(sender.m_viewers.size(), 1);
    QCOMPARE(sender.m_inputs, 0u);
    current.finish("test");
    QTRY_VERIFY(!sender.m_serving);
  }

  void transport()
  {
    const auto ip = screenTestAddress();
    if (ip.isNull())
      QSKIP("No suitable IPv4 interface for native screen sharing");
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
    QVERIFY(host.supportsGameCapture());
    QVERIFY(viewer.supportsGameCapture());
    QVERIFY(host.supportsRelativeMouse());
    QVERIFY(viewer.supportsRelativeMouse());
    QVERIFY(host.supportsHighResolution());
    QVERIFY(viewer.supportsHighResolution());
    QVERIFY(host.supportsTiming() && viewer.supportsTiming());
    const auto capture = ScreenLink::nowMs() - 80;
    host.send('F', QByteArray(3000000, 'f'), capture);
    QTRY_COMPARE(incoming.count(), 1);
    QCOMPARE(incoming.at(0).at(1).toByteArray(), QByteArray(3000000, 'f'));
    QVERIFY(qAbs(viewer.localCaptureMs() - capture) < 60);
    if (host.supportsVideo()) {
      QTRY_VERIFY(host.usingUdp());
      for (int i = 0; i < 2; ++i) {
        auto data = VideoDatagrams::random(18002);
        host.sendVideo(data, capture);
        QTRY_COMPARE(incoming.count(), 2 + i);
        QCOMPARE(incoming.last().at(1).toByteArray(), data);
        QVERIFY(viewer.lastVideoUdp());
        QVERIFY(qAbs(viewer.localCaptureMs() - capture) < 60);
        // Withhold ACK to trigger a TLS repair. The receiver must not
        // display the same frame twice, even if both copies arrive.
        QTest::qWait(110);
        QCOMPARE(incoming.count(), 2 + i);
        viewer.send('A');
        QTest::qWait(40);
      }
      QTRY_VERIFY(!host.usingUdp());
    }
    viewer.stop();
    QTRY_VERIFY(!host.active());
    QVERIFY(!disconnected.isEmpty());
    QVERIFY(host.start(a, local, true));
    QVERIFY(viewer.start(a, other, false));
    QTRY_VERIFY_WITH_TIMEOUT(!host.active(), 6000);
    QCOMPARE(start.count(), 1);
    viewer.stop();
    for (bool oldHost : {true, false}) {
      if (oldHost)
        qputenv("DC_SHARE_NO_TIMING", "1");
      const bool listening = host.start(b, local, true);
      if (oldHost)
        qunsetenv("DC_SHARE_NO_TIMING");
      else
        qputenv("DC_SHARE_NO_TIMING", "1");
      const bool connecting = viewer.start(a, other, false);
      qunsetenv("DC_SHARE_NO_TIMING");
      QVERIFY(listening && connecting);
      QTRY_VERIFY(host.supportsHighResolution() && viewer.supportsHighResolution());
      QVERIFY(!host.supportsTiming() && !viewer.supportsTiming());
      QCOMPARE(viewer.localCaptureMs(), qint64(-1));
      incoming.clear();
      host.send('F', "legacy", capture);
      QTRY_COMPARE(incoming.count(), 1);
      QCOMPARE(incoming.first().at(1).toByteArray(), QByteArray("legacy"));
      viewer.stop();
      QTRY_VERIFY(!host.active());
    }
  }
};
QTEST_MAIN(ScreenShareTests)
#include "ScreenShareTests.moc"
