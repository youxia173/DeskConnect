// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "arch/Arch.h"
#include "base/Log.h"
#include <QCoreApplication>
#include <QImage>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include "platform/XClipboardReader.h"
#include "platform/ClipboardImage.h"
#include <X11/Xatom.h>

//! Real selection owner and requestor on a disposable private display.
class XClipboardReaderTests : public QObject
{
  Q_OBJECT

private:
  QProcess server;
  QTemporaryDir dir;
  Display *display = nullptr;
  Window owner = None;
  Atom selection, timestamp, targets, files, image, text;
  QByteArray uri;
  QByteArray png;
  int requests = 0;
  int imageRequests = 0;
  enum class Offer { Picture, Files, Stall, Text, NativeImage };
  Offer offer = Offer::Picture;

  //! Answer queued X requests, optionally simulating an unresponsive owner.
  void serve()
  {
    while (XPending(display)) {
      XEvent e{};
      XNextEvent(display, &e);
      if (e.type != SelectionRequest)
        continue;
      ++requests;
      if (offer == Offer::Stall)
        continue;
      const auto &r = e.xselectionrequest;
      XEvent reply{};
      reply.xselection = {SelectionNotify, 0, False, display, r.requestor, r.selection, r.target, r.property, r.time};
      const auto put = [&](Atom type, int format, const void *bytes, int count) {
        XChangeProperty(display, r.requestor, r.property, type, format, PropModeReplace,
                        static_cast<const unsigned char *>(bytes), count);
      };
      if (r.target == timestamp) {
        const unsigned long time = 123;
        put(XA_INTEGER, 32, &time, 1);
      } else if (r.target == targets) {
        // Put the useful type at the end to catch LP64 TARGETS truncation.
        const Atom types[] = {timestamp, targets, image, files};
        const Atom plain[] = {timestamp, targets, text};
        if (offer == Offer::Text)
          put(XA_ATOM, 32, plain, 3);
        else
          put(XA_ATOM, 32, types, offer == Offer::NativeImage ? 3 : 4);
      } else if (r.target == files) {
        const auto paths = offer == Offer::Files ? uri + uri : uri;
        put(files, 8, paths.constData(), paths.size());
      } else if (r.target == image) {
        ++imageRequests;
        if (offer != Offer::NativeImage)
          continue;
        put(image, 8, png.constData(), png.size());
      } else if (r.target == text) {
        put(text, 8, "new", 3);
      } else {
        reply.xselection.property = None;
      }
      XSendEvent(display, r.requestor, False, 0, &reply);
      XFlush(display);
    }
  }

  //! Run the input-side loop until completion, continuing to serve synthetic events.
  //! @param[in,out] reader Reader under test.
  //! @return True for a new snapshot.
  bool pump(XClipboardReader &reader)
  {
    QElapsedTimer timer;
    timer.start();
    constexpr int deadlineMs = 6000;
    while (reader.busy() && timer.elapsed() < deadlineMs) {
      serve();
      if (reader.advance(display, selection))
        return true;
      QTest::qSleep(2);
    }
    return false;
  }

private Q_SLOTS:
  //! Set up an isolated X server. Never fall back to the desktop display.
  void initTestCase()
  {
    const auto path = QStandardPaths::findExecutable("Xvfb");
    if (path.isEmpty())
      QSKIP("Requires Xvfb");
    server.start(path, {"-displayfd", "1", "-noreset", "-nolisten", "tcp", "-screen", "0", "800x600x24"});
    QVERIFY(server.waitForReadyRead());
    bool ok = false;
    const int number = server.readLine().trimmed().toInt(&ok);
    QVERIFY(ok);
    display = XOpenDisplay((":" + QByteArray::number(number)).constData());
    QVERIFY(display);
    owner = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
    selection = XInternAtom(display, "CLIPBOARD", False);
    timestamp = XInternAtom(display, "TIMESTAMP", False);
    targets = XInternAtom(display, "TARGETS", False);
    files = XInternAtom(display, "text/uri-list", False);
    image = XInternAtom(display, "image/png", False);
    text = XInternAtom(display, "UTF8_STRING", False);
    XSetSelectionOwner(display, selection, owner, CurrentTime);
    QCOMPARE(XGetSelectionOwner(display, selection), owner);
    const auto name = dir.filePath("test image.png");
    QImage sample(320, 240, QImage::Format_RGB32);
    sample.fill(Qt::red);
    QVERIFY(sample.save(name));
    QFile file(name);
    QVERIFY(file.open(QIODevice::ReadOnly));
    png = file.readAll();
    uri = QUrl::fromLocalFile(name).toEncoded() + "\r\n";
  }

  //! Read a mixed offer as a bitmap only when running the synthetic WeChat owner.
  void imageOrFile()
  {
    XClipboardReader reader(DisplayString(display), kClipboardClipboard);
    imageRequests = 0;
    offer = Offer::Picture;
    reader.request(owner, true);
    QVERIFY(pump(reader));
    QCOMPARE(imageRequests, 0);
    if (QCoreApplication::applicationName() == "wechat") {
      QVERIFY(reader.files().empty());
      Clipboard result;
      QVERIFY(reader.copy(owner, &result));
      QVERIFY(result.open(0));
      QVERIFY(!result.has(IClipboard::Format::Files));
      QCOMPARE(result.get(IClipboard::Format::Bitmap), deskflow::ClipboardImage::pngToDib(png.toStdString()));
      result.close();
    } else {
      QVERIFY(!reader.files().empty());
    }
    offer = Offer::Files;
    reader.request(owner, true);
    QVERIFY(pump(reader));
    QVERIFY(!reader.files().empty());
    QCOMPARE(imageRequests, 0);
  }

  //! Verify native PNGs remain supported without local paths.
  void nativeBitmap()
  {
    XClipboardReader reader(DisplayString(display), kClipboardClipboard);
    offer = Offer::NativeImage;
    imageRequests = 0;
    reader.request(owner, true);
    QVERIFY(pump(reader));
    QCOMPARE(imageRequests, 1);
    QVERIFY(reader.wire().size() > static_cast<size_t>(png.size()));
  }

  //! An owner timeout must not block input, probe every format or prevent a new copy.
  void stalledOwner()
  {
    XClipboardReader reader(DisplayString(display), kClipboardClipboard);
    requests = 0;
    offer = Offer::Stall;
    reader.request(owner, true);
    QVERIFY(!pump(reader));
    QCOMPARE(requests, 2);
    reader.request(owner, false);
    QVERIFY(!reader.busy());
    offer = Offer::Text;
    reader.request(owner, true);
    QVERIFY(pump(reader));
    QVERIFY(reader.wire().ends_with("new"));
    reader.request(None, true);
    Clipboard stale;
    QVERIFY(!reader.copy(owner, &stale));
  }

  //! Supersede in-flight work on the same owner window.
  void newerCopyWins()
  {
    XClipboardReader reader(DisplayString(display), kClipboardClipboard);
    reader.request(owner, true);
    QTest::qSleep(40);
    QVERIFY(!reader.advance(display, selection));
    offer = Offer::Picture;
    reader.request(owner, true);
    offer = Offer::Text;
    QVERIFY(pump(reader));
    QVERIFY(reader.wire().ends_with("new"));
    QVERIFY(reader.files().empty());
  }

  //! Release only the private display and its server.
  void cleanupTestCase()
  {
    if (display)
      XCloseDisplay(display);
    if (server.state() != QProcess::NotRunning) {
      server.terminate();
      QVERIFY(server.waitForFinished());
    }
  }
};

//! Run selection tests with Xlib thread support initialized before any X clients.
//! @param[in] argc Argument count.
//! @param[in] argv Qt Test options.
//! @return Qt Test exit status.
int main(int argc, char **argv)
{
  XInitThreads();
  QCoreApplication app(argc, argv);
  Arch arch;
  arch.init();
  Log log;
  XClipboardReaderTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "XClipboardReaderTests.moc"
