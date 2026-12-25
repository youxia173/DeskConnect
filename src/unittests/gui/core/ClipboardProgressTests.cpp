// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "deskflow/ClipboardProgressTracker.h"
#include "gui/widgets/ClipboardProgressPopup.h"

#include <QApplication>
#include <QLabel>
#include <QProgressBar>
#include <QTest>

using deskflow::ClipboardProgress;
using deskflow::ClipboardProgressTracker;

class ClipboardProgressTests : public QObject
{
  Q_OBJECT

  static constexpr qint64 size = 37454452;
  static inline QList<ClipboardProgress> samples;

private Q_SLOTS:
  //! Isolate the core reporter from any GUI process during tests.
  void init()
  {
    samples.clear();
    ClipboardProgressTracker::report = [](const ClipboardProgress &sample) { samples << sample; };
  }

  //! Clear the test sink between cases.
  void cleanup()
  {
    ClipboardProgressTracker::report = nullptr;
  }

  //! Validate IPC parsing, including interrupted transfers and invalid byte counts.
  void ipc()
  {
    const ClipboardProgress sample{9, false, ClipboardProgress::interrupted, size};
    const auto decoded = ClipboardProgress::fromIpc(sample.toIpc());
    QVERIFY(decoded);
    QCOMPARE(decoded->token, sample.token);
    QCOMPARE(decoded->sending, sample.sending);
    QCOMPARE(decoded->done, sample.done);
    QCOMPARE(decoded->total, sample.total);
    for (auto invalid : {"1|0|x|10", "1|0|11|10", "0|0|0|20", "1|1|0|0", "1|1|-2|20", "1|5|1|2", "1|0|1"})
      QVERIFY(!ClipboardProgress::fromIpc(invalid));
  }

  //! Check size gating, pacing, end markers and interruption on owner destruction.
  void lifecycle()
  {
    QVERIFY(!ClipboardProgressTracker::start(kClipboardSelection, true, size));
    QVERIFY(!ClipboardProgressTracker::start(kClipboardClipboard, true, 1024 * 1024 - 1));
    QVERIFY(samples.isEmpty());
    auto transfer = ClipboardProgressTracker::start(kClipboardClipboard, true, size);
    QVERIFY(transfer);
    QCOMPARE(samples.size(), 1);
    QCOMPARE(samples.first().done, 0);
    QTest::qWait(150);
    transfer->advance(size / 2);
    transfer->advance(size);
    QCOMPARE(samples.size(), 2);
    QCOMPARE(samples.last().done, size / 2);
    transfer->finish();
    transfer.reset();
    QCOMPARE(samples.size(), 3);
    QCOMPARE(samples.last().done, size);
    auto incoming = ClipboardProgressTracker::start(kClipboardClipboard, false, size);
    incoming.reset();
    QCOMPARE(samples.size(), 5);
    QVERIFY(samples.first().token != samples.last().token);
    QCOMPARE(samples.last().done, ClipboardProgress::interrupted);
    QVERIFY(!samples.last().sending);
  }

  //! A hidden main window must not prevent a click-through, non-activating indicator.
  void popup()
  {
    QWidget hidden;
    ClipboardProgressPopup popup(&hidden);
    QVERIFY(popup.testAttribute(Qt::WA_ShowWithoutActivating));
    QVERIFY(popup.windowFlags().testFlag(Qt::WindowTransparentForInput));
    QVERIFY(popup.windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    popup.updateProgress({1, true, 0, size});
    popup.updateProgress({1, true, size, size});
    QTest::qWait(450);
    QVERIFY(!popup.isVisible());
    popup.updateProgress({2, true, 0, size});
    popup.updateProgress({2, true, size / 2, size});
    QTRY_VERIFY(popup.isVisible());
    auto *bar = popup.findChild<QProgressBar *>();
    QVERIFY(bar);
    QCOMPARE(bar->value(), 50);
    QVERIFY(!hidden.isVisible());
    popup.updateProgress({3, false, 0, size});
    popup.updateProgress({2, true, size, size});
    QCOMPARE(bar->value(), 0);
    popup.updateProgress({3, false, size, size});
    QCOMPARE(bar->value(), 100);
    QTRY_VERIFY(!popup.isVisible());
    popup.updateProgress({4, true, 0, size});
    popup.updateProgress({4, true, ClipboardProgress::interrupted, size});
    QVERIFY(popup.isVisible());
    QCOMPARE(bar->value(), 0);
    popup.reset();
    QVERIFY(!popup.isVisible());
  }
};

QTEST_MAIN(ClipboardProgressTests)
#include "ClipboardProgressTests.moc"
