/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ServerProxy.h"
#include "net/SecureSocket.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/Stopwatch.h"
#include "client/Client.h"
#ifdef _WIN32
#include "common/MouseDiagnostics.h"
#endif
#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/DeskflowException.h"
#include "deskflow/IPlatformScreen.h"
#include "deskflow/OptionTypes.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/Screen.h"
#include "deskflow/StreamChunker.h"
#include "deskflow/ipc/CoreIpc.h"
#include "filetransfer/FileReceiveSession.h"
#include "filetransfer/FileSend.h"
#include "filetransfer/FileTransfer.h"
#include "filetransfer/TransferProgress.h"
#include "io/IStream.h"
#include "io/StreamFilter.h"

#include <QFileInfo>
#include <QString>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstring>
#include <algorithm>

using deskflow::InputLatency;
using deskflow::InputLatencyMonitor;

ServerProxy::ServerProxy(Client *client, deskflow::IStream *stream, IEventQueue *events)
    : m_client(client),
      m_stream(stream),
      m_events(events)
{
  assert(m_client != nullptr);
  assert(m_stream != nullptr);

  // initialize modifier translation table
  for (KeyModifierID id = 0; id < kKeyModifierIDLast; ++id)
    m_modifierTranslationTable[id] = id;

  // handle data on stream
  m_events->addHandler(EventTypes::StreamInputReady, m_stream->getEventTarget(), [this](const auto &) {
    handleData();
  });
  // send heartbeat
  setKeepAliveRate(kKeepAliveRate);
}

ServerProxy::~ServerProxy()
{
  if (m_latencyTimer) {
    m_events->removeHandler(EventTypes::Timer, m_latencyTimer);
    m_events->deleteTimer(m_latencyTimer);
  }
  m_entered = false;
  updateGameProbe();
  if (m_clipboardFiles) {
    m_clipboardFiles.reset();
    m_client->getScreen()->getPlatformScreen()->clearDelayedFilePaste();
  }
  const bool recvActive = m_fileReceive.isActive();
  const bool sendActive = m_fileSend.isActive();
  m_fileSend.cancel(false);
  m_clipboardSender.cancel();
  m_fileReceive.reset();
  m_recvProgress.reset();
  m_sendProgress.reset();
  if (recvActive || sendActive) {
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|connection lost"));
  }
  setKeepAliveRate(-1.0);
  m_events->removeHandler(EventTypes::StreamInputReady, m_stream->getEventTarget());
}

void ServerProxy::resetKeepAliveAlarm()
{
  if (m_keepAliveAlarmTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_keepAliveAlarmTimer);
    m_events->deleteTimer(m_keepAliveAlarmTimer);
    m_keepAliveAlarmTimer = nullptr;
  }
  if (m_keepAliveAlarm > 0.0) {
    m_keepAliveAlarmTimer = m_events->newOneShotTimer(m_keepAliveAlarm, nullptr);
    m_events->addHandler(EventTypes::Timer, m_keepAliveAlarmTimer, [this](const auto &) { handleKeepAliveAlarm(); });
  }
}

void ServerProxy::setKeepAliveRate(double rate)
{
  m_keepAliveAlarm = rate * kKeepAlivesUntilDeath;
  resetKeepAliveAlarm();
}

void ServerProxy::handleData()
{
  // handle messages until there are no more.  first read message code.
  uint8_t code[4];
  uint32_t n = m_stream->read(code, 4);
  while (n != 0) {
    // verify we got an entire code
    if (n != 4) {
      LOG_ERR("incomplete message from server: %d bytes", n);
      requestDisconnect("incomplete message from server");
      return;
    }

    const bool input = !memcmp(code, "DM", 2) || !memcmp(code, "DK", 2);
    if (input)
      m_stream->noteInteractiveInput();
    // Never defer motion past another command or a change of coordinate mode.
    if ((m_compressMouse && memcmp(code, kMsgDMouseMove, 4)) ||
        (m_compressMouseRelative && memcmp(code, kMsgDMouseRelMove, 4)))
      flushCompressedMouse();

    // Time actual input processing separately from the connection RTT.
    const auto started = input ? InputLatencyMonitor::nowUs() : 0;
    LOG_VERBOSE("msg from server: %c%c%c%c", code[0], code[1], code[2], code[3]);
    try {
      switch ((this->*m_parser)(code)) {
        using enum ConnectionResult;
      case Okay:
        break;

      case Unknown:
        LOG_ERR("invalid message from server: %c%c%c%c", code[0], code[1], code[2], code[3]);
        // not possible to determine message boundaries
        // read the whole stream to discard unkonwn data
        while (m_stream->read(nullptr, 4))
          ;
        break;

      case Disconnect:
        return;
      }
    } catch (const BadClientException &e) {
      LOG_ERR("protocol error from server: %s", e.what());
      ProtocolUtil::writef(m_stream, kMsgEBad);
      requestDisconnect("invalid message from server");
      return;
    }

    if (input)
      m_latency.noteDispatch(InputLatencyMonitor::nowUs() - started);

    // next message
    n = m_stream->read(code, 4);
  }

  flushCompressedMouse();
}

ServerProxy::ConnectionResult ServerProxy::parseHandshakeMessage(const uint8_t *code)
{
  using enum ConnectionResult;
  using enum deskflow::core::ConnectionRefusal;

  if (memcmp(code, kMsgQInfo, 4) == 0) {
    queryInfo();
  }

  else if (memcmp(code, kMsgCInfoAck, 4) == 0) {
    infoAcknowledgment();
  }

  else if (memcmp(code, kMsgDSetOptions, 4) == 0) {
    setOptions();

    // handshake is complete
    m_parser = &ServerProxy::parseMessage;

    if (const auto missedKeyboardLayouts = m_layoutManager.getMissedLayouts(); !missedKeyboardLayouts.empty()) {
      LOG_WARN("server layouts missing on this computer: %s", missedKeyboardLayouts.c_str());
      ipcSendToClient("missingKeyboardLayouts", QString::fromStdString(missedKeyboardLayouts));
    }

    m_client->handshakeComplete();
    m_latencyTimer = m_events->newTimer(InputLatencyMonitor::intervalUs / 1.0e6, nullptr);
    m_events->addHandler(EventTypes::Timer, m_latencyTimer, [this](const auto &) { sampleLatency(); });
  }

  else if (memcmp(code, kMsgCResetOptions, 4) == 0) {
    resetOptions();
  }

  else if (memcmp(code, kMsgCKeepAlive, 4) == 0) {
    // echo keep alives and reset alarm
    ProtocolUtil::writef(m_stream, kMsgCKeepAlive);
    resetKeepAliveAlarm();
  }

  else if (memcmp(code, kMsgCNoop, 4) == 0) {
    // accept and discard no-op
  }

  else if (memcmp(code, kMsgCClose, 4) == 0) {
    // server wants us to hangup
    LOG_VERBOSE("recv close");
    requestDisconnect(nullptr);
    return Disconnect;
  }

  else if (memcmp(code, kMsgEIncompatible, 4) == 0) {
    int32_t major;
    int32_t minor;
    ProtocolUtil::readf(m_stream, kMsgEIncompatible + 4, &major, &minor);
    LOG_ERR("server has incompatible version %d.%d", major, minor);
    requestRefuseConnection(IncompatibleVersion, "server has incompatible version");
    return Disconnect;
  }

  else if (memcmp(code, kMsgEBusy, 4) == 0) {
    LOG_ERR("server already has a connected client with name \"%s\"", m_client->getName().c_str());
    requestRefuseConnection(AlreadyConnected, "server already has a connected client with our name");
    return Disconnect;
  }

  else if (memcmp(code, kMsgEUnknown, 4) == 0) {
    LOG_ERR("server refused client with name \"%s\"", m_client->getName().c_str());
    requestRefuseConnection(UnknownClient, "server refused client with our name");
    return Disconnect;
  }

  else if (memcmp(code, kMsgEBad, 4) == 0) {
    LOG_ERR("server disconnected due to a protocol error");
    requestRefuseConnection(ProtocolError, "server reported a protocol error");
    return Disconnect;
  } else if (memcmp(code, kMsgDLanguageSynchronisation, 4) == 0) {
    setServerLanguages();
  } else if (memcmp(code, kMsgCHostName, 4) == 0) {
    // Sent by server immediately after adopt, before DSET; must accept in handshake.
    std::string hostName;
    ProtocolUtil::readf(m_stream, kMsgCHostName + 4, &hostName);
    LOG_DEBUG("server host name: %s", hostName.c_str());
  } else {
    return Unknown;
  }

  return Okay;
}

ServerProxy::ConnectionResult ServerProxy::parseMessage(const uint8_t *code)
{
  using enum ConnectionResult;

  if (memcmp(code, kMsgInputReply, 4) == 0) {
    uint32_t sequence = 0;
    if (!m_inputProbes || m_stream->getSize() != 4 || !ProtocolUtil::readf(m_stream, kMsgInputReply + 4, &sequence))
      return Unknown;
    if (const auto sample = m_latency.reply(sequence, InputLatencyMonitor::nowUs()))
      reportLatency(*sample);
    else
      LOG_WARN("Ignoring unexpected input probe reply %u", sequence);
    return Okay; // No extra CNOP, input event, or heartbeat reset.
  }

  if (memcmp(code, kMsgDMouseMove, 4) == 0) {
    mouseMove();
  }

  else if (memcmp(code, kMsgDMouseRelMove, 4) == 0) {
    mouseRelativeMove();
  }

  else if (memcmp(code, kMsgDMouseWheel, 4) == 0) {
    mouseWheel();
  }

  else if (memcmp(code, kMsgDKeyDown, 4) == 0) {
    uint16_t id = 0;
    uint16_t mask = 0;
    uint16_t button = 0;
    ProtocolUtil::readf(m_stream, kMsgDKeyDown + 4, &id, &mask, &button);
    LOG_VERBOSE("recv key down id=0x%08x, mask=0x%04x, button=0x%04x", id, mask, button);

    keyDown(id, mask, button, "");
  }

  else if (memcmp(code, kMsgDKeyDownLang, 4) == 0) {
    std::string lang;
    uint16_t id = 0;
    uint16_t mask = 0;
    uint16_t button = 0;

    ProtocolUtil::readf(m_stream, kMsgDKeyDownLang + 4, &id, &mask, &button, &lang);
    LOG_VERBOSE("recv key down id=0x%08x, mask=0x%04x, button=0x%04x, lang=\"%s\"", id, mask, button, lang.c_str());

    keyDown(id, mask, button, lang);
  }

  else if (memcmp(code, kMsgDKeyUp, 4) == 0) {
    keyUp();
  }

  else if (memcmp(code, kMsgDMouseDown, 4) == 0) {
    mouseDown();
  }

  else if (memcmp(code, kMsgDMouseUp, 4) == 0) {
    mouseUp();
  }

  else if (memcmp(code, kMsgDKeyRepeat, 4) == 0) {
    keyRepeat();
  }

  else if (memcmp(code, kMsgCKeepAlive, 4) == 0) {
    // echo keep alives and reset alarm
    ProtocolUtil::writef(m_stream, kMsgCKeepAlive);
    resetKeepAliveAlarm();
  }

  else if (memcmp(code, kMsgCNoop, 4) == 0) {
    // accept and discard no-op
  }

  else if (memcmp(code, kMsgCEnter, 4) == 0) {
    enter();
  }

  else if (memcmp(code, kMsgCLeave, 4) == 0) {
    leave();
  }

  else if (memcmp(code, kMsgCClipboard, 4) == 0) {
    grabClipboard();
  }

  else if (memcmp(code, kMsgCScreenSaver, 4) == 0) {
    screensaver();
  }

  else if (memcmp(code, kMsgQInfo, 4) == 0) {
    queryInfo();
  }

  else if (memcmp(code, kMsgCInfoAck, 4) == 0) {
    infoAcknowledgment();
  }

  else if (memcmp(code, kMsgDClipboard, 4) == 0) {
    setClipboard();
  }

  else if (memcmp(code, kMsgCClipboardAck, 4) == 0) {
    // Server ACKs companion clipboard sync. Desktop clients ignore the payload.
    ClipboardID id = 0;
    ProtocolUtil::readf(m_stream, kMsgCClipboardAck + 4, &id);
    LOG_DEBUG("ignored clipboard ack id=%u", id);
  }

  else if (memcmp(code, kMsgDDragInfo, 4) == 0) {
    resetKeepAliveAlarm();
    dragInfoReceived();
  }

  else if (memcmp(code, "PFL1", 4) == 0) {
    uint32_t length = 0;
    if (m_peerBindAddress.isEmpty() || !ProtocolUtil::readf(m_stream, "%4i", &length) || length == 0 ||
        length > 32768 || length != m_stream->getSize())
      return Unknown;
    QByteArray roster(length, Qt::Uninitialized);
    if (m_stream->read(roster.data(), length) != length)
      return Unknown;
    ipcSendToClient(
        "peerRoster",
        QString::fromLatin1(roster.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals))
    );
  } else if (memcmp(code, kMsgDFileOffer, 4) == 0) {
    resetKeepAliveAlarm();
    fileOfferReceived();
  }

  else if (memcmp(code, kMsgDFileTransfer, 4) == 0) {
    resetKeepAliveAlarm();
    fileChunkReceived();
  }

  else if (memcmp(code, kMsgCResetOptions, 4) == 0) {
    resetOptions();
  }

  else if (memcmp(code, kMsgDSetOptions, 4) == 0) {
    setOptions();
  }

  else if (memcmp(code, kMsgDSecureInputNotification, 4) == 0) {
    secureInputNotification();
  }

  else if (memcmp(code, kMsgCHostName, 4) == 0) {
    // DeskConnect companion host-name advertisement; desktop clients ignore.
    std::string hostName;
    ProtocolUtil::readf(m_stream, kMsgCHostName + 4, &hostName);
    LOG_DEBUG("server host name: %s", hostName.c_str());
  }

  else if (memcmp(code, kMsgCClose, 4) == 0) {
    // server wants us to hangup
    LOG_VERBOSE("recv close");
    requestDisconnect(nullptr);
    return Disconnect;
  } else if (memcmp(code, kMsgEBad, 4) == 0) {
    LOG_ERR("server disconnected due to a protocol error");
    requestDisconnect("server reported a protocol error");
    return Disconnect;
  } else {
    return Unknown;
  }

  // send a reply.  this is intended to work around a delay when
  // running a linux server and an OS X (any BSD?) client.  the
  // client waits to send an ACK (if the system control flag
  // net.inet.tcp.delayed_ack is 1) in hopes of piggybacking it
  // on a data packet.  we provide that packet here.  i don't
  // know why a delayed ACK should cause the server to wait since
  // TCP_NODELAY is enabled.
  ProtocolUtil::writef(m_stream, kMsgCNoop);

  return Okay;
}

void ServerProxy::sampleLatency()
{
  const auto now = InputLatencyMonitor::nowUs();
  m_latency.tick(now);
  if (m_inputProbes) {
    if (!m_latency.pending())
      ProtocolUtil::writef(m_stream, kMsgInputProbe, m_latency.start(now));
    else
      reportLatency(m_latency.sample(0, now));
    return;
  }

  // Legacy hosts do not understand QIRT. Never send it without the option.
  auto *filter = dynamic_cast<StreamFilter *>(m_stream);
  if (auto *socket = filter ? dynamic_cast<TCPSocket *>(filter->getStream()) : nullptr)
    reportLatency(m_latency.sample(socket->roundTripUs(), now));
}

void ServerProxy::reportLatency(const InputLatency &sample)
{
  ipcSendToClient("inputLatency", sample.toIpc());
  const auto now = InputLatencyMonitor::nowUs();
  if (now >= m_nextLatencyLog &&
      (sample.current > 100000 || sample.dispatch > 20000 || sample.timerLag > 50000 || sample.jitter > 20000)) {
    const char *mode = sample.source == InputLatency::Source::Tcp ? "tcp" :
                       sample.source == InputLatency::Source::Waiting ? "waiting" : "probe";
    LOG_INFO("InputLatency %s (ms) current=%.1f p95=%.1f peak=%.1f jitter=%.1f dispatchPeak=%.1f timerLagPeak=%.1f",
             mode, sample.current / 1000.0, sample.p95 / 1000.0, sample.peak / 1000.0, sample.jitter / 1000.0,
             sample.dispatch / 1000.0, sample.timerLag / 1000.0);
    m_nextLatencyLog = now + InputLatencyMonitor::windowUs;
  }
}

void ServerProxy::handleKeepAliveAlarm()
{
  LOG_INFO("server is dead");
  requestDisconnect("server is not responding");
}

void ServerProxy::requestDisconnect(const char *message)
{
  m_events->addEvent(Event(
      EventTypes::ClientDisconnectRequested, m_stream->getEventTarget(),
      new Client::DisconnectRequest(Client::DisconnectRequest::Kind::Disconnect, message)
  ));
}

void ServerProxy::requestRefuseConnection(deskflow::core::ConnectionRefusal reason, const char *message)
{
  m_events->addEvent(Event(
      EventTypes::ClientDisconnectRequested, m_stream->getEventTarget(), new Client::DisconnectRequest(reason, message)
  ));
}

void ServerProxy::onInfoChanged()
{
  // ignore mouse motion until we receive acknowledgment of our info
  // change message.
  m_ignoreMouse = true;

  // send info update
  queryInfo();
}

bool ServerProxy::onGrabClipboard(ClipboardID id)
{
  LOG_VERBOSE("sending clipboard %d changed", id);
  ProtocolUtil::writef(m_stream, kMsgCClipboard, id, m_seqNum);
  return true;
}

void ServerProxy::onClipboardChanged(ClipboardID id, std::string data)
{
  LOG_DEBUG("sending clipboard %d seqnum=%d", id, m_seqNum);

  m_clipboardSender.sendClipboard(std::move(data), id, m_seqNum, m_stream, m_events);
}

void ServerProxy::flushCompressedMouse()
{
  if (!m_compressMouse && !m_compressMouseRelative)
    return;
  const auto started = InputLatencyMonitor::nowUs();
  if (m_compressMouse) {
    m_compressMouse = false;
    m_client->mouseMove(m_xMouse, m_yMouse);
  }
  if (m_compressMouseRelative) {
    m_compressMouseRelative = false;
    m_client->mouseRelativeMove(m_dxMouse, m_dyMouse);
    m_dxMouse = 0;
    m_dyMouse = 0;
  }
  m_latency.noteDispatch(InputLatencyMonitor::nowUs() - started);
}

void ServerProxy::sendInfo(const ClientInfo &info)
{
  LOG_VERBOSE("sending info shape=%d,%d %dx%d", info.m_x, info.m_y, info.m_w, info.m_h);
  ProtocolUtil::writef(m_stream, kMsgDInfo, info.m_x, info.m_y, info.m_w, info.m_h, 0, info.m_mx, info.m_my);
}

KeyID ServerProxy::translateKey(KeyID id) const
{
  static const KeyID s_translationTable[kKeyModifierIDLast][2] = {
      {kKeyNone, kKeyNone},     {kKeyShift_L, kKeyShift_R}, {kKeyControl_L, kKeyControl_R}, {kKeyAlt_L, kKeyAlt_R},
      {kKeyMeta_L, kKeyMeta_R}, {kKeySuper_L, kKeySuper_R}, {kKeyAltGr, kKeyAltGr}
  };

  KeyModifierID id2 = kKeyModifierIDNull;
  uint32_t side = 0;
  switch (id) {
  case kKeyShift_L:
    id2 = kKeyModifierIDShift;
    side = 0;
    break;

  case kKeyShift_R:
    id2 = kKeyModifierIDShift;
    side = 1;
    break;

  case kKeyControl_L:
    id2 = kKeyModifierIDControl;
    side = 0;
    break;

  case kKeyControl_R:
    id2 = kKeyModifierIDControl;
    side = 1;
    break;

  case kKeyAlt_L:
    id2 = kKeyModifierIDAlt;
    side = 0;
    break;

  case kKeyAlt_R:
    id2 = kKeyModifierIDAlt;
    side = 1;
    break;

  case kKeyAltGr:
    id2 = kKeyModifierIDAltGr;
    side = 1; // there is only one alt gr key on the right side
    break;

  case kKeyMeta_L:
    id2 = kKeyModifierIDMeta;
    side = 0;
    break;

  case kKeyMeta_R:
    id2 = kKeyModifierIDMeta;
    side = 1;
    break;

  case kKeySuper_L:
    id2 = kKeyModifierIDSuper;
    side = 0;
    break;

  case kKeySuper_R:
    id2 = kKeyModifierIDSuper;
    side = 1;
    break;

  default:
    break;
  }

  if (id2 != kKeyModifierIDNull) {
    return s_translationTable[m_modifierTranslationTable[id2]][side];
  } else {
    return id;
  }
}

KeyModifierMask ServerProxy::translateModifierMask(KeyModifierMask mask) const
{
  static const KeyModifierMask s_masks[kKeyModifierIDLast] = {0x0000,          KeyModifierShift, KeyModifierControl,
                                                              KeyModifierAlt,  KeyModifierMeta,  KeyModifierSuper,
                                                              KeyModifierAltGr};

  KeyModifierMask newMask = mask & ~(KeyModifierShift | KeyModifierControl | KeyModifierAlt | KeyModifierMeta |
                                     KeyModifierSuper | KeyModifierAltGr);
  if ((mask & KeyModifierShift) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDShift]];
  }
  if ((mask & KeyModifierControl) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDControl]];
  }
  if ((mask & KeyModifierAlt) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDAlt]];
  }
  if ((mask & KeyModifierAltGr) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDAltGr]];
  }
  if ((mask & KeyModifierMeta) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDMeta]];
  }
  if ((mask & KeyModifierSuper) != 0) {
    newMask |= s_masks[m_modifierTranslationTable[kKeyModifierIDSuper]];
  }
  return newMask;
}

void ServerProxy::updateGameProbe()
{
  if (m_entered && m_gameReports) {
    if (m_gameTimer)
      return;
    m_gameTimer = m_events->newTimer(0.03, nullptr);
    m_events->addHandler(EventTypes::Timer, m_gameTimer, [this](const auto &) {
      if (m_entered && m_gameReports && m_gameProbe.poll())
        ProtocolUtil::writef(m_stream, kMsgDGameCapture, m_seqNum, m_gameProbe.active() ? 1 : 0);
    });
  } else if (m_gameTimer) {
    m_events->removeHandler(EventTypes::Timer, m_gameTimer);
    m_events->deleteTimer(m_gameTimer);
    m_gameTimer = nullptr;
    m_gameProbe.reset();
  }
}

void ServerProxy::enter()
{
  // parse
  int16_t x;
  int16_t y;
  uint16_t mask;
  uint32_t seqNum;
  ProtocolUtil::readf(m_stream, kMsgCEnter + 4, &x, &y, &seqNum, &mask);
#ifdef _WIN32
  LOG_INFO("MouseCheck v3 client enter received seq=%u", seqNum);
#endif
  LOG_VERBOSE("recv enter, %d,%d %d %04x", x, y, seqNum, mask);

  // discard old compressed mouse motion, if any
  m_compressMouse = false;
  m_compressMouseRelative = false;
  m_dxMouse = 0;
  m_dyMouse = 0;
  m_seqNum = seqNum;
  m_serverLayout = "";
  m_isUserNotifiedAboutLayoutSyncError = false;

  // forward
  ipcSendToClient("inputFocus", QString::fromStdString(m_client->getName()));
  m_client->enter(x, y, seqNum, static_cast<KeyModifierMask>(mask), false);
  m_entered = true;
  updateGameProbe();
}

void ServerProxy::leave()
{
  m_entered = false;
  updateGameProbe();
  // parse
  LOG_VERBOSE("recv leave");

  // send last mouse motion
  flushCompressedMouse();

  // forward
  ipcSendToClient("inputFocus", QString());
  m_client->leave();
}

void ServerProxy::setClipboard()
{
  // parse
  ClipboardID id;
  uint32_t seq;

  auto r = ClipboardChunk::assemble(
      m_stream, m_clipboardDataCached, id, seq, m_clipboardChunkState, m_client->getMaximumClipboardReceiveSizeBytes()
  );

  if (r == TransferState::Started) {
    size_t size = ClipboardChunk::getExpectedSize(m_clipboardChunkState);
    LOG_DEBUG("receiving clipboard %d size=%zu", id, size);
  } else if (r == TransferState::Finished) {
    LOG_DEBUG("received clipboard %d size=%zu", id, m_clipboardDataCached.size());

    // forward
    Clipboard clipboard;
    clipboard.unmarshall(m_clipboardDataCached, 0);
    m_client->setClipboard(id, &clipboard);
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();

    LOG_INFO("received clipboard from server (id=%u, bytes=%zu)", static_cast<unsigned>(id),
             ClipboardChunk::getExpectedSize(m_clipboardChunkState));
  } else if (r == TransferState::Error) {
    // Keep the session alive; discard the bad transfer and wait for a retry.
    LOG_ERR("invalid clipboard data from server; discarding transfer");
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();
  }
}

void ServerProxy::grabClipboard()
{
  // parse
  ClipboardID id;
  uint32_t seqNum;
  ProtocolUtil::readf(m_stream, kMsgCClipboard + 4, &id, &seqNum);
  LOG_DEBUG("recv grab clipboard %d", id);

  // validate
  if (id >= kClipboardEnd) {
    return;
  }

  // forward
  m_client->grabClipboard(id);
}

void ServerProxy::keyDown(uint16_t id, uint16_t mask, uint16_t button, const std::string &lang)
{
  // get mouse up to date
  flushCompressedMouse();
  setActiveServerLanguage(lang);

  // translate
  KeyID id2 = translateKey(static_cast<KeyID>(id));
  KeyModifierMask mask2 = translateModifierMask(static_cast<KeyModifierMask>(mask));
  if (id2 != static_cast<KeyID>(id) || mask2 != static_cast<KeyModifierMask>(mask))
    LOG_VERBOSE("key down translated to id=0x%08x, mask=0x%04x", id2, mask2);

  // forward
  m_client->keyDown(id2, mask2, button, lang);
}

void ServerProxy::keyRepeat()
{
  // get mouse up to date
  flushCompressedMouse();

  // parse
  uint16_t id;
  uint16_t mask;
  uint16_t count;
  uint16_t button;
  std::string lang;
  ProtocolUtil::readf(m_stream, kMsgDKeyRepeat + 4, &id, &mask, &count, &button, &lang);
  LOG(
      (CLOG_VERBOSE "recv key repeat id=0x%08x, mask=0x%04x, count=%d, "
                    "button=0x%04x, lang=\"%s\"",
       id, mask, count, button, lang.c_str())
  );

  // translate
  KeyID id2 = translateKey(static_cast<KeyID>(id));
  KeyModifierMask mask2 = translateModifierMask(static_cast<KeyModifierMask>(mask));
  if (id2 != static_cast<KeyID>(id) || mask2 != static_cast<KeyModifierMask>(mask))
    LOG_VERBOSE("key repeat translated to id=0x%08x, mask=0x%04x", id2, mask2);

  // forward
  m_client->keyRepeat(id2, mask2, count, button, lang);
}

void ServerProxy::keyUp()
{
  // get mouse up to date
  flushCompressedMouse();

  // parse
  uint16_t id;
  uint16_t mask;
  uint16_t button;
  ProtocolUtil::readf(m_stream, kMsgDKeyUp + 4, &id, &mask, &button);
  LOG_VERBOSE("recv key up id=0x%08x, mask=0x%04x, button=0x%04x", id, mask, button);

  // translate
  KeyID id2 = translateKey(static_cast<KeyID>(id));
  KeyModifierMask mask2 = translateModifierMask(static_cast<KeyModifierMask>(mask));
  if (id2 != static_cast<KeyID>(id) || mask2 != static_cast<KeyModifierMask>(mask))
    LOG_VERBOSE("key up translated to id=0x%08x, mask=0x%04x", id2, mask2);

  // forward
  m_client->keyUp(id2, mask2, button);
}

void ServerProxy::mouseDown()
{
  // get mouse up to date
  flushCompressedMouse();

  // parse
  int8_t id;
  ProtocolUtil::readf(m_stream, kMsgDMouseDown + 4, &id);
  LOG_VERBOSE("recv mouse down id=%d", id);

  // forward
  m_client->mouseDown(static_cast<ButtonID>(id));
}

void ServerProxy::mouseUp()
{
  // get mouse up to date
  flushCompressedMouse();

  // parse
  int8_t id;
  ProtocolUtil::readf(m_stream, kMsgDMouseUp + 4, &id);
  LOG_VERBOSE("recv mouse up id=%d", id);

  // forward
  m_client->mouseUp(static_cast<ButtonID>(id));
}

void ServerProxy::mouseMove()
{
  // parse
  bool ignore;
  int16_t x;
  int16_t y;
  ProtocolUtil::readf(m_stream, kMsgDMouseMove + 4, &x, &y);

  // note if we should ignore the move
  ignore = m_ignoreMouse;
#ifdef _WIN32
  ++mouseDiagnostics::received;
  if (ignore)
    ++mouseDiagnostics::ignored;
#endif

  // compress mouse motion events if more input follows
  if (!ignore && !m_compressMouse && m_stream->isReady()) {
    m_compressMouse = true;
  }

  // if compressing then ignore the motion but record it
  if (m_compressMouse) {
    m_compressMouseRelative = false;
    ignore = true;
    m_xMouse = x;
    m_yMouse = y;
    m_dxMouse = 0;
    m_dyMouse = 0;
  }
  LOG_VERBOSE("recv mouse move %d,%d", x, y);

  // forward
  if (!ignore) {
    m_client->mouseMove(x, y);
  }
}

void ServerProxy::mouseRelativeMove()
{
  // parse
  bool ignore;
  int16_t dx;
  int16_t dy;
  ProtocolUtil::readf(m_stream, kMsgDMouseRelMove + 4, &dx, &dy);
#ifdef _WIN32
  ++mouseDiagnostics::relativeReceived;
#endif

  // note if we should ignore the move
  ignore = m_ignoreMouse;
#ifdef _WIN32
  ++mouseDiagnostics::received;
  if (ignore)
    ++mouseDiagnostics::ignored;
#endif

  // compress mouse motion events if more input follows
  if (!ignore && !m_compressMouseRelative && m_stream->isReady()) {
    m_compressMouseRelative = true;
  }

  // if compressing then ignore the motion but record it
  if (m_compressMouseRelative) {
    ignore = true;
    m_dxMouse += dx;
    m_dyMouse += dy;
  }
  LOG_VERBOSE("recv mouse relative move %d,%d", dx, dy);

  // forward
  if (!ignore) {
    m_client->mouseRelativeMove(dx, dy);
  }
}

void ServerProxy::mouseWheel()
{
  // get mouse up to date
  flushCompressedMouse();

  // parse
  int16_t xDelta;
  int16_t yDelta;
  ProtocolUtil::readf(m_stream, kMsgDMouseWheel + 4, &xDelta, &yDelta);
  LOG_VERBOSE("recv mouse wheel %+d,%+d", xDelta, yDelta);

  // forward
  m_client->mouseWheel(xDelta, yDelta);
}

void ServerProxy::screensaver()
{
  // parse
  int8_t on;
  ProtocolUtil::readf(m_stream, kMsgCScreenSaver + 4, &on);
  LOG_VERBOSE("recv screen saver on=%d", on);

  // forward
  m_client->screensaver(on != 0);
}

void ServerProxy::resetOptions()
{
  // parse
  LOG_VERBOSE("recv reset options");

  // forward
  m_gameReports = false;
  m_screenOffers = false;
  updateGameProbe();
  m_client->resetOptions();

  // reset keep alive
  setKeepAliveRate(kKeepAliveRate);

  // reset modifier translation table
  for (KeyModifierID id = 0; id < kKeyModifierIDLast; ++id) {
    m_modifierTranslationTable[id] = id;
  }
}

void ServerProxy::announceScreen(bool active)
{
  if (m_screenOffers)
    ProtocolUtil::writef(m_stream, kMsgDScreenOffer, static_cast<uint8_t>(active));
}

void ServerProxy::registerPeerFiles(int port)
{
  if (port == -1) {
    const auto screenRoute = SecureSocket::peerRoute(m_stream, true);
    ipcSendToClient("screenRoutes", QString::fromLatin1(
        QJsonDocument(QJsonObject{{QString(), screenRoute}}).toJson(QJsonDocument::Compact)
            .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)));
  }
  if (m_peerBindAddress.isEmpty())
    return;
  if (port == -1) {
    ipcSendToClient("peerBind", m_peerBindAddress);
  } else if (port == 0 || (port >= 1024 && port <= 65535)) {
    ProtocolUtil::writef(m_stream, "PFR1%2i", static_cast<uint16_t>(port));
  }
}

void ServerProxy::setOptions()
{
  // parse
  OptionsList options;
  ProtocolUtil::readf(m_stream, kMsgDSetOptions + 4, &options);
  LOG_VERBOSE("recv set options size=%d", options.size());

  if (options.size() % 2 != 0) {
    LOG_ERR("options are the incorrect size, can not process them");
    return;
  }

  // forward
  m_client->setOptions(options);
  m_peerBindAddress.clear();
  m_screenOffers = false;
  m_gameReports = false;
  for (size_t i = 0; i + 1 < options.size(); i += 2) {
    // This is a connection capability, unaffected by resetting input preferences.
    if (options[i] == kOptionInputProbe && options[i + 1] == 1)
      m_inputProbes = true;
    if (options[i] == kOptionScreenOffer && options[i + 1] == 1)
      m_screenOffers = !SecureSocket::peerRoute(m_stream, true).isEmpty();
    if (options[i] == kOptionGameCapture && options[i + 1] == 1)
      m_gameReports = true;
    if (options[i] == kOptionPeerFiles && options[i + 1] == 1 && deskflow::isFileTransferEnabled())
      m_peerBindAddress = SecureSocket::peerRoute(m_stream)["local"].toString();
  }
  updateGameProbe();
  registerPeerFiles(-1);
  for (size_t i = 0; i + 1 < options.size(); i += 2) {
    if (options[i] == kOptionClipboardFiles && options[i + 1] == 1 && !m_clipboardFiles) {
      m_clipboardFiles = std::make_unique<deskflow::ClipboardFiles>(
          m_events, m_client->getScreen()->getPlatformScreen(),
          [this](const std::string &message) {
            ProtocolUtil::writef(m_stream, kMsgDFileOffer, static_cast<uint16_t>(0), &message);
          },
          [this](const std::vector<std::string> &paths) {
            if (m_fileSend.isActive()) {
              return false;
            }
            sendFiles(paths);
            return m_fileSend.isActive();
          },
          [this]() {
            m_fileSend.cancel(false);
          },
          [this]() {
            if (m_fileReceive.isClipboardPaste()) m_fileReceive.reset();
          });
      const std::string hello = R"({"v":1,"op":"hello"})";
      ProtocolUtil::writef(m_stream, kMsgDFileOffer, static_cast<uint16_t>(0), &hello);
    }
  }

  // update modifier table
  for (uint32_t i = 0, n = (uint32_t)options.size(); i < n; i += 2) {
    KeyModifierID id = kKeyModifierIDNull;
    if (options[i] == kOptionModifierMapForShift) {
      id = kKeyModifierIDShift;
    } else if (options[i] == kOptionModifierMapForControl) {
      id = kKeyModifierIDControl;
    } else if (options[i] == kOptionModifierMapForAlt) {
      id = kKeyModifierIDAlt;
    } else if (options[i] == kOptionModifierMapForAltGr) {
      id = kKeyModifierIDAltGr;
    } else if (options[i] == kOptionModifierMapForMeta) {
      id = kKeyModifierIDMeta;
    } else if (options[i] == kOptionModifierMapForSuper) {
      id = kKeyModifierIDSuper;
    } else if (options[i] == kOptionHeartbeat) {
      // update keep alive
      setKeepAliveRate(1.0e-3 * static_cast<double>(options[i + 1]));
    }

    if (id != kKeyModifierIDNull) {
      m_modifierTranslationTable[id] = std::clamp<KeyModifierMask>(options[i + 1], 0, kKeyModifierIDLast - 1);
      LOG_VERBOSE("modifier %d mapped to %d", id, m_modifierTranslationTable[id]);
    }
  }
}

void ServerProxy::queryInfo()
{
  ClientInfo info;
  m_client->getShape(info.m_x, info.m_y, info.m_w, info.m_h);
  m_client->getCursorPos(info.m_mx, info.m_my);
  sendInfo(info);
}

void ServerProxy::infoAcknowledgment()
{
  LOG_VERBOSE("recv info acknowledgment");
  m_ignoreMouse = false;
}

void ServerProxy::secureInputNotification()
{
  std::string app;
  ProtocolUtil::readf(m_stream, kMsgDSecureInputNotification + 4, &app);
  LOG_INFO("application \"%s\" is blocking the keyboard", app.c_str());
}

void ServerProxy::setServerLanguages()
{
  std::string serverLayout;
  ProtocolUtil::readf(m_stream, kMsgDLanguageSynchronisation + 4, &serverLayout);
  m_layoutManager.setRemoteLayouts(serverLayout);
}

void ServerProxy::setActiveServerLanguage(const std::string_view &language)
{
  if (!language.empty() && (language.size() > 0)) {
    if (m_serverLayout != language) {
      m_isUserNotifiedAboutLayoutSyncError = false;
      m_serverLayout = language;
    }

    if (!m_layoutManager.isLayoutInstalled(m_serverLayout)) {
      if (!m_isUserNotifiedAboutLayoutSyncError) {
        LOG_WARN("current server layout is not installed on client");
        m_isUserNotifiedAboutLayoutSyncError = true;
      }
    } else {
      m_isUserNotifiedAboutLayoutSyncError = false;
    }
  } else {
    LOG_VERBOSE("active server layout is empty");
  }
}

void ServerProxy::offerClipboardFiles(const std::string &paths, bool force)
{
  if (m_clipboardFiles && deskflow::isFileTransferEnabled()) {
    if (!paths.empty()) {
      m_clipboardSender.cancel();
    }
    m_clipboardFiles->announce(paths, force);
  }
}

void ServerProxy::sendClipboardFiles()
{
  // File bodies are sent exclusively in response to a versioned paste request.
}

void ServerProxy::cancelFileTransfer()
{
  if (m_clipboardFiles) {
    m_clipboardFiles->cancel();
    m_clipboardFiles->sendFinished(false);
  }
  m_fileSend.cancel(false);
  m_fileReceive.reset();
  ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|transfer cancelled"));
}

void ServerProxy::setFileTransferFullSpeed()
{
  m_fileSend.setFullSpeedForSession();
}

void ServerProxy::sendFiles(const std::vector<std::string> &paths)
{
  if (!deskflow::isFileTransferEnabled()) {
    LOG_WARN("file transfer is disabled");
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|file transfer is disabled"));
    return;
  }

  if (m_fileSend.isActive()) {
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|another transfer is active"));
    return;
  }
  const std::string filesData = deskflow::clipboardDataFromPaths(paths);
  if (paths.empty()) {
    return;
  }
  if (!m_clipboardFiles && std::any_of(paths.begin(), paths.end(), [](const auto &path) {
        return QFileInfo(QString::fromStdString(path)).isDir();
      })) {
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|update both computers to transfer folders"));
    return;
  }
  m_sendProgress.setEmit([](const deskflow::TransferProgressInfo &info, double bps, int eta) {
    ipcSendToClient(
        QStringLiteral("fileTransfer"),
        QStringLiteral("progress|%1").arg(QString::fromStdString(deskflow::formatTransferProgressDetail(info, bps, eta)))
    );
  });
  m_sendProgress.reset();

  if (!m_fileSend.startPaths(
          m_stream, m_events, filesData, m_clipboardFiles != nullptr,
          [this, count = paths.size()](bool success) {
            if (m_clipboardFiles) {
              m_clipboardFiles->sendFinished(success);
            }
            if (success) {
              ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("ok|%1").arg(count));
            } else {
              ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|transfer failed"));
            }
          },
          [this](const deskflow::TransferProgressInfo &info) { m_sendProgress.report(info); }
      )) {
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|could not start transfer"));
    return;
  }

  LOG_INFO("sending %zu file(s) to server", paths.size());
  ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("sending|%1").arg(paths.size()));
}

void ServerProxy::applyReceivedFiles(const std::vector<std::string> &paths)
{
  if (paths.empty()) {
    return;
  }

  const QString dir = QFileInfo(QString::fromUtf8(paths.front().data(), static_cast<qsizetype>(paths.front().size())))
                          .absolutePath();
  LOG_INFO("received %zu file(s) in %s", paths.size(), qPrintable(dir));
  ipcSendToClient(QStringLiteral("fileReceived"), QStringLiteral("%1|%2").arg(paths.size()).arg(dir));
}

void ServerProxy::fileOfferReceived()
{
  uint16_t fileCount = 0;
  std::string info;
  if (!ProtocolUtil::readf(m_stream, kMsgDFileOffer + 4, &fileCount, &info)) {
    LOG_ERR("failed to read file offer from server");
    return;
  }
  if (m_clipboardFiles) {
    const auto object = QJsonDocument::fromJson(QByteArray::fromStdString(info)).object();
    if (object.value("op").toString() == "offer") {
      m_client->receivedClipboardFiles();
    }
    const bool wasWaiting = m_clipboardFiles->waiting();
    m_clipboardFiles->handle(info);
    if (wasWaiting && !m_clipboardFiles->waiting() && m_fileReceive.isClipboardPaste()) {
      m_fileReceive.reset();
    }
  }
}

void ServerProxy::dragInfoReceived()
{
  uint16_t fileCount = 0;
  std::string info;
  if (!ProtocolUtil::readf(m_stream, kMsgDDragInfo + 4, &fileCount, &info)) {
    LOG_ERR("failed to read drag info from server");
    return;
  }
  if (!deskflow::isFileTransferEnabled()) {
    return;
  }
  using Manifest = deskflow::ClipboardFiles::Manifest;
  const auto kind = m_clipboardFiles ? m_clipboardFiles->consumeManifest() : Manifest::Direct;
  if (kind == Manifest::Obsolete) return;
  auto names = deskflow::decodeDragInfo(info);
  if (names.empty() || (fileCount != 0 && names.size() != fileCount)) {
    return;
  }
  LOG_INFO("drag info from server: %zu file(s)", names.size());
  // A fresh offer replaces a cancelled or interrupted transfer on this stream.
  {
    m_recvProgress.setEmit([](const deskflow::TransferProgressInfo &info, double bps, int eta) {
      ipcSendToClient(
          QStringLiteral("fileTransfer"),
          QStringLiteral("progress|%1")
              .arg(QString::fromStdString(deskflow::formatTransferProgressDetail(info, bps, eta)))
      );
    });
    m_recvProgress.reset();
    const bool started = m_fileReceive.begin(names, deskflow::maxTransferBytes(), [this](const deskflow::TransferProgressInfo &info) {
      m_recvProgress.report(info);
    }, kind == Manifest::Paste);
    if (!started && m_clipboardFiles) {
      m_clipboardFiles->failed();
    }
  }
}

void ServerProxy::fileChunkReceived()
{
  uint8_t mark = 0;
  std::string data;
  if (!ProtocolUtil::readf(m_stream, kMsgDFileTransfer + 4, &mark, &data)) {
    LOG_ERR("failed to read file transfer chunk from server");
    return;
  }
  if (mark == ChunkType::FullSpeedReq) {
    // Acknowledge readiness so the server can lift its send limit safely.
    std::string empty;
    ProtocolUtil::writef(m_stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::FullSpeedAck), &empty);
    LOG_INFO("acked full-speed request from server");
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("fullSpeed|ready"));
    return;
  }
  if (!deskflow::isFileTransferEnabled()) {
    return;
  }
  if (m_clipboardFiles && m_clipboardFiles->discarding()) return;
  if (!m_fileReceive.isActive()) {
    LOG_WARN("file chunk from server without drag info");
    return;
  }
  if (m_clipboardFiles) {
    m_clipboardFiles->progress();
  }

  const auto state = m_fileReceive.onChunk(mark, data, deskflow::maxTransferBytes());
  if (state == TransferState::Finished) {
    if (m_fileReceive.isClipboardPaste()) {
      if (m_clipboardFiles) m_clipboardFiles->received(m_fileReceive.takePaste());
    } else {
      applyReceivedFiles(m_fileReceive.receivedPaths());
    }
    m_fileReceive.reset();
  } else if (state == TransferState::Error) {
    if (m_clipboardFiles) {
      m_clipboardFiles->failed();
    }
    LOG_ERR("file transfer from server failed");
    m_fileReceive.reset();
    m_recvProgress.reset();
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|transfer failed"));
  }
}
