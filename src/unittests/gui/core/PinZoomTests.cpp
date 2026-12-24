// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "gui/capture/Canvas.h"
#include <QApplication>
#include <QTest>
#include <QWheelEvent>
#include <memory>

class PinZoomTests : public QObject
{
  Q_OBJECT

  static std::unique_ptr<QWidget> makePin()
  {
    QImage image(301, 197, QImage::Format_RGB32);
    image.fill(Qt::darkBlue);
    return std::unique_ptr<QWidget>(capture::pin(image, {80, 60}));
  }

  static void wheel(QWidget *pin, QPointF global, QPoint angle, QPoint pixels = {}, Qt::ScrollPhase phase = Qt::NoScrollPhase)
  {
    QWheelEvent event(global - pin->pos(), global, pixels, angle, Qt::NoButton, Qt::NoModifier, phase, false);
    QApplication::sendEvent(pin, &event);
  }

private Q_SLOTS:
  void smoothAndAnchored()
  {
    auto pin = makePin();
    const auto initial = pin->geometry();
    const auto point = initial.topLeft() + QPoint(initial.width() * 3 / 4, initial.height() / 3);
    const auto finalSize = initial.size() * 1.15;
    wheel(pin.get(), point, {0, 120});
    QCOMPARE(pin->geometry(), initial);
    int previous = initial.width();
    bool intermediate = false;
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < 800 && pin->size() != finalSize) {
      QTest::qWait(5);
      QVERIFY(pin->width() >= previous && pin->width() <= finalSize.width());
      previous = pin->width();
      intermediate |= previous > initial.width() && previous < finalSize.width();
      const auto rel = point - initial.topLeft();
      const auto expected = QPointF(pin->pos()) + QPointF(rel.x() * qreal(pin->width()) / initial.width(),
                                                         rel.y() * qreal(pin->height()) / initial.height());
      QVERIFY(QLineF(expected, point).length() < 0.8);
    }
    QVERIFY(intermediate);
    QCOMPARE(pin->size(), finalSize);
    wheel(pin.get(), point, {0, -120});
    QTRY_COMPARE_WITH_TIMEOUT(pin->geometry(), initial, 800);
  }

  void precisionAndReversal()
  {
    auto pin = makePin();
    const auto initial = pin->geometry();
    const auto point = initial.center();
    wheel(pin.get(), point, {120, 0});
    wheel(pin.get(), point, {}, {}, Qt::ScrollEnd);
    QTest::qWait(180);
    QCOMPARE(pin->geometry(), initial);
    for (int i = 0; i < 8; ++i)
      wheel(pin.get(), point, {0, 15});
    QTRY_COMPARE_WITH_TIMEOUT(pin->size(), initial.size() * 1.15, 800);
    for (int i = 0; i < 10; ++i)
      wheel(pin.get(), point, {0, -120}, {0, -10}, Qt::ScrollUpdate);
    QTRY_COMPARE_WITH_TIMEOUT(pin->geometry(), initial, 800);
    for (int i = 0; i < 25; ++i) {
      wheel(pin.get(), point, {0, 240});
      wheel(pin.get(), point, {0, -240});
    }
    QTest::qWait(200);
    QCOMPARE(pin->geometry(), initial);
  }

  void dragStopsZoom()
  {
    auto pin = makePin();
    const auto point = pin->rect().center();
    wheel(pin.get(), pin->mapToGlobal(point), {0, 360});
    QTest::qWait(40);
    QTest::mousePress(pin.get(), Qt::LeftButton, Qt::NoModifier, point);
    const auto stopped = pin->geometry();
    QTest::qWait(250);
    QCOMPARE(pin->geometry(), stopped);
    QTest::mouseRelease(pin.get(), Qt::LeftButton, Qt::NoModifier, point);
  }
};

QTEST_MAIN(PinZoomTests)
#include "PinZoomTests.moc"
