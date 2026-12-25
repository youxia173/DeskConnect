/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "client/InputLatencyMonitor.h"
#include "common/Enums.h"
#include "common/GameMousePolicy.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardTypes.h"
#include "deskflow/KeyTypes.h"
#include "deskflow/KeyboardLayoutManager.h"
#include "deskflow/StreamChunker.h"
#include "filetransfer/FileReceiveSession.h"
#include "filetransfer/ClipboardFiles.h"
#include "filetransfer/FileSend.h"
#include "filetransfer/TransferProgress.h"

#include <vector>

class Client;
class ClientInfo;
class EventQueueTimer;
class IClipboard;
namespace deskflow {
class IStream;
}
class IEventQueue;

//! Proxy for server
/*!
This class acts a proxy for the server, converting calls into messages
to the server and messages from the server to calls on the client.
*/
class ServerProxy
{
public:
  void announceScreen(bool active);
  void registerPeerFiles(int port);
  /*!
  Process messages from the server on \p stream and forward to
  \p client.
  */
  ServerProxy(Client *client, deskflow::IStream *stream, IEventQueue *events);
  ServerProxy(ServerProxy const &) = delete;
  ServerProxy(ServerProxy &&) = delete;
  ~ServerProxy();

  ServerProxy &operator=(ServerProxy const &) = delete;
  ServerProxy &operator=(ServerProxy &&) = delete;

  //! @name manipulators
  //@{

  void onInfoChanged();
  bool onGrabClipboard(ClipboardID);
  //! Queue a serialized clipboard without a second conversion.
  //! @param[in] id Clipboard channel.
  //! @param[in] data Serialized clipboard, moved into the sender.
  void onClipboardChanged(ClipboardID id, std::string data);
  void sendClipboardFiles();
  void offerClipboardFiles(const std::string &paths, bool force = false);
  void sendFiles(const std::vector<std::string> &paths);
  void cancelFileTransfer();
  void setFileTransferFullSpeed();
  void applyReceivedFiles(const std::vector<std::string> &paths);

  //@}

protected:
  enum class ConnectionResult
  {
    Okay,
    Unknown,
    Disconnect
  };
  ConnectionResult parseHandshakeMessage(const uint8_t *code);
  ConnectionResult parseMessage(const uint8_t *code);

private:
  // if compressing mouse motion then send the last motion now
  void flushCompressedMouse();

  void sendInfo(const ClientInfo &);

  void resetKeepAliveAlarm();
  void setKeepAliveRate(double);

  // modifier key translation
  KeyID translateKey(KeyID) const;
  KeyModifierMask translateModifierMask(KeyModifierMask) const;

  // event handlers
  void handleData();
  void handleKeepAliveAlarm();
  void sampleLatency();
  void reportLatency(const deskflow::InputLatency &sample);
  void requestDisconnect(const char *message);
  void requestRefuseConnection(deskflow::core::ConnectionRefusal reason, const char *message);

  // message handlers
  void enter();
  void leave();
  void setClipboard();
  void grabClipboard();
  void keyDown(uint16_t id, uint16_t mask, uint16_t button, const std::string &lang);
  void keyRepeat();
  void keyUp();
  void mouseDown();
  void mouseUp();
  void mouseMove();
  void mouseRelativeMove();
  void mouseWheel();
  void screensaver();
  void resetOptions();
  void setOptions();
  void queryInfo();
  void infoAcknowledgment();
  void secureInputNotification();
  void setServerLanguages();
  void setActiveServerLanguage(const std::string_view &language);
  void dragInfoReceived();
  void fileChunkReceived();
  void fileOfferReceived();

private:
  using MessageParser = ConnectionResult (ServerProxy::*)(const uint8_t *);

  void updateGameProbe();
  gameMouse::CaptureProbe m_gameProbe;
  EventQueueTimer *m_gameTimer = nullptr;
  bool m_entered = false, m_gameReports = false;
  friend class ServerProxyTests;
  bool m_screenOffers = false;
  QString m_peerBindAddress;
  Client *m_client = nullptr;
  deskflow::IStream *m_stream = nullptr;

  uint32_t m_seqNum = 0;

  bool m_compressMouse = false;
  bool m_compressMouseRelative = false;
  int32_t m_xMouse = 0;
  int32_t m_yMouse = 0;
  int32_t m_dxMouse = 0;
  int32_t m_dyMouse = 0;

  bool m_ignoreMouse = false;

  KeyModifierID m_modifierTranslationTable[kKeyModifierIDLast];

  double m_keepAliveAlarm = 0.0;
  EventQueueTimer *m_keepAliveAlarmTimer = nullptr;
  EventQueueTimer *m_latencyTimer = nullptr;
  deskflow::InputLatencyMonitor m_latency;
  bool m_inputProbes = false;
  qint64 m_nextLatencyLog = 0;

  MessageParser m_parser = &ServerProxy::parseHandshakeMessage;
  IEventQueue *m_events = nullptr;
  std::string m_serverLayout = "";
  std::string m_clipboardDataCached;
  ClipboardChunkAssemblyState m_clipboardChunkState;
  StreamChunker m_clipboardSender;
  bool m_isUserNotifiedAboutLayoutSyncError = false;
  deskflow::KeyboardLayoutManager m_layoutManager;
  deskflow::FileReceiveSession m_fileReceive;
  std::unique_ptr<deskflow::ClipboardFiles> m_clipboardFiles;
  deskflow::FileSendSession m_fileSend;
  deskflow::TransferProgressReporter m_sendProgress;
  deskflow::TransferProgressReporter m_recvProgress;
};
