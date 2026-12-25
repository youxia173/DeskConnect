/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2026 DeskConnect Contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_5.h"

#include "base/Log.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "filetransfer/FileTransfer.h"
#include "io/IStream.h"
#include "server/Server.h"

#include <cstring>

//
// ClientProxy1_5
//

ClientProxy1_5::ClientProxy1_5(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_4(name, stream, server, events)
{
  // do nothing
}

void ClientProxy1_5::sendDragInfo(uint32_t fileCount, const char *info, size_t size)
{
  std::string data(info, size);
  ProtocolUtil::writef(getStream(), kMsgDDragInfo, static_cast<uint16_t>(fileCount), &data);
}

void ClientProxy1_5::fileChunkSending(uint8_t mark, char *data, size_t dataSize)
{
  std::string chunk(data, dataSize);
  ProtocolUtil::writef(getStream(), kMsgDFileTransfer, mark, &chunk);
}

bool ClientProxy1_5::parseMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgInputProbe, 4) == 0) {
    uint32_t sequence = 0;
    if (getStream()->getSize() != 4 || !ProtocolUtil::readf(getStream(), kMsgInputProbe + 4, &sequence))
      return false;
    ProtocolUtil::writef(getStream(), kMsgInputReply, sequence);
    return true;
  }
  if (memcmp(code, kMsgDScreenOffer, 4) == 0) {
    uint8_t active = 0;
    if (getStream()->getSize() != 1 || !ProtocolUtil::readf(getStream(), kMsgDScreenOffer + 4, &active) || active > 1)
      return false;
    m_server->onScreenOffer(this, active != 0);
    return true;
  }
  if (memcmp(code, kMsgDGameCapture, 4) == 0) {
    uint32_t sequence = 0;
    uint8_t capture = 0;
    if (getStream()->getSize() != 5 || !ProtocolUtil::readf(getStream(), kMsgDGameCapture + 4, &sequence, &capture) ||
        capture > 1)
      return false;
    m_server->onGameCapture(this, sequence, capture != 0);
    return true;
  }
  if (memcmp(code, "PFR1", 4) == 0) {
    uint16_t port = 0;
    if (getStream()->getSize() != 2 || !ProtocolUtil::readf(getStream(), "%2i", &port))
      return false;
    m_server->registerPeerFiles(this, port);
    return true;
  }
  if (memcmp(code, "DCAR", 4) == 0) {
    // Fixed body: enabled byte + UUID, no unbounded strings or ADB work here.
    uint8_t body[33];
    if (getStream()->getSize() != sizeof(body) || getStream()->read(body, sizeof(body)) != sizeof(body) || body[0] > 1)
      return false;
    const std::string id(reinterpret_cast<char *>(body + 1), 32);
    if (id.find_first_not_of("0123456789abcdef") != std::string::npos)
      return false;
    m_server->onAndroidRecovery(this, id, body[0] == 1);
  } else if (memcmp(code, kMsgDFileTransfer, 4) == 0) {
    fileChunkReceived();
  } else if (memcmp(code, kMsgDDragInfo, 4) == 0) {
    dragInfoReceived();
  } else if (memcmp(code, kMsgCFileRequest, 4) == 0) {
    m_server->onClipboardFileRequest(this);
  } else if (memcmp(code, kMsgDFileOffer, 4) == 0) {
    uint16_t count = 0;
    std::string message;
    if (ProtocolUtil::readf(getStream(), kMsgDFileOffer + 4, &count, &message)) {
      m_server->onClipboardFileOffer(this, message);
    }
  } else {
    return ClientProxy1_4::parseMessage(code);
  }

  return true;
}

void ClientProxy1_5::fileChunkReceived()
{
  uint8_t mark = 0;
  std::string data;
  if (!ProtocolUtil::readf(getStream(), kMsgDFileTransfer + 4, &mark, &data)) {
    LOG_ERR("failed to read file transfer chunk from \"%s\"", getName().c_str());
    return;
  }
  m_server->onFileChunk(this, mark, data);
}

void ClientProxy1_5::dragInfoReceived()
{
  uint16_t fileCount = 0;
  std::string info;
  if (!ProtocolUtil::readf(getStream(), kMsgDDragInfo + 4, &fileCount, &info)) {
    LOG_ERR("failed to read drag info from \"%s\"", getName().c_str());
    return;
  }
  m_server->onDragInfo(this, fileCount, info);
}
