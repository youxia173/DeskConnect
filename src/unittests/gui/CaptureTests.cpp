// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "gui/capture/Canvas.h"
#include "gui/capture/Shortcuts.h"
#ifdef Q_OS_WIN
#include "gui/capture/GameKey.h"
#include <QAction>
#include <windows.h>
#endif
#include "platform/ClipboardImage.h"
#include <QBuffer>
#include <QClipboard>
#include <QInputDialog>
#include <QPushButton>
#include <QTest>
#include <QTimer>

class CaptureTests : public QObject
{
  Q_OBJECT
  static QImage source()
  {
    QImage img(1600, 1200, QImage::Format_RGB32);
    for (int y = 0; y < img.height(); ++y)
      for (int x = 0; x < img.width(); ++x)
        img.setPixel(x, y, qRgb(x % 255, y % 255, (x + y) % 255));
    return img;
  }
  static void drag(QWidget *w, QPoint start, QPoint end)
  {
    QTest::mousePress(w, Qt::LeftButton, {}, start);
    QTest::mouseMove(w, end);
    QTest::mouseRelease(w, Qt::LeftButton, {}, end);
  }
private Q_SLOTS:
  void windowSelection()
  {
    const auto image = source();
    const QRect front(100, 80, 240, 180);
    capture::Canvas canvas(image, QRect(0, 0, 800, 600));
    canvas.setWindowTargets({front, QRect(180, 120, 420, 300)}, {200, 140});
    canvas.show();
    QVERIFY(canvas.result().isNull());
    QTest::mouseClick(&canvas, Qt::LeftButton, {}, QPoint(200, 140));
    QCOMPARE(canvas.result().size(), QSize(480, 360));
    QCOMPARE(canvas.result().pixel(0, 0), image.pixel(200, 160));
    QTest::mouseClick(&canvas, Qt::RightButton, {}, QPoint(200, 140));
    QTest::mouseClick(&canvas, Qt::LeftButton, {}, QPoint(97, 140));
    QCOMPARE(canvas.result().size(), QSize(480, 360));
    QTest::mouseClick(&canvas, Qt::RightButton, {}, QPoint(200, 140));
    drag(&canvas, {150, 150}, {249, 229});
    QCOMPARE(canvas.result().size(), QSize(200, 160));
    QTest::mouseClick(&canvas, Qt::RightButton, {}, QPoint(150, 150));
    drag(&canvas, {10, 10}, {89, 69});
    QCOMPARE(canvas.result().size(), QSize(160, 120));
  }

  void reassignPrintScreen()
  {
    capture::ShortcutEdit edit;
    edit.setKeySequence(QKeySequence("F4"));
    edit.show();
    edit.setFocus();
    QCoreApplication::processEvents();
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Print, Qt::NoModifier);
    QApplication::sendEvent(&edit, &release);
    QCOMPARE(edit.keySequence(), QKeySequence(Qt::Key_Print));
    QTest::keyClick(&edit, Qt::Key_F4);
    QCOMPARE(edit.keySequence(), QKeySequence("F4"));
#ifdef Q_OS_WIN
    MSG message{};
    message.message = WM_HOTKEY;
    message.wParam = 0x4d32;
    if (edit.nativeEventFilter("windows_dispatcher_MSG", &message, nullptr)) {
      QCOMPARE(edit.keySequence(), QKeySequence(Qt::Key_Print));
      edit.releasePrint();
      QVERIFY(!edit.nativeEventFilter("windows_dispatcher_MSG", &message, nullptr));
    }
#endif
    QTest::keyClick(&edit, Qt::Key_Print);
    QCOMPARE(edit.keySequence(), QKeySequence(Qt::Key_Print));
  }

#ifdef Q_OS_WIN
  void gameModePreference()
  {
    for (bool enabled : {false, true}) {
      QWidget window;
      QAction action(&window);
      capture::Shortcuts shortcuts(&window, [](int) {});
      shortcuts.setupGameMode(&action, enabled);
      QCOMPARE(action.isChecked(), enabled);
      if (enabled)
        action.trigger();
      QVERIFY(!action.isChecked());
    }
  }
#endif
  void shortcuts()
  {
    QWidget window;
    int invoked = -1;
    capture::Shortcuts keys(&window, [&](int i) { invoked = i; });
    capture::Keys pair{QKeySequence("Ctrl+Alt+Shift+F7"), QKeySequence("Ctrl+Alt+Shift+F8")};
    QVERIFY(keys.bind(pair));
#ifdef Q_OS_WIN
    MSG message{};
    QVERIFY(gameKey::valid(VK_SNAPSHOT, 0));
    QVERIFY(gameKey::valid(VK_F10, 0));
    QVERIFY(gameKey::valid('A', MOD_CONTROL | MOD_ALT));
    QVERIFY(!gameKey::valid('A', 0));
    QVERIFY(!gameKey::valid('A', MOD_SHIFT));
    QVERIFY(!gameKey::valid(VK_RETURN, 0));
    message.message = WM_HOTKEY;
    message.wParam = 0x4d31;
    QVERIFY(keys.nativeEventFilter("windows_dispatcher_MSG", &message, nullptr));
    QTRY_COMPARE(invoked, 1);
    keys.clear();
    const QKeySequence print(Qt::Key_Print);
    QCOMPARE(QKeySequence::fromString(print.toString(QKeySequence::PortableText), QKeySequence::PortableText), print);
    if (keys.bind({print, {}})) {
      message.wParam = 0x4d30;
      QVERIFY(keys.nativeEventFilter("windows_dispatcher_MSG", &message, nullptr));
      QTRY_COMPARE(invoked, 0);
      keys.clear();
    }
    QVERIFY(!keys.nativeEventFilter("windows_dispatcher_MSG", &message, nullptr));
    QVERIFY(!keys.bind({QKeySequence("A"), {}}));
#endif
    keys.clear();
    QVERIFY(keys.bind(pair));
  }
  void cancel()
  {
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Only modify the in-memory clipboard");
    auto *c = new capture::Canvas(source(), QRect(0, 0, 800, 600));
    c->show();
    QApplication::clipboard()->setText("before");
    drag(c, {100, 100}, {450, 310});
    QTest::keyClick(c, Qt::Key_Escape);
    QVERIFY(!c->isVisible());
    QCOMPARE(QApplication::clipboard()->text(), QString("before"));
  }
  void iconToolbar()
  {
    for (int width : {480, 800}) {
      capture::Canvas c(source(), QRect(0, 0, width, 600));
      c.show();
      drag(&c, {40, 40}, {430, 320});
      auto *bar = c.findChild<QWidget *>("snipTools");
      QVERIFY(bar && bar->isVisible());
      QVERIFY(c.rect().contains(bar->geometry()));
      auto buttons = bar->findChildren<QPushButton *>();
      QCOMPARE(buttons.size(), 16);
      for (auto *button : buttons) {
        QVERIFY(!button->icon().isNull());
        QVERIFY(button->text().isEmpty());
        QVERIFY(!button->accessibleName().isEmpty());
        QVERIFY(!button->toolTip().isEmpty());
        QVERIFY(bar->rect().contains(button->geometry()));
      }
      auto it = std::find_if(buttons.begin(), buttons.end(), [](auto *b) { return b->accessibleName() == "撤销"; });
      QVERIFY(it != buttons.end());
      auto *undo = *it;
      QVERIFY(!undo->isEnabled());
      drag(&c, {80, 80}, {190, 160});
      QVERIFY(undo->isEnabled());
      undo->click();
      QVERIFY(!undo->isEnabled());
    }
  }
  void tools()
  {
    auto img = source();
    capture::Canvas c(img, QRect(0, 0, 800, 600));
    c.show();
    drag(&c, {80, 80}, {479, 319});
    const auto initial = c.result();
    QCOMPARE(initial.size(), QSize(800, 480));
    QCOMPARE(initial.pixel(0, 0), img.pixel(160, 160));
    for (auto title : {"直线", "画笔", "矩形", "椭圆", "箭头", "马赛克", "文字"}) {
      auto list = c.findChildren<QPushButton *>();
      auto it = std::find_if(list.begin(), list.end(), [&](auto *b) { return b->accessibleName() == title; });
      QVERIFY(it != list.end());
      (*it)->click();
      if (QString(title) == "文字") {
        QTimer::singleShot(0, [] {
          auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
          if (dialog) {
            dialog->setTextValue("DeskConnect 测试");
            dialog->accept();
          }
        });
        QTest::mouseClick(&c, Qt::LeftButton, {}, QPoint(105, 120));
      } else
        drag(&c, {105, 120}, {305, 230});
      const auto changed = c.result();
      QVERIFY2(changed != initial, title);
      QTest::keyClick(&c, Qt::Key_Z, Qt::ControlModifier);
      QCOMPARE(c.result(), initial);
      QTest::keySequence(&c, QKeySequence(QKeySequence::Redo));
      QCOMPARE(c.result(), changed);
      QTest::keyClick(&c, Qt::Key_Z, Qt::ControlModifier);
    }
  }
  void clipboardRoundtrip()
  {
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Only modify the in-memory clipboard");
    auto img = source();
    auto *c = new capture::Canvas(img, QRect(-800, 0, 800, 600));
    c->show();
    QApplication::clipboard()->setText("unchanged");
    drag(c, {479, 319}, {80, 80});
    drag(c, {90, 130}, {215, 212});
    QCOMPARE(QApplication::clipboard()->text(), QString("unchanged"));
    auto edited = c->result();
    QTest::keyClick(c, Qt::Key_Return);
    auto copied = QApplication::clipboard()->image();
    QCOMPARE(copied, edited);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(copied.save(&buffer, "PNG"));
    auto dib = deskflow::ClipboardImage::pngToDib(png.toStdString());
    QVERIFY(!dib.empty());
    auto remote = QImage::fromData(QByteArray::fromStdString(deskflow::ClipboardImage::dibToPng(dib)));
    QCOMPARE(remote.convertToFormat(QImage::Format_RGB32), edited.convertToFormat(QImage::Format_RGB32));
  }
  void pinAndCancel()
  {
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Only modify the in-memory clipboard");
    auto *c = new capture::Canvas(source(), QRect(0, 0, 800, 600));
    c->show();
    QApplication::clipboard()->setText("unchanged");
    QTest::keyClick(c, Qt::Key_A, Qt::ControlModifier);
    auto img = c->result();
    QTest::keyClick(c, Qt::Key_P);
    QCOMPARE(QApplication::clipboard()->text(), QString("unchanged"));
    for (auto *w : QApplication::topLevelWidgets()) {
      if (w != c && w->isVisible() && (w->windowFlags() & Qt::WindowStaysOnTopHint)) {
        QTest::keyClick(w, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->image(), img);
        QTest::keyClick(w, Qt::Key_Escape);
        QVERIFY(!w->isVisible());
        return;
      }
    }
    QFAIL("pin missing");
  }
};
QTEST_MAIN(CaptureTests)
#include "CaptureTests.moc"
