// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "WebShare.h"
#include "ShareQuality.h"
#include "SystemAudio.h"
#include "qr/qrcodegen.hpp"
#ifdef DC_SHARE_PORTAL
#include "PortalScreen.h"
#endif
#include <QApplication>
#include <QKeyEvent>
#include <QSocketNotifier>
#ifdef Q_OS_WIN
#include <windows.h>
#include "DesktopDuplication.h"
#elif defined(DC_CAPTURE_X11)
#include <cstdlib>
#include <xcb/xcb.h>
#endif
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkInterface>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>

WebShare::WebShare(QWidget *parent) : QDialog(parent)
{
  setWindowTitle(tr("DeskConnect · 网页共享"));
  resize(650, 470);
#ifdef Q_OS_LINUX
  m_wayland = qApp->platformName().startsWith("wayland") || qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland";
#endif
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(20, 18, 20, 18);
  layout->setSpacing(12);
  auto *heading = new QLabel(tr("局域网网页共享"));
  heading->setStyleSheet("font-size:21px;font-weight:bold");
  layout->addWidget(heading);
  auto *note = new QLabel(
      tr("优先使用 WebRTC，仅供观看。页面、访问码和兼容模式使用未加密的 HTTP，请仅在可信局域网使用。免输码链接请勿转发。")
  );
  note->setWordWrap(true);
  layout->addWidget(note);
  auto *upper = new QHBoxLayout;
  layout->addLayout(upper);
  auto *form = new QFormLayout;
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  upper->addLayout(form, 1);
  m_network = new QComboBox;
  m_network->setObjectName("webNetwork");
  m_network->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_network->setMinimumContentsLength(16);
  m_port = new QSpinBox;
  m_port->setRange(1024, 65535);
  m_port->setValue(7070);
  auto *network = new QHBoxLayout;
  network->addWidget(m_network, 1);
  network->addWidget(m_port);
  form->addRow(tr("网卡 / 端口"), network);
  m_source = new QComboBox;
  m_source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_source->setMinimumContentsLength(14);
  m_refresh = new QPushButton(tr("刷新"));
  auto *source = new QHBoxLayout;
  source->addWidget(m_source, 1);
  source->addWidget(m_refresh);
  form->addRow(tr("共享内容"), source);
  m_quality = ShareQuality::selector();
  form->addRow(tr("共享画质"), m_quality);
  m_pin = new QLineEdit;
  m_pin->setObjectName("webPin");
  m_pin->setMaxLength(16);
  m_pin->setPlaceholderText(tr("6 至 16 位本次访问码"));
  newPin();
  form->addRow(tr("访问码"), m_pin);
  m_sound = new QCheckBox(tr("共享全部系统声音（不含麦克风）"));
  form->addRow(m_sound);
  connect(m_sound, &QCheckBox::clicked, this, [this] {
    m_audioFailed = false;
    if (m_running && m_server.isListening())
      viewers();
  });
  m_start = new QPushButton(tr("开始网页共享"));
  m_start->setObjectName("webStart");
  m_start->setMinimumHeight(36);
  m_start->setAutoDefault(false);
  form->addRow(m_start);
  m_qr = new QLabel(tr("开始后扫码观看"));
  m_qr->setFixedSize(168, 168);
  m_qr->setAlignment(Qt::AlignCenter);
  m_qr->setStyleSheet("border:1px solid #606b7d;border-radius:6px;");
  upper->addWidget(m_qr);
  auto *address = new QHBoxLayout;
  m_url = new QLabel(tr("尚未共享"));
  m_url->setTextInteractionFlags(Qt::TextSelectableByMouse);
  m_copy = new QPushButton(tr("复制免输码链接"));
  m_copy->setToolTip(tr("获得链接的人可直接观看，剪贴板同步可能将链接发到其他设备。停止共享后链接失效。"));
  m_copy->setEnabled(false);
  address->addWidget(m_url, 1);
  address->addWidget(m_copy);
  layout->addLayout(address);
  m_state = new QLabel;
  m_state->setWordWrap(true);
  m_state->setTextFormat(Qt::PlainText);
  layout->addWidget(m_state);
  auto *bottom = new QHBoxLayout;
  m_list = new QListWidget;
  m_list->setMaximumHeight(130);
  bottom->addWidget(m_list, 1);
  auto *actions = new QVBoxLayout;
  m_mute = new QPushButton(tr("静音 / 恢复"));
  m_remove = new QPushButton(tr("移除并阻止该 IP"));
  actions->addWidget(m_mute);
  actions->addWidget(m_remove);
  actions->addStretch();
  bottom->addLayout(actions);
  layout->addLayout(bottom);
  connect(m_refresh, &QPushButton::clicked, this, &WebShare::reload);
  connect(m_start, &QPushButton::clicked, this, [this] {
    if (m_running)
      stop(tr("共享已停止，访问码已刷新"));
    else
      start();
  });
  connect(m_copy, &QPushButton::clicked, this, [this] { qApp->clipboard()->setText(m_server.invitation()); });
  connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
    m_remove->setEnabled(row >= 0);
    m_mute->setEnabled(row >= 0 && m_sound->isChecked());
  });
  connect(m_remove, &QPushButton::clicked, this, [this] {
    if (const auto *item = m_list->currentItem())
      m_server.ban(item->data(Qt::UserRole).toULongLong());
  });
  connect(m_mute, &QPushButton::clicked, this, [this] {
    if (const auto *item = m_list->currentItem())
      m_server.mute(item->data(Qt::UserRole).toULongLong());
  });
  connect(&m_server, &WebStream::changed, this, &WebShare::viewers);
  connect(&m_timer, &QTimer::timeout, this, &WebShare::capture);
  connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop({}); });
  for (auto *b : findChildren<QPushButton *>())
    b->setAutoDefault(false);
  reload();
  viewers();
}

WebShare::~WebShare()
{
  m_server.disconnect(this);
  stop({});
}

void WebShare::reject()
{
  // QDialog routes both the title-bar close button and Escape through reject().
  if (m_server.isListening()) {
    hide();
    return;
  }
  stop(tr("共享已停止"));
  QDialog::reject();
}

void WebShare::endSharing()
{
  stop(tr("共享已停止，访问码已刷新"));
}

void WebShare::showBanner()
{
  if (m_banner) {
    m_banner->showNormal();
    m_banner->raise();
  }
}

void WebShare::armEscape()
{
  qApp->installEventFilter(this);
#ifdef Q_OS_WIN
  if (qApp->platformName() == "windows") {
    m_globalEscape = RegisterHotKey(nullptr, 0x4d4a, MOD_ALT | MOD_NOREPEAT, VK_ESCAPE);
    if (m_globalEscape)
      qApp->installNativeEventFilter(this);
  }
#elif defined(DC_CAPTURE_X11)
  if (qApp->platformName() != "xcb" || m_wayland)
    return;
  int index = 0;
  auto *connection = xcb_connect(nullptr, &index);
  if (xcb_connection_has_error(connection)) {
    xcb_disconnect(connection);
    return;
  }
  const auto *setup = xcb_get_setup(connection);
  auto screen = xcb_setup_roots_iterator(setup);
  while (index-- && screen.rem)
    xcb_screen_next(&screen);
  const auto first = setup->min_keycode;
  auto cookie = xcb_get_keyboard_mapping(connection, first, setup->max_keycode - first + 1);
  auto *map = xcb_get_keyboard_mapping_reply(connection, cookie, nullptr);
  int code = 0;
  if (map && map->keysyms_per_keycode) {
    auto *symbols = xcb_get_keyboard_mapping_keysyms(map);
    for (int i = first; i <= setup->max_keycode; ++i)
      if (symbols[(i - first) * map->keysyms_per_keycode] == 0xff1b) {
        code = i;
        break;
      }
  }
  std::free(map);
  if (!screen.rem || !code) {
    xcb_disconnect(connection);
    return;
  }
  for (int locks : {0, 2, 16, 18}) {
    auto grab = xcb_grab_key_checked(connection, 0, screen.data->root, XCB_MOD_MASK_1 | locks, code,
                                     XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
    if (auto *error = xcb_request_check(connection, grab)) {
      std::free(error);
      xcb_disconnect(connection);
      return;
    }
  }
  m_xcb = connection;
  m_globalEscape = true;
  m_notifier = new QSocketNotifier(xcb_get_file_descriptor(connection), QSocketNotifier::Read, this);
  connect(m_notifier, &QSocketNotifier::activated, this, [this] {
    while (auto *e = xcb_poll_for_event(m_xcb)) {
      const bool pressed = (e->response_type & 127) == XCB_KEY_PRESS;
      std::free(e);
      if (pressed) {
        Q_EMIT emergencyStop();
        endSharing();
        return;
      }
    }
  });
#endif
}

void WebShare::disarmEscape()
{
  qApp->removeEventFilter(this);
#ifdef Q_OS_WIN
  if (m_globalEscape) {
    qApp->removeNativeEventFilter(this);
    UnregisterHotKey(nullptr, 0x4d4a);
  }
#elif defined(DC_CAPTURE_X11)
  if (m_xcb) {
    m_notifier->setEnabled(false);
    m_notifier->deleteLater();
    m_notifier = nullptr;
    xcb_disconnect(m_xcb);
    m_xcb = nullptr;
  }
#endif
  m_globalEscape = false;
}

bool WebShare::nativeEventFilter(const QByteArray &, void *message, qintptr *)
{
#ifdef Q_OS_WIN
  auto *msg = static_cast<MSG *>(message);
  if (m_globalEscape && msg->message == WM_HOTKEY && msg->wParam == 0x4d4a) {
    Q_EMIT emergencyStop();
    endSharing();
    return true;
  }
#else
  Q_UNUSED(message);
#endif
  return false;
}

bool WebShare::eventFilter(QObject *object, QEvent *event)
{
  if (m_running && event->type() == QEvent::KeyPress) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->keyCombination() == QKeyCombination(Qt::AltModifier, Qt::Key_Escape)) {
      Q_EMIT emergencyStop();
      endSharing();
      return true;
    }
  }
  return QDialog::eventFilter(object, event);
}

void WebShare::newPin()
{
  m_pin->setText(QString::number(QRandomGenerator::system()->bounded(100000, 1000000)));
}

QImage WebShare::qr(const QString &url)
{
  const auto code = qrcodegen::QrCode::encodeText(url.toLatin1().constData(), qrcodegen::QrCode::Ecc::MEDIUM);
  const int scale = qMax(1, 160 / (code.getSize() + 8));
  QImage image((code.getSize() + 8) * scale, (code.getSize() + 8) * scale, QImage::Format_RGB32);
  image.fill(Qt::white);
  QPainter p(&image);
  for (int y = 0; y < code.getSize(); ++y)
    for (int x = 0; x < code.getSize(); ++x)
      if (code.getModule(x, y))
        p.fillRect((x + 4) * scale, (y + 4) * scale, scale, scale, Qt::black);
  return image;
}

void WebShare::reload()
{
  const auto previous = m_network->currentData();
  m_network->clear();
  for (const auto &nic : QNetworkInterface::allInterfaces()) {
    if (!nic.flags().testFlag(QNetworkInterface::IsRunning) || nic.flags().testFlag(QNetworkInterface::IsLoopBack))
      continue;
    for (const auto &entry : nic.addressEntries()) {
      auto ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv4Protocol || (!ip.isPrivateUse() && !ip.isLinkLocal()) ||
          entry.prefixLength() <= 0)
        continue;
      m_network->addItem(nic.humanReadableName() + " · " + ip.toString(), ip.toString());
      m_network->setItemData(m_network->count() - 1, entry.prefixLength(), Qt::UserRole + 1);
    }
  }
  if (m_network->findData(previous) >= 0)
    m_network->setCurrentIndex(m_network->findData(previous));
  m_source->clear();
  m_monitors.clear();
  m_windows.clear();
  if (m_wayland) {
    m_source->addItem(tr("由系统选择显示器或窗口"));
  } else {
    for (auto *screen : qApp->screens()) {
      m_monitors.append(screen);
      m_source->addItem(tr("显示器 %1 · %2").arg(m_monitors.size()).arg(screen->name()));
    }
    m_windows = WindowSource::list();
    for (const auto &w : std::as_const(m_windows))
      m_source->addItem(tr("窗口 · %1").arg(w.title.left(72)));
  }
  m_start->setEnabled(m_network->count() && m_source->count());
  m_state->setText(
      m_network->count() ? tr("可同时观看的设备上限为 8 台") : tr("未找到可用的局域网网卡，请检查网络后刷新。")
  );
}

void WebShare::start()
{
  const auto pin = m_pin->text().trimmed();
  if (pin.size() < 6 || pin.toUtf8().size() > 64) {
    m_state->setText(tr("请设置至少 6 位的访问码。"));
    return;
  }
  m_pin->setText(pin);
  m_running = true;
  m_source->setEnabled(false);
  m_network->setEnabled(false);
  m_refresh->setEnabled(false);
  m_pin->setReadOnly(true);
  m_port->setEnabled(false);
  m_audioFailed = false;
  m_start->setText(tr("停止网页共享"));
  if (m_wayland) {
#ifdef DC_SHARE_PORTAL
    m_portal = new PortalScreen(this);
    connect(m_portal, &PortalScreen::opened, this, &WebShare::listen);
    connect(m_portal, &PortalScreen::failed, this, [this] { stop(tr("系统未授权或已结束共享")); });
    m_state->setText(tr("请在系统弹窗中选择一个共享源。"));
    m_portal->start(false, true);
#else
    stop(tr("当前构建未启用 Wayland 采集"));
#endif
    return;
  }
  const auto index = m_source->currentIndex();
  m_window = {};
  m_screen.clear();
  if (index >= 0 && index < m_monitors.size())
    m_screen = m_monitors.at(index);
  else
    m_window = m_windows.value(index - m_monitors.size());
  if (!m_screen && !m_window.id) {
    stop(tr("共享源已消失，请刷新"));
    return;
  }
  listen();
}

void WebShare::listen()
{
  if (!m_running)
    return;
  const QHostAddress ip(m_network->currentData().toString());
  if (!m_server.start(
          ip, m_network->currentData(Qt::UserRole + 1).toInt(), quint16(m_port->value()), m_pin->text().toUtf8()
      )) {
    stop(tr("无法监听该地址或端口，请刷新网卡或更换端口"));
    return;
  }
#ifdef Q_OS_WIN
  // Only duplicate the explicitly selected output. A window or an unknown
  // monitor must never fall back to sharing the primary desktop.
  if (m_screen && !m_screen->name().isEmpty() && qApp->platformName() == "windows")
    m_desktop = std::make_shared<DesktopDuplication>(m_screen->name());
#endif
  m_url->setText(m_server.url());
  m_copy->setEnabled(true);
  m_qr->setPixmap(QPixmap::fromImage(qr(m_server.url())));
  m_banner = new QDialog(nullptr, Qt::Tool | Qt::WindowStaysOnTopHint);
  m_banner->setWindowTitle("DeskConnect");
  auto *row = new QHBoxLayout(m_banner);
  auto *label = new QLabel;
  label->setObjectName("viewerCount");
  row->addWidget(label);
  auto *manage = new QPushButton(tr("管理"));
  manage->setObjectName("manageWebShare");
  row->addWidget(manage);
  connect(manage, &QPushButton::clicked, this, [this] {
    showNormal();
    raise();
    activateWindow();
  });
  auto *end = new QPushButton(tr("停止网页共享"));
  row->addWidget(end);
  connect(end, &QPushButton::clicked, this, &WebShare::endSharing);
  m_banner->setWindowTitle(tr("DeskConnect · 关闭隐藏浮窗"));
  armEscape();
  m_banner->move(qApp->primaryScreen()->availableGeometry().topLeft() + QPoint(20, 20));
  m_banner->show();
  setWindowTitle(tr("DeskConnect · 网页共享中（关闭此窗口后继续共享）"));
  m_pin->deselect();
  m_timer.setTimerType(Qt::PreciseTimer);
  m_timer.start(100);
  status();
}

void WebShare::stop(const QString &message)
{
  if (!m_running)
    return;
  m_running = false;
  disarmEscape();
  Q_EMIT sharingStatus({});
  setWindowTitle(tr("DeskConnect · 网页共享"));
  m_busy = m_stillBusy = false;
  ++m_generation;
  m_timer.stop();
  m_server.stop();
#ifdef Q_OS_WIN
  m_desktop.reset();
#endif
  m_encoder.reset();
  m_jpegDue = QDeadlineTimer(0);
  if (m_audio) {
    delete m_audio;
    m_audio = nullptr;
  }
#ifdef DC_SHARE_PORTAL
  if (m_portal) {
    m_portal->disconnect(this);
    m_portal->deleteLater();
    m_portal = nullptr;
  }
#endif
  if (m_banner) {
    m_banner->disconnect(this);
    m_banner->hide();
    m_banner->deleteLater();
    m_banner.clear();
  }
  m_network->setEnabled(true);
  m_source->setEnabled(true);
  m_refresh->setEnabled(true);
  m_port->setEnabled(true);
  m_pin->setReadOnly(false);
  m_pin->setEchoMode(QLineEdit::Normal);
  newPin();
  m_audioFailed = false;
  m_start->setText(tr("开始网页共享"));
  m_url->setText(tr("尚未共享"));
  m_copy->setEnabled(false);
  m_qr->setText(tr("开始后扫码观看"));
  m_state->setText(message);
}

void WebShare::status()
{
  const auto text =
      tr("网页共享中 · %1 / 8 人 · %2").arg(m_server.count()).arg(m_sound->isChecked() ? tr("系统声音") : tr("仅画面"));
  m_state->setText(
      m_audioFailed ? tr("系统声音采集失败，画面仍在共享。检查默认播放设备后重新勾选声音即可重试。") : text
  );
  if (m_banner) {
    Q_EMIT sharingStatus(text + (m_globalEscape ? tr(" · Alt+Esc 结束") : tr(" · Alt+Esc 仅在应用内有效")));
    m_banner->findChild<QLabel *>("viewerCount")->setText(text);
    m_banner->adjustSize();
  }
}

void WebShare::viewers()
{
  const auto previous = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toULongLong() : 0;
  m_list->clear();
  m_mute->setEnabled(false);
  m_remove->setEnabled(false);
  for (const auto &viewer : m_server.viewers()) {
    const auto mode = viewer.negotiating ? tr("连接中") : viewer.rtc ? QStringLiteral("WebRTC") : QStringLiteral("JPEG");
    auto *item = new QListWidgetItem(
        QString("#%1   %2   %3   %4").arg(viewer.id).arg(viewer.address, mode, viewer.muted ? tr("已静音") : QString()),
        m_list
    );
    item->setData(Qt::UserRole, viewer.id);
    item->setToolTip(viewer.rtc || viewer.negotiating ? tr("WebRTC 低延迟播放，声音开启时使用 Opus")
                                : tr("JPEG 兼容播放。若始终未切换到 WebRTC，请检查浏览器的 H.264 支持和局域网 UDP 连接。"));
    if (viewer.id == previous)
      m_list->setCurrentItem(item);
  }
  if (!m_running)
    return;
  if (m_server.count())
    m_pin->setEchoMode(QLineEdit::Password);
  if (!m_server.hasVideoPeers())
    m_encoder.reset();
  status();
  if (m_server.count())
    m_server.broadcast('S', QByteArray(1, m_audioFailed ? 2 : char(m_sound->isChecked())));
  if (!m_server.count() || !m_sound->isChecked()) {
    if (m_audio) {
      delete m_audio;
      m_audio = nullptr;
    }
    return;
  }
  if (!m_audio) {
    qInfo() << "Web share: starting default output monitor";
    m_audio = new SystemAudio;
    connect(
        m_audio, &SystemAudio::samples, this,
        [this, received = false, audible = false](const QByteArray &pcm) mutable {
          if (sender() == m_audio && m_audio) {
            if (!received) {
              received = true;
              qInfo() << "Web share: received first system audio packet";
            }
            if (!audible && std::any_of(pcm.cbegin(), pcm.cend(), [](char c) { return c != 0; })) {
              audible = true;
              qInfo() << "Web share: detected non-silent system audio";
            }
            m_audio->consumed();
            m_server.broadcast('A', pcm);
          }
        },
        Qt::QueuedConnection
    );
    connect(
        m_audio, &SystemAudio::failed, this,
        [this] {
          if (!m_audio || sender() != m_audio)
            return;
          qWarning() << "Web share: system audio capture failed";
          m_audioFailed = true;
          m_sound->setChecked(false);
          viewers();
        },
        Qt::QueuedConnection
    );
    m_audio->start();
  }
}

void WebShare::capture()
{
  if (m_busy)
    return;
  if (!m_server.hasVideoPeers() && (m_stillBusy || !m_server.jpegViewers())) {
    m_timer.start(m_server.count() ? 34 : 100);
    return;
  }
  m_timer.stop();
  const auto capturedAt = m_server.elapsedMs();
  QImage image;
  bool duplicate = false;
#ifdef Q_OS_WIN
  duplicate = m_desktop && m_screen;
#endif
#ifdef DC_SHARE_PORTAL
  if (m_portal) {
    image = m_portal->frame();
    if (image.isNull()) {
      m_timer.start(34);
      return;
    }
  } else
#endif
      if (m_screen && !duplicate) {
    const auto bounds = m_screen->geometry();
    image = m_screen->grabWindow(0, 0, 0, bounds.width(), bounds.height()).toImage();
    if (!image.isNull() && bounds.contains(QCursor::pos())) {
      QPainter p(&image);
      p.setRenderHint(QPainter::Antialiasing);
      p.setPen(QPen(Qt::black, 3));
      p.drawEllipse(QCursor::pos() - bounds.topLeft(), 7, 7);
      p.setPen(QPen(Qt::white, 1.5));
      p.drawEllipse(QCursor::pos() - bounds.topLeft(), 7, 7);
    }
  }
  if (image.isNull() && !m_window.id && !duplicate) {
    stop(tr("显示器不可用，已停止共享"));
    return;
  }
  const bool rtc = m_server.hasVideoPeers();
  const bool jpeg = !m_stillBusy && m_server.jpegViewers() && (!rtc || m_jpegDue.hasExpired());
  const auto quality = ShareQuality::selected(m_quality);
  const bool restart = rtc && m_server.takeKeyRequest();
  if (rtc && !m_encoder)
    m_encoder = std::make_shared<VideoCodec>();
  if (!rtc)
    m_encoder.reset();
  struct Frame
  {
    QByteArray video, still;
    QImage forJpeg;
    bool key = false;
  };
  m_busy = true;
  auto *job = new QFutureWatcher<Frame>(this);
  connect(job, &QFutureWatcherBase::finished, this, [this, job, capturedAt, generation = m_generation, rtc, quality] {
    job->deleteLater();
    if (generation != m_generation || !m_running)
      return;
    m_busy = false;
    if (!m_screen && !m_window.id && !m_portal) {
      stop(tr("显示器不可用，已停止共享"));
      return;
    }
    const auto frame = job->result();
#ifdef Q_OS_WIN
    if (m_desktop && frame.video.isEmpty() && frame.still.isEmpty()) {
      m_desktop.reset();
      m_timer.start(1);
      return;
    }
#endif
    if (rtc && frame.video.isEmpty())
      m_server.fallbackAll();
    if (frame.still.isEmpty() && frame.video.isEmpty()) {
      stop(tr("无法采集所选内容，窗口可能已关闭、最小化或不支持捕获。"));
      return;
    }
    if (!frame.video.isEmpty())
      m_server.video(frame.video, capturedAt, frame.key);
    // A legacy browser must not make the low-latency stream wait for
    // a full-resolution JPEG. At most one extra image is held per share.
    if (!frame.forJpeg.isNull() && m_server.jpegViewers()) {
      m_stillBusy = true;
      auto *still = new QFutureWatcher<QByteArray>(this);
      connect(still, &QFutureWatcherBase::finished, this, [this, still, generation, capturedAt] {
        still->deleteLater();
        if (generation != m_generation || !m_running)
          return;
        m_stillBusy = false;
        const auto data = still->result();
        if (data.isEmpty() || !m_server.jpegViewers())
          return;
        m_server.broadcast('F', data, capturedAt);
        m_jpegDue = QDeadlineTimer(ShareQuality::nextCaptureMs(data.size(), m_server.elapsedMs() - capturedAt,
                                                              m_server.jpegViewers()));
      });
      still->setFuture(QtConcurrent::run([pixels = frame.forJpeg, quality] { return ShareQuality::encode(pixels, quality); }));
    }
    const auto work = m_server.elapsedMs() - capturedAt;
    const int wait = ShareQuality::nextCaptureMs(frame.still.size(), work, m_server.jpegViewers());
    if (!frame.still.isEmpty()) {
      m_server.broadcast('F', frame.still, capturedAt);
      m_jpegDue = QDeadlineTimer(wait);
    }
    m_timer.start(m_server.hasVideoPeers() ? qMax(1, 17 - int(work)) : wait);
  });
  job->setFuture(QtConcurrent::run([image, window = m_window, quality,
                                    encoder = m_encoder, jpeg, restart
#ifdef Q_OS_WIN
                                    , desktop = m_desktop
#endif
                                    ] {
    Frame frame;
    auto pixels = window.id ? window.grab() : image;
#ifdef Q_OS_WIN
    if (desktop)
      pixels = desktop->grab();
#endif
    if (encoder) {
      if (restart)
        encoder->restart();
      frame.video = encoder->encode(pixels, quality, frame.key);
    }
    if (frame.video.isEmpty())
      frame.still = ShareQuality::encode(pixels, quality);
    else if (jpeg)
      frame.forJpeg = pixels;
    return frame;
  }));
}
