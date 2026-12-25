/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "StatusBar.h"
#include "LatencyLabel.h"
#include "common/Constants.h"
#include "common/Settings.h"

#include <QEvent>
#include <QLabel>
#include <QPushButton>
#include <QTimer>

StatusBar::StatusBar(QWidget *parent)
    : QStatusBar{parent},
      m_btnFingerprint{new QPushButton(this)},
      m_lblSecurityIcon{new QLabel(this)},
      m_lblStatus{new QLabel(this)},
      m_inputLatency{new QLabel(this)},
      m_inputPeak{new QLabel(this)},
      m_inputWait{new QLabel(this)},
      m_latencyExpiry{new QTimer(this)},
      m_btnUpdate{new QPushButton(this)},
      m_retryTimer{new QTimer(this)}
{
  static const auto btnHeight = height() - 2;
  static const auto btnSize = QSize(btnHeight, btnHeight);
  static const auto iconSize = QSize(fontMetrics().height() + 2, fontMetrics().height() + 2);

  m_btnFingerprint->setFlat(true);
  m_btnFingerprint->setIcon(QIcon::fromTheme(QStringLiteral("fingerprint")));
  m_btnFingerprint->setFixedSize(btnSize);
  m_btnFingerprint->setIconSize(iconSize);
  insertPermanentWidget(0, m_btnFingerprint);
  connect(m_btnFingerprint, &QPushButton::clicked, this, &StatusBar::requestShowMyFingerprints);

  m_lblSecurityIcon->setVisible(false);
  m_lblSecurityIcon->setFixedSize(iconSize);
  m_lblSecurityIcon->setScaledContents(true);
  insertPermanentWidget(1, m_lblSecurityIcon);

  m_lblStatus->setText(tr("%1 is not running").arg(kAppName));
  m_lblStatus->setMinimumWidth(0);
  m_lblStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  insertPermanentWidget(2, m_lblStatus, 1);

  m_inputLatency->setObjectName("inputLatency");
  m_inputPeak->setObjectName("inputPeak");
  m_inputWait->setObjectName("inputWait");
  for (auto *label : {m_inputLatency, m_inputPeak, m_inputWait}) {
    label->setTextFormat(Qt::PlainText);
    label->setAlignment(Qt::AlignCenter);
    label->hide();
    addPermanentWidget(label);
  }
  m_latencyExpiry->setSingleShot(true);
  m_latencyExpiry->setInterval(2000);
  connect(m_latencyExpiry, &QTimer::timeout, this, [this] { setInputLatency({}); });

  m_btnUpdate->setVisible(false);
  m_btnUpdate->setFlat(true);
  m_btnUpdate->setLayoutDirection(Qt::RightToLeft);
  m_btnUpdate->setIcon(QIcon::fromTheme(QStringLiteral("software-updates-release")));
  m_btnUpdate->setFixedHeight(btnHeight);
  m_btnUpdate->setIconSize(iconSize);
  addPermanentWidget(m_btnUpdate);
  connect(m_btnUpdate, &QPushButton::clicked, this, &StatusBar::requestUpdateVersion);

  m_retryTimer->setInterval(1000);
  m_retryTimer->setSingleShot(false);
  connect(m_retryTimer, &QTimer::timeout, this, &StatusBar::updateTimerLabel);

  updateText();
  adjustSize();
}

void StatusBar::setInputLatency(const deskflow::InputLatency &sample)
{
  using Source = deskflow::InputLatency::Source;
  if (m_inputLatency->isHidden())
    return;
  if (!sample.current) {
    m_latencyExpiry->stop();
    setLatencyColor(m_inputLatency, -1);
    m_inputLatency->setText(tr("键鼠 P95 --"));
    m_inputPeak->hide();
    m_inputWait->hide();
    m_inputLatency->setToolTip(tr("等待键鼠连接采样"));
    return;
  }

  m_latencyExpiry->start();
  const auto ms = [](qint64 us) { return us / 1000 + (us % 1000 != 0); };
  const auto duration = [&](qint64 us) {
    return us > 0 && us < 1000 ? tr("<1 ms") : tr("%1 ms").arg(ms(us));
  };
  const bool waiting = sample.source == Source::Waiting;
  const bool tcp = sample.source == Source::Tcp;
  // Only completed samples enter the window. Keep an outstanding probe separate.
  const bool snapshot = tcp && !sample.p95;
  const qint64 primary = snapshot ? sample.current : sample.p95;
  const QString caption = snapshot ? tr("TCP 往返 %1") : tcp ? tr("TCP P95 %1") : tr("键鼠 P95 %1");
  m_inputLatency->setText(caption.arg(primary ? duration(primary) : QStringLiteral("--")));
  setLatencyColor(m_inputLatency, primary ? ms(primary) : -1);

  m_inputPeak->setVisible(sample.peak > 0);
  if (sample.peak) {
    m_inputPeak->setText(tr("峰值 %1").arg(duration(sample.peak)));
    setLatencyColor(m_inputPeak, ms(sample.peak));
  }
  m_inputWait->setVisible(waiting);
  if (waiting) {
    m_inputWait->setText(tr("等待 ≥%1 ms").arg(sample.current / 1000));
    setLatencyColor(m_inputWait, sample.current / 1000);
  }

  QString details = tcp ? tr("TCP 往返估计值，未测量主机应用处理时间。")
                        : tr("键鼠通道应用层往返，每 150 ms 探测一次，不含显示器刷新。");
  details += waiting ? tr("\n本次探测已等待 ≥%1 ms，尚未计入统计。").arg(sample.current / 1000)
                     : tr("\n当前往返 %1").arg(duration(sample.current));
  if (sample.peak) {
    details += tr("\n最近 5 秒  P95 %1 · 峰值 %2").arg(duration(sample.p95), duration(sample.peak));
    if (sample.average)
      details += tr("\n平均 %1").arg(duration(sample.average));
    details += tr(" · 抖动 %1").arg(duration(sample.jitter));
  }
  details += tr("\n本机输入处理峰值 %1 · 定时器延后峰值 %2").arg(duration(sample.dispatch), duration(sample.timerLag));
  details += tr("\n各项独立变色，≤50 ms 绿色，51–100 ms 黄色，>100 ms 红色。");
  for (auto *label : {m_inputLatency, m_inputPeak, m_inputWait})
    label->setToolTip(details);
}

// clang-format off
void StatusBar::setStatus(ConnectionState connectionState, ProcessState processState, bool isServer)
{
  const bool showLatency = !isServer && processState == ProcessState::Started &&
                           connectionState == ConnectionState::Connected &&
                           !Settings::value(Settings::Bluetooth::Enabled).toBool();
  if (showLatency && m_inputLatency->isHidden()) {
    m_inputLatency->show();
    setInputLatency({});
  } else if (!showLatency) {
    m_latencyExpiry->stop();
    m_inputLatency->hide();
    m_inputPeak->hide();
    m_inputWait->hide();
  }
  if (m_retryTimer->isActive())
    m_retryTimer->stop();
  setSecurityIconVisible(false);
  switch (processState) {
    using enum ProcessState;
    case Starting:
      m_connectionInterval = -1;
      m_lblStatus->setText(tr("%1 is starting...").arg(kAppName));
      break;

    case RetryPending:
      m_connectionInterval = -1;
      m_lblStatus->setText(tr("%1 will retry in a moment...").arg(kAppName));
      break;

    case Stopping:
        m_connectionInterval = -1;
      m_lblStatus->setText(tr("%1 is stopping...").arg(kAppName));
      break;

    case Stopped:
      m_connectionInterval = -1;
      m_lblStatus->setText(tr("%1 is not running").arg(kAppName));
      break;

    case Started: {
      switch (connectionState) {
        using enum ConnectionState;

        case Listening: {
          if (isServer) {
            setSecurityIconVisible(true);
            m_lblStatus->setText(tr("%1 is waiting for clients").arg(kAppName));
          }
          break;
        }

        case Connecting:
          updateTimerLabel();
          if (Settings::value(Settings::Client::DynamicConnectionRetry).toBool())
            m_retryTimer->start();
          break;

        case Connected: {
          setSecurityIconVisible(true);
          m_connectionInterval = -1;
          if (!isServer) {
            m_lblStatus->setText(tr("%1 is connected as client of %2")
                                     .arg(kAppName, Settings::value(Settings::Client::RemoteHost).toString()));
          }
          break;
        }

        case Disconnected:
          m_lblStatus->setText(tr("%1 is disconnected").arg(kAppName));
          m_connectionInterval = -1;
          break;
      }
    }
  }
}
// clang-format on
void StatusBar::setServerClients(const QStringList &clients)
{
  if (clients.isEmpty()) {
    m_lblStatus->setText(tr("%1 is waiting for clients").arg(kAppName));
    m_lblStatus->setToolTip("");
    return;
  }
  const auto clientCount = static_cast<int>(clients.size());
  static const auto comma = QStringLiteral(", ");
  static const auto newLine = QStringLiteral("\n");
  //: Shown when in server mode and at least 1 client is connected
  //: %1 is replaced by the app name
  //: %2 will be a list of at least one client
  //: %n will be replaced by the number of clients (n is >=1), it is not requried to be in the translation
  const auto text = tr("%1 is connected, with %n client(s): %2", "", clientCount).arg(kAppName, clients.join(comma));
  m_lblStatus->setText(text);

  const auto toolTipString = clientCount == 1 ? "" : tr("Clients:\n %1").arg(clients.join(newLine));
  m_lblStatus->setToolTip(toolTipString);
}

void StatusBar::setSecurityIconVisible(bool visible)
{
  m_lblSecurityIcon->setVisible(visible);
}

void StatusBar::setConnectionInterval(int newInterval)
{
  m_connectionInterval = newInterval;
}

bool StatusBar::securityIconVisible() const
{
  return m_lblSecurityIcon->isVisible();
}

void StatusBar::setBtnFingerprintVisible(bool visible)
{
  m_btnFingerprint->setVisible(visible);
}

void StatusBar::updateFound(const QString &version)
{
  m_btnUpdate->setVisible(!version.isEmpty());
  m_btnUpdate->setText(tr("发现新版本 v%1").arg(version));
  m_btnUpdate->setToolTip(tr("A new version v%1 is available").arg(version));
}

void StatusBar::changeEvent(QEvent *e)
{
  QStatusBar::changeEvent(e);
  if (e->type() == QEvent::LanguageChange)
    updateText();
}

void StatusBar::updateText()
{
  m_btnFingerprint->setToolTip(tr("View local fingerprint"));
  m_btnUpdate->setText(tr("Update available"));
  setSecurityLevel(m_securityLevel);
}

void StatusBar::updateTimerLabel()
{
  QString text;
  if (m_connectionInterval < 2 || !Settings::value(Settings::Client::DynamicConnectionRetry).toBool()) {
    text = tr("%1 is connecting...").arg(kAppName);
  } else {
    text = tr("%1 is waiting %2 seconds before the next retry").arg(kAppName, QString::number(m_connectionInterval));
    m_connectionInterval--;
  }
  m_lblStatus->setText(text);
}

void StatusBar::setSecurityIcon(bool encrypted)
{
  const auto icon = QIcon::fromTheme(encrypted ? QIcon::ThemeIcon::SecurityHigh : QIcon::ThemeIcon::SecurityLow);
  m_lblSecurityIcon->setPixmap(icon.pixmap(QSize(32, 32)));
  m_encrypted = encrypted;
  setSecurityLevel(m_securityLevel);
}

void StatusBar::setSecurityLevel(const QString &securityLevel)
{
  m_securityLevel = securityLevel;
  const auto txt = m_encrypted ? tr("%1 Encryption Enabled").arg(m_securityLevel) : tr("Encryption Disabled");
  m_lblSecurityIcon->setToolTip(txt);
}
