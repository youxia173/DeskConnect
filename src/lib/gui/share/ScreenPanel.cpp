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
#include <QSslSocket>
#include "common/GameMouseKey.h"
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include "DesktopDuplication.h"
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
      new QLabel(tr("副机点击「共享本机主屏」后，主机会自动选中它。请在 60 秒内点击「查看对方」。旧版可手动选择。"));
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
  m_announceTimer.setInterval(2500);
  connect(&m_announceTimer, &QTimer::timeout, this, [this] { Q_EMIT announceScreen(true); });
  m_offerExpiry.setInterval(1000);
  connect(&m_offerExpiry, &QTimer::timeout, this, &ScreenPanel::expireOffers);
  connect(m_share, &QPushButton::clicked, this, [this] { start(true); });
  connect(m_watch, &QPushButton::clicked, this, [this] { start(false); });
  connect(m_stop, &QPushButton::clicked, this, [this] { finish(tr("已停止")); });
  connect(m_devices, &QComboBox::currentIndexChanged, this, [this] {
    m_allow->setChecked(false);
    refresh();
  });
  connect(&m_link, &ScreenLink::joined, this, &ScreenPanel::joinViewer);
  connect(&m_link, &ScreenLink::departed, this, [this](ScreenLink *peer) {
    if (m_group && m_viewers.remove(peer)) {
      if (m_viewers.isEmpty() && m_ready)
        finish(tr("所有观看者已退出"));
      else
        updateAccess();
    }
  });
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
    withdrawOffer();
    m_ready = true;
    m_video = m_link.supportsVideo();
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

void ScreenPanel::withdrawOffer()
{
  if (!m_announceTimer.isActive())
    return;
  m_announceTimer.stop();
  Q_EMIT announceScreen(false);
}

void ScreenPanel::screenOffer(const QByteArray &json)
{
  auto route = QJsonDocument::fromJson(json).object();
  const auto name = route.take("name").toString();
  const auto active = route.take("active");
  if (name.isEmpty() || !active.isBool() || route["pin"].toString().size() != 64 ||
      route != m_routes.value(name).toObject())
    return;
  const bool known = m_offers.contains(name);
  if (active.toBool()) {
    m_offers.insert(name, QDeadlineTimer(8000));
    if (!m_offerExpiry.isActive())
      m_offerExpiry.start();
  } else {
    m_offers.remove(name);
  }
  // A heartbeat must not undo a manual choice.
  if (known != active.toBool())
    refreshOffers();
}

void ScreenPanel::expireOffers()
{
  if (m_offers.removeIf([](auto it) { return it.value().hasExpired(); }))
    refreshOffers();
}

void ScreenPanel::refreshOffers()
{
  if (m_offers.isEmpty())
    m_offerExpiry.stop();
  if (m_serving || m_link.active()) {
    refresh();
    return;
  }
  int first = -1;
  const QSignalBlocker block(m_devices);
  for (int i = 0; i < m_devices->count(); ++i) {
    const auto id = m_devices->itemData(i).toString();
    if (id.isEmpty())
      continue;
    const bool offered = m_offers.contains(id);
    if (offered && first < 0)
      first = i;
    const auto label = id + "  ·  " + m_routes.value(id).toObject()["ip"].toString();
    m_devices->setItemText(i, offered ? tr("共享中 · %1").arg(label) : label);
  }
  if (first >= 0 && !m_offers.contains(m_devices->currentData().toString())) {
    m_allow->setChecked(false);
    m_devices->setCurrentIndex(first);
  }
  refresh();
}

void ScreenPanel::routes(const QByteArray &json)
{
  const auto devices = QJsonDocument::fromJson(json).object();
  if (m_group) {
    // A portal permission dialog may keep us waiting while connections change.
    for (const auto &id : m_audience.keys())
      if (devices.value(id) != m_audience.value(id))
        m_audience.remove(id);
    if (m_audience.isEmpty())
      finish(tr("共享设备已断开"));
    else
      m_link.pruneAudience(m_audience);
  } else if ((m_serving || m_link.active()) && devices.value(m_target).toObject() != m_route)
    finish(tr("设备已断开或身份已改变"));
  if (m_routes == devices)
    return;
  m_offers.removeIf([&](auto it) { return devices.value(it.key()) != m_routes.value(it.key()); });
  m_routes = devices;
  const auto previous = m_devices->currentData();
  const bool all = groupSelected();
  const QSignalBlocker block(m_devices);
  m_allow->setChecked(false);
  m_devices->clear();
  for (auto i = devices.begin(); i != devices.end(); ++i) {
    const auto route = i.value().toObject();
    if (route["pin"].toString().size() != 64)
      continue;
    const auto label = i.key().isEmpty() ? tr("主机") : i.key();
    m_devices->addItem(label + "  ·  " + route["ip"].toString(), i.key());
  }
  qInfo("Screen sharing: %d eligible device(s)", m_devices->count());
  // Never silently expand a session to another interface.
  bool sameInterface = true;
  for (auto i = devices.begin(); i != devices.end(); ++i)
    sameInterface &= i.value().toObject()["local"] == devices.begin().value().toObject()["local"];
  if (sameInterface && m_devices->count() >= 2 && m_devices->count() <= 8)
    m_devices->addItem(tr("全部已连接设备 · %1 台 · 仅观看").arg(m_devices->count()));
  const auto old = previous.isValid() ? m_devices->findData(previous) : -1;
  if (m_devices->count())
    m_devices->setCurrentIndex(all && !m_devices->itemData(m_devices->count() - 1).isValid()
                                  ? m_devices->count() - 1 : qMax(0, old));
  refreshOffers();
}

bool ScreenPanel::groupSelected() const
{
  return m_devices->currentIndex() >= 0 && !m_devices->currentData().isValid();
}

void ScreenPanel::refresh()
{
  const bool idle = !m_serving && !m_link.active();
  const bool available = idle && m_devices->count();
  m_devices->setEnabled(available);
  m_allow->setEnabled(available && !groupSelected());
  m_quality->setEnabled(idle || m_serving);
  m_releaseKey->setEnabled(idle);
  m_gameEdit->setEnabled(idle && !m_crossGame);
  m_gameMode->setEnabled(idle && !m_crossGame && !m_gameEdit->keySequence().isEmpty());
  m_share->setEnabled(available);
  m_watch->setEnabled(available && !groupSelected());
  m_stop->setVisible(!idle);
  m_stop->setText(m_serving ? tr("停止共享") : tr("结束查看"));
  if (!m_devices->count())
    m_status->setText(tr("需要双方使用局域网或网线直连，开启 TLS 和证书验证。蓝牙模式不可用。"));
  else if (idle && m_offers.contains(m_devices->currentData().toString()))
    m_status->setText(m_offers.size() == 1
                          ? tr("%1 正在共享，点击「查看对方」即可观看。").arg(m_devices->currentData().toString())
                          : tr("%1 台副机正在共享。点击「查看对方」观看当前设备，也可切换到其他标有「共享中」的设备。")
                                .arg(m_offers.size()));
  else if (idle)
    m_status->setText(tr("对方授权后自动进入控制模式。按 F11 切换全屏，使用所选组合键释放控制。"));
}

void ScreenPanel::start(bool share)
{
  if (m_serving || m_link.active() || m_devices->currentIndex() < 0)
    return;
  if (!share && groupSelected())
    return;
  if (!QSslSocket::supportsSsl()) {
    qWarning() << "Screen sharing: no usable Qt TLS backend. Available backends:" << QSslSocket::availableBackends();
    m_status->setText(tr("无法启动屏幕共享：本机 Qt TLS 插件缺失或无法加载，请安装包含 TLS 插件的完整版本。"));
    return;
  }
  m_group = share && groupSelected();
  if (m_group) {
    m_jpegDue = QDeadlineTimer(0);
    for (int i = 0; i < m_devices->count() - 1; ++i) {
      const auto id = m_devices->itemData(i).toString();
      m_audience.insert(id, m_routes.value(id));
    }
  }
  m_target = m_group ? m_devices->itemData(0).toString() : m_devices->currentData().toString();
  m_route = m_routes.value(m_target).toObject();
  if (!Settings::value(Settings::Security::TlsEnabled).toBool() ||
      Settings::value(Settings::Bluetooth::Enabled).toBool()) {
    finish(tr("仅支持加密的局域网连接"));
    return;
  }
  m_serving = share;
  m_codec = std::make_shared<VideoCodec>();
  m_inputs = m_frames = m_blocked = m_releases = 0;
  m_relativeCount = 0;
  m_relativeX = m_relativeY = 0;
  m_maxWork = m_maxAck = 0;
  m_phase.invalidate();
  if (share) {
    m_screen = QApplication::primaryScreen();
#ifdef Q_OS_WIN
    m_desktop = std::make_shared<DesktopDuplication>();
#endif
    m_control = !m_group && m_allow->isChecked();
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
  if (m_group)
    m_link.allowAudience(m_audience);
  refresh();
  if (!share) {
    m_status->setText(tr("正在连接对方屏幕…"));
    return;
  }
  // Only a client has the empty route key. Wait for desktop authorization
  // and a successful listen before announcing this invitation.
  if (!m_group && m_target.isEmpty() && m_link.isListening()) {
    m_announceTimer.start();
    Q_EMIT announceScreen(true);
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
  auto line =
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
  line += QStringLiteral(" video=%1 udp=%2 viewers=%3")
              .arg(m_video).arg(m_link.usingUdp()).arg(m_viewers.size());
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
  withdrawOffer();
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
  m_viewers.clear();
  m_audience = {};
  m_group = m_video = m_restart = false;
  m_codec.reset();
#ifdef Q_OS_WIN
  m_desktop.reset();
#endif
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
  refreshOffers();
  if (m_offers.isEmpty() || !reason.isEmpty())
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
  if (m_group) {
    const auto text = tr("正在共享 · %1 台观看 · 仅观看").arg(m_viewers.size());
    m_status->setText(text);
    if (m_indicator) {
      m_indicator->setText(text);
      m_banner->adjustSize();
    }
    return;
  }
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

void ScreenPanel::sendFrame(const QByteArray &bytes, qint64 capturedAt)
{
  m_ack = true;
  m_ackClock.start();
  if (bytes.at(0) == 'N')
    m_link.sendVideo(bytes.mid(1), capturedAt);
  else
    m_link.send('F', bytes.mid(1), capturedAt);
}

void ScreenPanel::capture()
{
  if (!m_ready || !m_serving || m_busy || !m_nextFrame.isEmpty())
    return;
  if (m_group) {
    bool ready = false;
    for (const auto &viewer : std::as_const(m_viewers))
      ready |= !viewer.waiting && (viewer.video || m_jpegDue.hasExpired());
    if (!ready) {
      m_timer.start(5);
      return;
    }
  }
  if (!m_screen || m_screen != QApplication::primaryScreen()) {
    finish(tr("显示器已断开"));
    return;
  }
  m_phase.start();
  const auto capturedAt = ScreenLink::nowMs();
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
  bool video = m_video;
  bool jpeg = !m_group && !m_video && m_link.supportsHighResolution();
  bool legacy = !m_group && !m_link.supportsHighResolution();
  for (auto i = m_viewers.cbegin(); i != m_viewers.cend(); ++i) {
    if (i->waiting || (!i->video && !m_jpegDue.hasExpired()))
      continue;
    if (i->video)
      video = true;
    else if (i.key()->supportsHighResolution())
      jpeg = true;
    else
      legacy = true;
  }
  m_busy = true;
  auto *job = new QFutureWatcher<Images>(this);
  connect(job, &QFutureWatcherBase::finished, this, [this, job, generation = m_generation, video] {
    job->deleteLater();
    if (generation != m_generation)
      return;
    m_busy = false;
    const auto work = m_phase.elapsed();
    m_maxWork = qMax(m_maxWork, work);
    const auto images = job->result();
    if (images.h264.isEmpty() && images.legacy.isEmpty() && images.jpeg.isEmpty()) {
      finish(tr("无法采集或编码桌面画面"));
      return;
    }
    if (video && images.h264.isEmpty()) {
      m_video = false;
      for (auto &v : m_viewers)
        v.video = false;
    }
    const auto largest = qMax(images.jpeg.size(), images.legacy.size());
    const int jpegDelay = ShareQuality::nextCaptureMs(largest, work, qMax(1, int(m_viewers.size())));
    if (m_group && largest)
      m_jpegDue = QDeadlineTimer(jpegDelay);
    // A legacy viewer's JPEG budget should not cap the H.264 frame rate.
    const bool hasVideo = m_video || std::any_of(m_viewers.cbegin(), m_viewers.cend(),
                                                  [](const auto &peer) { return peer.video; });
    m_timer.start(hasVideo ? qMax(1, 17 - int(work)) : jpegDelay);
    if (m_group) {
      distribute(images);
      return;
    }
    if (!images.h264.isEmpty() && !m_video)
      return; // The viewer switched to JPEG while this frame was encoding.
    const QByteArray bytes = images.h264.isEmpty()
        ? QByteArray("F") + (images.jpeg.isEmpty() ? images.legacy : images.jpeg)
        : QByteArray("N") + images.h264;
    if (m_ack) {
      m_nextFrame = bytes;
      m_nextCapture = images.capturedAt;
      m_queuedClock.start();
    } else {
      sendFrame(bytes, images.capturedAt);
    }
  });
  const bool restart = m_restart && video;
  if (restart)
    m_restart = false;
  job->setFuture(QtConcurrent::run([image, capturedAt, codec = m_codec, quality = ShareQuality::selected(m_quality),
                                     video, jpeg, legacy, restart
#ifdef Q_OS_WIN
                                     , nativeDesktop, desktop = m_desktop
#endif
                                     ]() mutable {
#ifdef Q_OS_WIN
    if (nativeDesktop) {
      image = desktop->grab();
      if (image.isNull())
        image = capturePrimaryDesktop();
    }
#endif
    Images result;
    result.capturedAt = capturedAt;
    if (video) {
      if (restart)
        codec->restart();
      result.h264 = codec->encode(image, quality, result.key);
    }
    if (jpeg || (video && result.h264.isEmpty()))
      result.jpeg = ShareQuality::encode(image, quality);
    if (legacy)
      result.legacy = ShareQuality::encode(image, quality, true);
    return result;
  }));
}

void ScreenPanel::joinViewer(ScreenLink *peer)
{
  if (!m_group || !m_serving)
    return;
  m_viewers.insert(peer, {false, peer->supportsVideo(), true, {}});
  if (peer->supportsVideo() && m_ready)
    m_restart = true;
  connect(peer, &ScreenLink::packet, this, [this, peer](char type, const QByteArray &data) {
    auto it = m_viewers.find(peer);
    if (it == m_viewers.end())
      return;
    if ((type == 'A' || type == 'X') && data.isEmpty() && it->waiting) {
      it->waiting = false;
      if (type == 'X') {
        it->video = false;
        it->pending.clear();
      }
      ++m_frames;
      if (it->video && !it->pending.isEmpty()) {
        QByteArray next;
        next.swap(it->pending);
        it->waiting = true;
        peer->sendVideo(next, it->pendingAt);
      }
    }
    // Read-only viewers cannot feed input into the regular control path.
  });
  peer->send('V');
  if (!m_group)
    return;
  updateAccess();
  if (!m_ready) {
    m_ready = true;
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    capture();
  }
}

void ScreenPanel::distribute(const Images &images)
{
  // A slow peer skips frames and resumes at an independently decodable
  // picture. Never deliver a delta to a peer missing its references.
  for (auto *peer : m_viewers.keys()) {
    auto it = m_viewers.find(peer);
    if (it == m_viewers.end())
      continue;
    if (it->waiting) {
      if (it->video && !images.h264.isEmpty() && (images.key || !it->needsKey)) {
        if (it->pending.isEmpty() || images.key) {
          it->pending = images.h264;
          it->pendingAt = images.capturedAt;
          it->needsKey = false;
        } else {
          it->pending.clear();
          it->needsKey = true;
        }
      }
      continue;
    }
    if (it->video) {
      if (images.h264.isEmpty() || (it->needsKey && !images.key))
        continue;
      it->needsKey = false;
      it->waiting = true;
      peer->sendVideo(images.h264, images.capturedAt);
    } else {
      const auto &data = peer->supportsHighResolution() ? images.jpeg : images.legacy;
      if (!data.isEmpty()) {
        it->waiting = true;
        peer->send('F', data, images.capturedAt);
      }
    }
  }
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
    if (type == 'X' && m_video && data.isEmpty() && m_ack) {
      m_video = false;
      m_ack = false;
      m_nextFrame.clear();
      if (!m_busy)
        m_timer.start(1);
      qWarning("Screen video: decoder requested JPEG compatibility");
      return;
    }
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
          sendFrame(next, m_nextCapture);
        else if (next.at(0) == 'N')
          m_restart = true;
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
        m_view->enableLatency(m_link.supportsTiming());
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
    const bool video = type == 'N' && m_link.supportsVideo();
    if ((type == 'F' || video) && m_ready && !m_busy && m_view) {
      m_phase.start();
      m_busy = true;
      auto *job = new QFutureWatcher<QImage>(this);
      connect(job, &QFutureWatcherBase::finished, this, [this, job, video, generation = m_generation, capturedAt = m_link.localCaptureMs()] {
        job->deleteLater();
        if (generation != m_generation || !m_view)
          return;
        m_busy = false;
        const auto frame = job->result();
        if (video && frame.isNull()) {
          m_link.send('X');
          return;
        }
        if (frame.isNull()) {
          finish(tr("画面解码失败"));
          return;
        }
        m_video = video;
        if (!m_view->hasFrame())
          qInfo("Screen sharing: received first frame, %d x %d", frame.width(), frame.height());
        ++m_frames;
        m_maxWork = qMax(m_maxWork, m_phase.elapsed());
        m_view->display(frame, video ? (m_link.lastVideoUdp() ? "H.264 / UDP" : "H.264 / TLS") : "JPEG / TLS", capturedAt);
        m_link.send('A');
      });
      job->setFuture(QtConcurrent::run([codec = m_codec, data, video] {
        return video ? codec->decode(data) : ScreenPanel::decode(data);
      }));
      return;
    }
  }
  finish(tr("收到无效的屏幕消息，已停止"));
}
