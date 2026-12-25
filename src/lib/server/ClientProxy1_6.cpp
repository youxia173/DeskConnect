/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_6.h"

#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardResume.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/StreamChunker.h"
#include "io/IStream.h"
#include "server/Server.h"

#include <cstring>

//
// ClientProxy1_6
//

ClientProxy1_6::ClientProxy1_6(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_5(name, stream, server, events),
      m_events(events)
{
  // do nothing
}

ClientProxy1_6::~ClientProxy1_6()
{
  m_clipboardSender.cancel();
}

void ClientProxy1_6::offerBitmapResume(OptionsList &options, const std::string &wire)
{
  const auto offer = deskflow::clipboard::bitmapOffer(wire);
  options.insert(options.end(), offer.begin(), offer.end());
  m_bitmapOffered = true;
}

bool ClientProxy1_6::parseMessage(const uint8_t *code)
{
  if (std::memcmp(code, kMsgCBitmapRetained, 4) != 0)
    return ClientProxy1_5::parseMessage(code);
  ClipboardID id;
  if (getStream()->getSize() != 1 || !ProtocolUtil::readf(getStream(), kMsgCBitmapRetained + 4, &id) ||
      id != kClipboardClipboard)
    return false;
  // A new copy or a screen entry can win the race with the handshake reply.
  if (m_bitmapOffered) {
    m_bitmapOffered = false;
    setClipboardDirty(kClipboardClipboard, false);
    LOG_INFO("client \"%s\" retained matching clipboard bitmap; skipping resend", getName().c_str());
  }
  return true;
}

void ClientProxy1_6::grabClipboard(ClipboardID id)
{
  if (id == kClipboardClipboard)
    m_bitmapOffered = false;
  ClientProxy1_5::grabClipboard(id);
}

void ClientProxy1_6::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  if (id == kClipboardClipboard)
    m_bitmapOffered = false;
  // ignore if this clipboard is already clean
  if (m_clipboard[id].m_dirty) {
    // this clipboard is now clean
    m_clipboard[id].m_dirty = false;
    Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);

    LOG_DEBUG("sending clipboard %d to \"%s\"", id, getName().c_str());

    m_clipboardSender.sendClipboard(m_clipboard[id].m_clipboard.marshall(), id, 0, getStream(), m_events);
  }
}

bool ClientProxy1_6::recvClipboard()
{
  // parse message
  ClipboardID id;
  uint32_t seq;

  auto r = ClipboardChunk::assemble(
      getStream(), m_clipboardDataCached, id, seq, m_clipboardChunkState, m_server->getMaximumClipboardSizeBytes()
  );

  if (r == TransferState::Started) {
    size_t size = ClipboardChunk::getExpectedSize(m_clipboardChunkState);
    LOG_DEBUG("receiving clipboard %d size=%zu", id, size);
  } else if (r == TransferState::Finished) {
    LOG(
        (CLOG_DEBUG "received client \"%s\" clipboard %d seqnum=%d, size=%zu", getName().c_str(), id, seq,
         m_clipboardDataCached.size())
    );
    // save clipboard
    m_clipboard[id].m_clipboard.unmarshall(m_clipboardDataCached, 0);
    m_clipboard[id].m_sequenceNumber = seq;
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();

    // notify
    auto *info = new ClipboardInfo;
    info->m_id = id;
    info->m_sequenceNumber = seq;
    m_events->addEvent(Event(EventTypes::ClipboardChanged, getEventTarget(), info));
  } else if (r == TransferState::Error) {
    // Do not drop the client — a bad clipboard chunk must not tear down
    // mouse/keyboard sharing (especially when a phone companion syncs).
    LOG_ERR("clipboard assemble error from \"%s\"; discarding transfer", getName().c_str());
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();
    return true;
  }

  return true;
}
