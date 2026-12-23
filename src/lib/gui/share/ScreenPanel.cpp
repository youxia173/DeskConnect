// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "ScreenPanel.h"
#include "ShareQuality.h"
#include "WebShare.h"
#ifdef DC_SHARE_PORTAL
#include "PortalScreen.h"
#endif
#include "common/Settings.h"
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFile>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonDocument>
#include <QLabel>
#include <QKeySequenceEdit>
#include <QSignalBlocker>
#include "common/GameMouseKey.h"
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <QtEndian>

#ifdef Q_OS_WIN
#include <windows.h>
// The primary desktop starts at (0, 0) in physical pixels. Only thread-local
// GDI objects are used here; QScreen and widgets stay on the GUI thread.
QImage ScreenPanel::capturePrimaryDesktop()
{
  const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
  if (width <= 0 || height <= 0 || qint64(width) * height > 64000000)
    return {};
  HDC desktop = GetDC(nullptr);
  if (!desktop)
    return {};
  HDC dc = CreateCompatibleDC(desktop);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void *bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(desktop, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  QImage result;
  if (dc && bitmap && bits) {
    auto old = SelectObject(dc, bitmap);
    if (old && BitBlt(dc, 0, 0, width, height, desktop, 0, 0, SRCCOPY | CAPTUREBLT)) {
      GdiFlush();
      result = QImage(static_cast<uchar *>(bits), width, height, QImage::Format_RGB32).copy();
    }
    if (old)
      SelectObject(dc, old);
  }
  if (bitmap)
    DeleteObject(bitmap);
  if (dc)
    DeleteDC(dc);
  ReleaseDC(nullptr, desktop);
  POINT cursor{};
  if (!result.isNull() && GetCursorPos(&cursor) && result.rect().contains(cursor.x, cursor.y)) {
    QPainter p(&result);
    p.setRenderHint(QPainter::Antialiasing);
    const QPoint pos(cursor.x, cursor.y);
    p.setPen(QPen(Qt::black, 3));
    p.drawEllipse(pos, 7, 7);
    p.setPen(QPen(Qt::white, 1.5));
    p.drawEllipse(pos, 7, 7);
  }
  return result;
}
#endif

ScreenPanel::ScreenPanel(QWidget *parent) : QWidget(parent)
{
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(24, 16, 24, 16);
  layout->setSpacing(12);
  layout->addStretch();
  auto *title = new QLabel(tr("屏幕共享"));
  title->setStyleSheet("font-size:22px;font-weight:bold");
  auto *header = new QHBoxLayout;
  header->addWidget(title);
  header->addStretch();
  auto *browser = new QPushButton(tr("网页共享…"));
  header->addWidget(browser);
  layout->addLayout(header);
  auto *webRow = new QWidget;
  webRow->setObjectName("webStatusRow");
  auto *webLayout = new QHBoxLayout(webRow);
  webLayout->setContentsMargins(0, 0, 0, 0);
  auto *webStatus = new QLabel;
  webStatus->setWordWrap(true);
  webLayout->addWidget(webStatus, 1);
  auto *banner = new QPushButton(tr("显示浮窗"));
  auto *endWeb = new QPushButton(tr("结束网页共享"));
  endWeb->setObjectName("endWebShare");
  webLayout->addWidget(banner);
  webLayout->addWidget(endWeb);
  layout->addWidget(webRow);
  webRow->hide();
  browser->setObjectName("openWebShare");
  connect(browser, &QPushButton::clicked, this, [=, this] {
    if (!m_web) {
      m_web = new WebShare(this);
      connect(m_web, &WebShare::sharingStatus, webRow, [=](const QString &text) {
        webStatus->setText(text);
        webRow->setVisible(!text.isEmpty());
      });
      connect(m_web, &WebShare::emergencyStop, this, [this] {
        if (m_view)
          m_view->releaseControl();
      });
      connect(endWeb, &QPushButton::clicked, m_web, &WebShare::endSharing);
      connect(banner, &QPushButton::clicked, m_web, &WebShare::showBanner);
    }
    m_web->showNormal();
    m_web->raise();
    m_web->activateWindow();
  });
  auto *hint =
      new QLabel(tr("双方选择彼此。共享端先点「共享本机主屏」，查看端在 60 秒内点「查看对方」。仅限当前加密连接。"));
  hint->setWordWrap(true);
  layout->addWidget(hint);
  auto *row = new QHBoxLayout;
  m_devices = new QComboBox;
  m_devices->setObjectName("screenDevice");
  m_devices->setPlaceholderText(tr("等待主机或副机连接"));
  row->addWidget(m_devices, 1);
  m_share = new QPushButton(tr("共享本机主屏"));
  m_watch = new QPushButton(tr("查看对方"));
  m_stop = new QPushButton(tr("停止共享"));
  m_share->setObjectName("shareScreen");
  m_watch->setObjectName("watchScreen");
  m_stop->setObjectName("stopScreen");
  for (auto *button : {m_share, m_watch, m_stop})
    row->addWidget(button);
  layout->addLayout(row);
  auto *quality = new QHBoxLayout;
  quality->addWidget(new QLabel(tr("共享画质")));
  m_quality = ShareQuality::selector();
  quality->addWidget(m_quality);
  quality->addSpacing(12);
  quality->addWidget(new QLabel(tr("释放控制")));
  m_releaseKey = new QComboBox;
  m_releaseKey->setObjectName("screenReleaseKey");
  m_releaseKey->addItems({"Alt+Esc", "Ctrl+Shift+F10", "Ctrl+Alt+Q"});
  m_releaseKey->setCurrentText(Settings::value(Settings::Gui::ScreenReleaseKey).toString());
  m_releaseKey->setToolTip(tr("查看对方时使用。若系统占用了快捷键，请改选其他组合。"));
  connect(m_releaseKey, &QComboBox::currentTextChanged, this, [](const QString &key) {
    Settings::setValue(Settings::Gui::ScreenReleaseKey, key);
  });
  quality->addWidget(m_releaseKey);
  quality->addStretch();
  layout->addLayout(quality);
  auto *game = new QHBoxLayout;
  game->addWidget(new QLabel(tr("游戏鼠标模式")));
  m_gameMode = new QComboBox;
  m_gameMode->setObjectName("gameMouseMode");
  m_gameMode->addItems({tr("智能自动"), tr("始终开启"), tr("手动切换")});
  m_gameMode->setCurrentIndex(int(gameMouse::modeFrom(Settings::value(Settings::Gui::GameMouseMode).toInt())));
  m_gameMode->setToolTip(tr("在控制端选择。智能自动需要双方更新，检测不到捕获时可用右侧快捷键。"));
  game->addWidget(m_gameMode);
  connect(m_gameMode, &QComboBox::currentIndexChanged, this, [this](int index) {
    Settings::setValue(Settings::Gui::GameMouseMode, index);
    crossGameChanged(false);
    Q_EMIT gameShortcutChanged();
  });
  m_gameEdit = new QKeySequenceEdit;
  m_gameEdit->setObjectName("gameMouseKey");
  m_gameEdit->setMaximumSequenceLength(1);
  m_gameEdit->setClearButtonEnabled(true);
  m_gameEdit->setKeySequence(QKeySequence::fromString(Settings::value(Settings::Gui::GameMouseKey).toString()));
  m_gameEdit->setToolTip(tr("在控制端设置。可用 F1–F12 或 Ctrl / Alt 加字母或数字，清空停用。"));
  game->addWidget(m_gameEdit);
  m_gameState = new QLabel;
  m_gameState->setWordWrap(true);
  game->addWidget(m_gameState, 1);
  layout->addLayout(game);
  crossGameChanged(false);
  connect(m_gameEdit, &QKeySequenceEdit::keySequenceChanged, this, [this](const QKeySequence &seq) {
    const auto text = seq.toString(QKeySequence::PortableText);
    const auto pin = Settings::value("capture/pin");
    if (!seq.isEmpty() && (!gameMouse::parse(text) || text == "F11" || text == "Alt+F4" ||
        text == "Ctrl+Shift+F10" || text == "Ctrl+Alt+Q" || text == Settings::value("capture/snip").toString() ||
        text == (pin.isValid() ? pin.toString() : QStringLiteral("Ctrl+Alt+P")))) {
      const QSignalBlocker block(m_gameEdit);
      m_gameEdit->setKeySequence(QKeySequence::fromString(Settings::value(Settings::Gui::GameMouseKey).toString()));
      m_gameState->setText(tr("快捷键冲突或不支持，请换一组。原设置已保留。"));
      return;
    }
    Settings::setValue(Settings::Gui::GameMouseKey, text);
    crossGameChanged(false);
    Q_EMIT gameShortcutChanged();
  });
  m_allow = new QCheckBox(tr("本次允许对方控制键鼠（可操作整个桌面）"));
  layout->addWidget(m_allow);
  m_status = new QLabel;
  m_status->setTextFormat(Qt::PlainText);
  m_status->setWordWrap(true);
  layout->addWidget(m_status);
  layout->addStretch();
  connect(m_share, &QPushButton::clicked, this, [this] { start(true); });
  connect(m_watch, &QPushButton::clicked, this, [this] { start(false); });
  connect(m_stop, &QPushButton::clicked, this, [this] { finish(tr("已停止")); });
  connect(m_devices, &QComboBox::currentIndexChanged, this, [this] { m_allow->setChecked(false); });
  m_captureTimer.setInterval(30);
  connect(&m_captureTimer, &QTimer::timeout, this, [this] {
    if (m_ready && m_serving && m_control && !m_crossing && m_link.supportsGameCapture() && m_captureProbe.poll())
      m_link.send('G', QByteArray(1, char(m_captureProbe.active())));
  });
  connect(&m_link, &ScreenLink::ended, this, &ScreenPanel::finish);
  connect(&m_link, &ScreenLink::packet, this, &ScreenPanel::receive);
  connect(&m_link, &ScreenLink::ready, this, [this] {
    if (!m_serving || m_ready || !m_screen) {
      finish(tr("屏幕会话状态无效"));
      return;
    }
    m_ready = true;
    qInfo("Screen sharing: viewer authenticated, control permission=%d", int(m_control));
    updateAccess();
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    capture();
  });
  connect(&m_timer, &QTimer::timeout, this, &ScreenPanel::capture);
  connect(&m_diagnostics, &QTimer::timeout, this, [this] { trace("sample"); });
  connect(qApp, &QGuiApplication::primaryScreenChanged, this, [this] {
    if (m_serving)
      finish(tr("主显示器已变更，请重新共享"));
  });
  refresh();
}

ScreenPanel::~ScreenPanel()
{
  finish({});
}

void ScreenPanel::crossGameChanged(bool enabled)
{
  m_crossGame = enabled;
  m_gameEdit->setDisabled(enabled || m_link.active());
  m_gameMode->setDisabled(enabled || m_link.active() || m_gameEdit->keySequence().isEmpty());
  m_gameState->setText(enabled ? tr("游戏鼠标已开启 · 再按一次恢复跨屏")
      : m_gameEdit->keySequence().isEmpty() ? tr("已停用，点击左侧录入快捷键")
      : m_gameMode->currentIndex() == 0 ? tr("自动识别游戏捕获，可用快捷键切换")
      : m_gameMode->currentIndex() == 1 ? tr("进入副机后锁定，按快捷键恢复跨屏")
      : tr("按快捷键开关相对移动"));
}

void ScreenPanel::reset()
{
  finish(tr("连接已结束"));
  crossGameChanged(false);
  m_crossing = false;
  routes("{}");
}

void ScreenPanel::routes(const QByteArray &json)
{
  const auto devices = QJsonDocument::fromJson(json).object();
  if ((m_serving || m_link.active()) && devices.value(m_target).toObject() != m_route)
    finish(tr("设备已断开或身份已改变"));
  if (m_routes == devices)
    return;
  m_routes = devices;
  const auto previous = m_devices->currentData();
  m_devices->clear();
  for (auto i = devices.begin(); i != devices.end(); ++i) {
    const auto route = i.value().toObject();
    if (route["pin"].toString().size() != 64)
      continue;
    const auto label = i.key().isEmpty() ? tr("主机") : i.key();
    m_devices->addItem(label + "  ·  " + route["ip"].toString(), i.key());
  }
  qInfo("Screen sharing: %d eligible device(s)", m_devices->count());
  const auto old = m_devices->findData(previous);
  if (m_devices->count())
    m_devices->setCurrentIndex(qMax(0, old));
  refresh();
}

void ScreenPanel::refresh()
{
  const bool idle = !m_serving && !m_link.active();
  const bool available = idle && m_devices->count();
  m_devices->setEnabled(available);
  m_allow->setEnabled(available);
  m_quality->setEnabled(idle || m_serving);
  m_releaseKey->setEnabled(idle);
  m_gameEdit->setEnabled(idle && !m_crossGame);
  m_gameMode->setEnabled(idle && !m_crossGame && !m_gameEdit->keySequence().isEmpty());
  m_share->setEnabled(available);
  m_watch->setEnabled(available);
  m_stop->setVisible(!idle);
  m_stop->setText(m_serving ? tr("停止共享") : tr("结束查看"));
  if (!m_devices->count())
    m_status->setText(tr("需要双方使用局域网或网线直连，开启 TLS 和证书验证。蓝牙模式不可用。"));
  else if (idle)
    m_status->setText(tr("对方授权后自动进入控制模式。按 F11 切换全屏，使用所选组合键释放控制。"));
}

void ScreenPanel::start(bool share)
{
  if (m_serving || m_link.active() || m_devices->currentIndex() < 0)
    return;
  m_target = m_devices->currentData().toString();
  m_route = m_routes.value(m_target).toObject();
  if (!Settings::value(Settings::Security::TlsEnabled).toBool() ||
      Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    finish(tr("仅支持加密的局域网连接"));
    return;
  }
  m_serving = share;
  m_inputs = m_frames = m_blocked = m_releases = 0;
  m_relativeCount = 0;
  m_relativeX = m_relativeY = 0;
  m_maxWork = m_maxAck = 0;
  m_phase.invalidate();
  if (share) {
    m_screen = QApplication::primaryScreen();
    m_control = m_allow->isChecked();
#ifdef Q_OS_LINUX
    if (QApplication::platformName().startsWith("wayland") ||
        (QApplication::platformName() == "xcb" && qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland")) {
#ifdef DC_SHARE_PORTAL
      m_portal = new PortalScreen(this);
      connect(m_portal, &PortalScreen::opened, this, &ScreenPanel::openLink);
      connect(m_portal, &PortalScreen::failed, this, [this] {
        finish(tr("系统共享已结束或未获授权，请检查 PipeWire 和 GStreamer 插件。"));
      });
      refresh();
      m_status->setText(tr("请在系统窗口中选择一个显示器并授权。"));
      m_portal->start(m_control);
#else
      finish(tr("此构建未启用 Wayland 采集，请使用 X11 或安装带 GStreamer 的版本。"));
#endif
      return;
    }
#endif
  }
  openLink();
}

void ScreenPanel::openLink()
{
  const bool share = m_serving;
  if (share) {
    if (!m_screen || (m_control && !m_input.open(m_portal))) {
      finish(tr("无法启动屏幕或键鼠控制，请检查桌面会话"));
      return;
    }
  }
  const auto pem = Settings::value(Settings::Security::Certificate).toString();
  if (!m_link.start(m_route, pem, share)) {
    finish(tr("无法启动，请检查本地证书、网卡和 TCP 24809 端口。"));
    return;
  }
  if (!m_link.active())
    return;
  refresh();
  if (!share) {
    m_status->setText(tr("正在连接对方屏幕…"));
    return;
  }
  m_banner = new QDialog(nullptr, Qt::WindowStaysOnTopHint | Qt::Tool);
  m_banner->setWindowTitle("DeskConnect");
  auto *row = new QHBoxLayout(m_banner);
  m_indicator = new QLabel;
  m_indicator->setTextFormat(Qt::PlainText);
  row->addWidget(m_indicator);
  auto *stop = new QPushButton(tr("停止共享"));
  row->addWidget(stop);
  connect(stop, &QPushButton::clicked, m_banner, &QDialog::reject);
  connect(m_banner, &QDialog::finished, this, [this] { finish(tr("共享已停止")); });
  m_status->setText(tr("等待 %1 查看 · 60 秒内有效").arg(m_devices->currentText()));
  m_indicator->setText(m_status->text());
  m_banner->adjustSize();
  m_banner->move(m_screen->availableGeometry().topLeft() + QPoint(20, 20));
  m_banner->show();
}

void ScreenPanel::trace(const QString &event)
{
  const auto stats = m_input.stats();
  const auto line =
      QStringLiteral("ScreenShare %1 %2 allowed=%3 crossing=%4 frames=%5 inputs=%6 blocked=%7 releases=%8 "
                     "winAccepted=%9 winRejected=%10 lastError=%11 busy=%12 awaitingAck=%13 phaseMs=%14 "
                     "maxWorkMs=%15 maxAckMs=%16 minimized=%17 hidden=%18 relative=%19 total=(%20,%21)")
          .arg(m_serving ? "sender" : "viewer", event)
          .arg(m_control)
          .arg(m_crossing)
          .arg(m_frames)
          .arg(m_inputs)
          .arg(m_blocked)
          .arg(m_releases)
          .arg(stats.accepted)
          .arg(stats.rejected)
          .arg(stats.error)
          .arg(m_busy)
          .arg(m_ack)
          .arg(m_phase.isValid() ? m_phase.elapsed() : 0)
          .arg(m_maxWork)
          .arg(m_maxAck)
          .arg(window()->isMinimized())
          .arg(!window()->isVisible())
          .arg(m_relativeCount).arg(m_relativeX).arg(m_relativeY);
  m_maxWork = m_maxAck = 0;
  qInfo().noquote() << line;
  // The GUI log panel is separate from the core log exported by Save As.
  if (Settings::value(Settings::Log::ToFile).toBool() && qApp->platformName() != "offscreen") {
    QFile log(Settings::value(Settings::Log::File).toString());
    if (log.open(QIODevice::WriteOnly | QIODevice::Append))
      log.write(("[" + QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + "] INFO: " + line + "\n").toUtf8());
  }
}

void ScreenPanel::finish(const QString &reason)
{
  if (m_serving || m_ready || m_link.active())
    qInfo() << "Screen sharing ended:" << reason;
  m_captureTimer.stop();
  m_captureProbe.reset();
  m_diagnostics.stop();
  if (m_ready)
    trace("end");
  ++m_generation;
  m_timer.stop();
  m_nextFrame.clear();
  m_link.stop();
#ifdef Q_OS_WIN
  m_captionHit = 0;
#endif
  m_input.close();
#ifdef DC_SHARE_PORTAL
  if (m_portal) {
    m_portal->disconnect(this);
    m_portal->deleteLater();
    m_portal = nullptr;
  }
#endif
  m_screen.clear();
  m_serving = m_ready = m_control = m_busy = m_ack = false;
  m_allow->setChecked(false);
  for (QWidget *w : {static_cast<QWidget *>(m_view.data()), static_cast<QWidget *>(m_banner.data())}) {
    if (w) {
      w->disconnect(this);
      w->hide();
      w->deleteLater();
    }
  }
  m_view.clear();
  m_indicator.clear();
  m_banner.clear();
  refresh();
  m_status->setText(reason);
}

void ScreenPanel::crossing(bool active)
{
  if (m_crossing == active)
    return;
  m_crossing = active;
  crossGameChanged(false);
  if (m_ready)
    updateAccess();
}

void ScreenPanel::updateAccess()
{
  const bool allow = m_control && !m_crossing;
  if (!m_diagnostics.isActive())
    m_diagnostics.start(3000);
  trace("access");
  if (m_serving) {
    if (!allow)
      releaseRemoteInput();
    auto text = tr("正在共享给 %1 · %2")
                    .arg(
                        m_devices->currentText(), allow       ? tr("允许控制")
                                                  : m_control ? tr("跨屏中，控制已暂停")
                                                              : tr("仅查看")
                    );
    if (!m_link.supportsHighResolution())
      text += tr(" · 兼容模式，最高 1600 × 1000");
    m_status->setText(text);
    if (m_indicator) {
      m_indicator->setText(text);
      m_banner->adjustSize();
    }
    m_link.send(allow ? 'C' : 'V');
    if (allow && m_ready && m_link.supportsGameCapture()) {
      m_captureTimer.start();
    } else {
      m_captureTimer.stop();
      m_captureProbe.reset();
    }
  } else if (m_view)
    m_view->allowControl(allow);
}

QImage ScreenPanel::decode(QByteArray data)
{
  QBuffer buffer(&data);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer, "jpeg");
  reader.setAutoDetectImageFormat(false);
  const auto size = reader.size();
  const auto limit = ShareQuality::bounds(ShareQuality::Original, size.height() > size.width());
  if (size.isEmpty() || size.width() > limit.width() || size.height() > limit.height())
    return {};
  return reader.read();
}

void ScreenPanel::sendFrame(const QByteArray &bytes)
{
  m_ack = true;
  m_ackClock.start();
  m_link.send('F', bytes);
}

void ScreenPanel::capture()
{
  if (!m_ready || !m_serving || m_busy || !m_nextFrame.isEmpty())
    return;
  if (!m_screen || m_screen != QApplication::primaryScreen()) {
    finish(tr("显示器已断开"));
    return;
  }
  m_phase.start();
  QImage image;
#ifdef Q_OS_WIN
  const bool nativeDesktop = QApplication::platformName() == "windows";
  if (!nativeDesktop)
#endif
  {
#ifdef DC_SHARE_PORTAL
    if (m_portal) {
      image = m_portal->frame();
      if (image.isNull()) {
        m_timer.start(34);
        return;
      }
    } else
#endif
    {
      const auto bounds = m_screen->geometry();
      image = m_screen->grabWindow(0, 0, 0, bounds.width(), bounds.height()).toImage();
      const auto cursor = QCursor::pos();
      if (!image.isNull() && bounds.contains(cursor)) {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(Qt::black, 3));
        painter.drawEllipse(cursor - bounds.topLeft(), 7, 7);
        painter.setPen(QPen(Qt::white, 1.5));
        painter.drawEllipse(cursor - bounds.topLeft(), 7, 7);
      }
    }
    if (image.isNull()) {
      finish(tr("无法读取桌面，已停止共享"));
      return;
    }
  }
  m_busy = true;
  auto *job = new QFutureWatcher<QByteArray>(this);
  connect(job, &QFutureWatcherBase::finished, this, [this, job, generation = m_generation] {
    job->deleteLater();
    if (generation != m_generation)
      return;
    m_busy = false;
    m_maxWork = qMax(m_maxWork, m_phase.elapsed());
    const auto bytes = job->result();
    if (bytes.isEmpty()) {
      finish(tr("无法采集或编码桌面画面"));
      return;
    }
    // Encode in parallel with the previous frame's network/decode phase.
    // Older viewers can only decode one frame at a time.
    m_timer.start(ShareQuality::nextCaptureMs(bytes.size(), m_phase.elapsed()));
    if (m_ack) {
      m_nextFrame = bytes;
      m_queuedClock.start();
    } else {
      sendFrame(bytes);
    }
  });
#ifdef Q_OS_WIN
  if (nativeDesktop) {
    job->setFuture(QtConcurrent::run([quality = ShareQuality::selected(m_quality),
                                      legacy = !m_link.supportsHighResolution()] {
      return ShareQuality::encode(capturePrimaryDesktop(), quality, legacy);
    }));
    return;
  }
#endif
  job->setFuture(QtConcurrent::run(
      &ShareQuality::encode, image, ShareQuality::selected(m_quality), !m_link.supportsHighResolution()
  ));
}

void ScreenPanel::sendInput(char type, int a, int b)
{
  if (!m_ready || m_serving || (type != 'R' && (!m_control || m_crossing)))
    return;
  if (type == 'R')
    ++m_releases;
  else
    ++m_inputs;
  if (type == 'D') {
    ++m_relativeCount;
    m_relativeX += a;
    m_relativeY += b;
  }
  QByteArray data(8, Qt::Uninitialized);
  qToBigEndian<qint32>(a, data.data());
  qToBigEndian<qint32>(b, data.data() + 4);
  m_link.send(type, data);
}

void ScreenPanel::releaseRemoteInput()
{
#ifdef Q_OS_WIN
  m_captionHit = 0;
#endif
  m_input.release();
}

#ifdef Q_OS_WIN
bool ScreenPanel::captionClick(WId target, QPoint position, bool down)
{
  // DefWindowProc tracks caption presses in a nested loop until button-up.
  // For our own window that can starve the very socket delivering the up.
  // Never send a window command to another app or to a remote-provided HWND.
  if (!down && !m_captionHit)
    return false;
  const auto self = window()->internalWinId();
  const auto hwnd = reinterpret_cast<HWND>(self);
  const auto point = MAKELPARAM(position.x(), position.y());
  int hit = HTNOWHERE;
  if (self && self == target && IsWindowVisible(hwnd) && IsWindowEnabled(hwnd))
    hit = int(SendMessageW(hwnd, WM_NCHITTEST, 0, point));
  if (down) {
    if (m_captionHit)
      return true;
    if (hit != HTCLOSE && hit != HTMINBUTTON && hit != HTMAXBUTTON)
      return false;
    m_captionHit = hit;
    return true;
  }

  const int pressed = m_captionHit;
  m_captionHit = 0;
  if (hit == pressed) {
    const auto command = hit == HTCLOSE       ? SC_CLOSE
                         : hit == HTMINBUTTON ? SC_MINIMIZE
                         : IsZoomed(hwnd)     ? SC_RESTORE
                                              : SC_MAXIMIZE;
    // SC_CLOSE keeps Qt's spontaneous close event and the user's tray preference.
    const bool posted = PostMessageW(hwnd, WM_SYSCOMMAND, command, point);
    trace(posted ? QStringLiteral("caption-%1").arg(hit) : QStringLiteral("caption-post-failed"));
  }
  return true;
}
#endif

void ScreenPanel::receive(char type, const QByteArray &data)
{
  if (m_serving && m_ready) {
    if (type == 'A' && data.isEmpty() && m_ack) {
      m_maxAck = qMax(m_maxAck, m_ackClock.elapsed());
      ++m_frames;
      m_ack = false;
      if (!m_nextFrame.isEmpty()) {
        QByteArray next;
        next.swap(m_nextFrame);
        if (!m_timer.isActive())
          m_timer.start(1);
        // After a stall grab a fresh desktop instead of showing an old action.
        if (m_queuedClock.elapsed() <= 80)
          sendFrame(next);
      }
      return;
    }
    if (data.size() == 8 && (QByteArray("MKBWR").contains(type) ||
                             (type == 'D' && m_link.supportsRelativeMouse()))) {
      if (type == 'R') {
        ++m_releases;
        releaseRemoteInput();
      } else if (m_control && !m_crossing && m_screen) {
        ++m_inputs;
        const auto a = qFromBigEndian<qint32>(data.constData());
        const auto b = qFromBigEndian<qint32>(data.constData() + 4);
#ifdef Q_OS_WIN
        if (type == 'B' && a == Qt::LeftButton && (b == 0 || b == 1) && QApplication::platformName() == "windows") {
          POINT cursor{};
          const HWND target = GetCursorPos(&cursor) ? WindowFromPoint(cursor) : nullptr;
          if (captionClick(reinterpret_cast<WId>(target), QPoint(cursor.x, cursor.y), b == 1))
            return;
        }
#endif
        const auto before = m_input.stats();
        m_input.apply(type, a, b, m_screen->geometry());
        if (type == 'D' && (a || b) && a >= -32768 && a <= 32767 && b >= -32768 && b <= 32767 &&
            m_input.stats().rejected == before.rejected) {
          ++m_relativeCount;
          m_relativeX += a;
          m_relativeY += b;
        }
        if (!before.rejected && m_input.stats().rejected)
          trace("first-input-failure");
      } else {
        ++m_blocked;
      }
      return;
    }
  } else if (!m_serving) {
    if ((type == 'V' || type == 'C') && data.isEmpty()) {
      m_ready = true;
      m_control = type == 'C';
      if (!m_view) {
        m_view = new ScreenView(QKeySequence::fromString(m_releaseKey->currentText(), QKeySequence::PortableText));
        m_view->setObjectName("remoteScreen");
        m_view->configureGame(m_gameEdit->keySequence(), m_link.supportsRelativeMouse(),
                              gameMouse::modeFrom(m_gameMode->currentIndex()));
        m_view->setWindowTitle(tr("DeskConnect · %1").arg(m_devices->currentText()));
        connect(m_view, &ScreenView::dismissed, this, [this] { finish(tr("已结束查看")); });
        connect(m_view, &ScreenView::input, this, &ScreenPanel::sendInput);
        m_status->setText(tr("正在查看 %1").arg(m_devices->currentText()));
        m_view->show();
      }
      updateAccess();
      return;
    }
    if (type == 'G' && m_ready && m_view && m_link.supportsGameCapture() && data.size() == 1 &&
        (data[0] == 0 || data[0] == 1)) {
      if (m_control && !m_crossing)
        m_view->reportCapture(data[0] == 1);
      return;
    }
    if (type == 'F' && m_ready && !m_busy && m_view) {
      m_phase.start();
      m_busy = true;
      auto *job = new QFutureWatcher<QImage>(this);
      connect(job, &QFutureWatcherBase::finished, this, [this, job, generation = m_generation] {
        job->deleteLater();
        if (generation != m_generation || !m_view)
          return;
        m_busy = false;
        const auto frame = job->result();
        if (frame.isNull()) {
          finish(tr("画面解码失败"));
          return;
        }
        if (!m_view->hasFrame())
          qInfo("Screen sharing: received first frame, %d x %d", frame.width(), frame.height());
        ++m_frames;
        m_maxWork = qMax(m_maxWork, m_phase.elapsed());
        m_view->display(frame);
        m_link.send('A');
      });
      job->setFuture(QtConcurrent::run(&ScreenPanel::decode, data));
      return;
    }
  }
  finish(tr("收到无效的屏幕消息，已停止"));
}
