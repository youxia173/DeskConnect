// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ClipboardProgressPopup.h"

#include <QApplication>
#include <QCursor>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QScreen>
#include <QVBoxLayout>

namespace {
constexpr int showDelayMs = 350;
constexpr int staleTimeoutMs = 60000;
constexpr int dismissDelayMs = 2500;
constexpr int screenMargin = 24;
constexpr double bytesPerMiB = 1024.0 * 1024.0;
} // namespace

ClipboardProgressPopup::ClipboardProgressPopup(QWidget *parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput),
      m_title(new QLabel(this)), m_percent(new QLabel(this)), m_detail(new QLabel(this)),
      m_bar(new QProgressBar(this))
{
  setAttribute(Qt::WA_ShowWithoutActivating);
  setAttribute(Qt::WA_TransparentForMouseEvents);
  setAttribute(Qt::WA_QuitOnClose, false);
  setAttribute(Qt::WA_TranslucentBackground);
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  auto *card = new QWidget(this);
  card->setObjectName(QStringLiteral("clipboardCard"));
  card->setStyleSheet(QStringLiteral(
      "#clipboardCard { background: #182433; border: 1px solid #40526a; border-radius: 12px; }"
      "QLabel { background: transparent; color: #f2f6fc; font-weight: 600; }"
      "QLabel#detail { color: #bccde1; font-weight: 400; }"
      "QLabel#percent { color: #6ce5cc; }"
      "QProgressBar { background: #36475d; border: none; border-radius: 3px; }"
      "QProgressBar::chunk { background: #56d9bf; border-radius: 3px; }"));
  layout->addWidget(card);
  auto *body = new QVBoxLayout(card);
  body->setContentsMargins(18, 14, 18, 14);
  body->setSpacing(9);
  auto *header = new QHBoxLayout;
  header->addWidget(m_title, 1);
  header->addWidget(m_percent);
  body->addLayout(header);
  m_percent->setObjectName(QStringLiteral("percent"));
  m_detail->setObjectName(QStringLiteral("detail"));
  m_bar->setTextVisible(false);
  m_bar->setRange(0, 100);
  m_bar->setFixedHeight(6);
  body->addWidget(m_bar);
  body->addWidget(m_detail);
  setMinimumWidth(320);

  m_delay.setSingleShot(true);
  m_timeout.setSingleShot(true);
  connect(&m_delay, &QTimer::timeout, this, &ClipboardProgressPopup::reveal);
  connect(&m_timeout, &QTimer::timeout, this, [this] {
    if (m_token)
      finish(true);
    else
      hide();
  });
}

//! Anchor to the current monitor once, without following pointer motion or requesting focus.
void ClipboardProgressPopup::reveal()
{
  auto *screen = QApplication::screenAt(QCursor::pos());
  if (!screen)
    screen = QApplication::primaryScreen();
  if (!screen)
    return;
  const auto area = screen->availableGeometry();
  adjustSize();
  move(area.right() - width() - screenMargin, area.bottom() - height() - screenMargin);
  show();
}

void ClipboardProgressPopup::updateProgress(const deskflow::ClipboardProgress &sample)
{
  if (sample.done == 0) {
    m_token = sample.token;
    m_sending = sample.sending;
    m_title->setText(m_sending ? tr("Sending clipboard") : tr("Receiving clipboard"));
    if (!isVisible())
      m_delay.start(showDelayMs);
  }
  if (sample.token != m_token)
    return;
  if (sample.done == deskflow::ClipboardProgress::interrupted) {
    finish(true);
    return;
  }

  const int percent = sample.done == sample.total ? 100 : qMin(99, int(100.0 * sample.done / sample.total));
  m_bar->setValue(percent);
  m_percent->setText(QStringLiteral("%1%").arg(percent));
  m_detail->setText(QStringLiteral("%1 / %2 MiB")
                        .arg(sample.done / bytesPerMiB, 0, 'f', 1)
                        .arg(sample.total / bytesPerMiB, 0, 'f', 1));
  if (sample.done == sample.total)
    finish(false);
  else
    m_timeout.start(staleTimeoutMs);
}

/**
 * Close silently for quick transfers, otherwise show the outcome briefly.
 * @param[in] interrupted True on an error, cancellation or prolonged inactivity.
 */
void ClipboardProgressPopup::finish(bool interrupted)
{
  m_delay.stop();
  m_token = 0;
  if (!isVisible() && !interrupted)
    return;
  m_title->setText(interrupted ? tr("Clipboard transfer interrupted")
                               : (m_sending ? tr("Clipboard sent") : tr("Clipboard received")));
  m_detail->setText(interrupted ? tr("Copy again to retry") : tr("If needed, paste again"));
  if (!isVisible())
    reveal();
  m_timeout.start(dismissDelayMs);
}

void ClipboardProgressPopup::reset()
{
  m_token = 0;
  m_delay.stop();
  m_timeout.stop();
  hide();
}
