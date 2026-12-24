/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/PacketStreamFilter.h"
#include "base/IEventQueue.h"
#include "deskflow/ProtocolTypes.h"

#include <cstring>
#include <QtEndian>
#include <limits>

//
// PacketStreamFilter
//

PacketStreamFilter::PacketStreamFilter(IEventQueue *events, deskflow::IStream *stream, bool adoptStream)
    : StreamFilter(events, stream, adoptStream),
      m_events(events)
{
  // do nothing
}

void PacketStreamFilter::close()
{
  std::scoped_lock lock{m_mutex};
  m_size = 0;
  m_buffer.pop(m_buffer.getSize());
  m_pending = false;
  StreamFilter::close();
}

uint32_t PacketStreamFilter::read(void *buffer, uint32_t n)
{
  if (n == 0) {
    return 0;
  }

  std::scoped_lock lock{m_mutex};

  // if not enough data yet then give up
  if (!isReadyNoLock()) {
    return 0;
  }

  // read no more than what's left in the buffered packet
  if (n > m_size) {
    n = m_size;
  }

  // read it
  if (buffer != nullptr) {
    memcpy(buffer, m_buffer.peek(n), n);
  }
  m_buffer.pop(n);
  m_size -= n;

  // get next packet's size if we've finished with this packet and
  // there's enough data to do so.
  readPacketSize();

  if (m_inputShutdown && m_size == 0) {
    m_events->addEvent(Event(EventTypes::StreamInputShutdown, getEventTarget()));
  }

  return n;
}

void PacketStreamFilter::write(const void *buffer, uint32_t count)
{
  // Only coalesce consecutive motion when the previous write is still queued.
  // The first event on an idle link is sent immediately. All other packets
  // (especially buttons, keys and screen changes) are ordering barriers.
  const bool absolute = count == 8 && !memcmp(buffer, kMsgDMouseMove, 4);
  const bool relative = count == 8 && !memcmp(buffer, kMsgDMouseRelMove, 4);
  if (count >= 4 && (!memcmp(buffer, "DM", 2) || !memcmp(buffer, "DK", 2)))
    noteInteractiveInput();

  if ((absolute || relative) && getStream()->getOutputSize() != 0) {
    const auto *data = static_cast<const uint8_t *>(buffer);
    if (m_pending && memcmp(m_motion.data(), data, 4))
      drainMotion();
    if (m_pending && relative) {
      const int dx = qFromBigEndian<qint16>(data + 4) + qFromBigEndian<qint16>(m_motion.data() + 4);
      const int dy = qFromBigEndian<qint16>(data + 6) + qFromBigEndian<qint16>(m_motion.data() + 6);
      constexpr auto fits = [](int n) {
        return n >= std::numeric_limits<qint16>::min() && n <= std::numeric_limits<qint16>::max();
      };
      if (fits(dx) && fits(dy)) {
        qToBigEndian<qint16>(dx, m_motion.data() + 4);
        qToBigEndian<qint16>(dy, m_motion.data() + 6);
        return;
      }
      drainMotion();
    }
    memcpy(m_motion.data(), data, m_motion.size());
    m_pending = true;
    return;
  }
  drainMotion();
  writePacket(buffer, count);
}

void PacketStreamFilter::drainMotion()
{
  if (m_pending) {
    m_pending = false;
    writePacket(m_motion.data(), 8);
  }
}

void PacketStreamFilter::flush()
{
  drainMotion();
  StreamFilter::flush();
}

void PacketStreamFilter::shutdownOutput()
{
  drainMotion();
  StreamFilter::shutdownOutput();
}

uint32_t PacketStreamFilter::getOutputSize() const
{
  return StreamFilter::getOutputSize() + (m_pending ? 12u : 0u);
}

void PacketStreamFilter::writePacket(const void *buffer, uint32_t count)
{
  // Submit small input packets in one socket write, including the length.
  if (count <= 128) {
    uint8_t packet[132];
    qToBigEndian<quint32>(count, packet);
    if (count)
      memcpy(packet + 4, buffer, count);
    getStream()->write(packet, count + 4);
    return;
  }
  // write the length of the payload
  uint8_t length[4];
  length[0] = (uint8_t)((count >> 24) & 0xff);
  length[1] = (uint8_t)((count >> 16) & 0xff);
  length[2] = (uint8_t)((count >> 8) & 0xff);
  length[3] = (uint8_t)(count & 0xff);
  getStream()->write(length, sizeof(length));

  // write the payload
  getStream()->write(buffer, count);
}

void PacketStreamFilter::shutdownInput()
{
  std::scoped_lock lock{m_mutex};
  m_size = 0;
  m_buffer.pop(m_buffer.getSize());
  StreamFilter::shutdownInput();
}

bool PacketStreamFilter::isReady() const
{
  std::scoped_lock lock{m_mutex};
  return isReadyNoLock();
}

uint32_t PacketStreamFilter::getSize() const
{
  std::scoped_lock lock{m_mutex};
  return isReadyNoLock() ? m_size : 0;
}

bool PacketStreamFilter::isReadyNoLock() const
{
  return (m_size != 0 && m_buffer.getSize() >= m_size);
}

bool PacketStreamFilter::readPacketSize()
{
  // note -- m_mutex must be locked on entry

  if (m_size == 0 && m_buffer.getSize() >= 4) {
    uint8_t buffer[4];
    memcpy(buffer, m_buffer.peek(sizeof(buffer)), sizeof(buffer));
    m_buffer.pop(sizeof(buffer));
    m_size =
        ((uint32_t)buffer[0] << 24) | ((uint32_t)buffer[1] << 16) | ((uint32_t)buffer[2] << 8) | (uint32_t)buffer[3];
    if (m_size > PROTOCOL_MAX_MESSAGE_LENGTH) {
      m_events->addEvent(Event(EventTypes::StreamInputFormatError, getEventTarget()));
      return false;
    }
  }
  return true;
}

bool PacketStreamFilter::readMore()
{
  // note if we have whole packet
  bool wasReady = isReadyNoLock();

  // read more data
  char buffer[4096];
  constexpr uint32_t idleBudget = 256 * 1024;
  constexpr uint32_t inputBudget = 32 * 1024;
  const auto budget = interactive() ? inputBudget : idleBudget;
  uint32_t bytesRead = 0;
  uint32_t n = getStream()->read(buffer, sizeof(buffer));
  while (n > 0) {
    m_buffer.write(buffer, n);
    bytesRead += n;

    // if we don't yet have the next packet size then get it, if possible.
    // Note that we can't wait for whole pending data to arrive because it may be huge in
    // case of malicious or erroneous peer.
    if (!readPacketSize()) {
      break;
    }

    // Yield to packet consumers and timers even if the peer continuously
    // fills the socket. Otherwise a fast transfer can starve all input.
    if (bytesRead >= budget) {
      m_events->addEvent(Event(EventTypes::StreamInputReady, getStream()->getEventTarget()));
      break;
    }

    n = getStream()->read(buffer, sizeof(buffer));
  }

  // note if we now have a whole packet
  bool isReady = isReadyNoLock();

  // if we weren't ready before but now we are then send a
  // input ready event apparently from the filtered stream.
  return (wasReady != isReady);
}

void PacketStreamFilter::filterEvent(const Event &event)
{
  if (event.getType() == EventTypes::StreamOutputFlushed && m_pending) {
    drainMotion();
    return;
  }
  if (event.getType() == EventTypes::StreamInputReady) {
    std::scoped_lock lock{m_mutex};
    if (!readMore()) {
      return;
    }
  } else if (event.getType() == EventTypes::StreamInputShutdown) {
    // discard this if we have buffered data
    std::scoped_lock lock{m_mutex};
    m_inputShutdown = true;
    if (m_size != 0) {
      if (m_buffer.getSize() >= m_size) {
        // we have a complete packet, so we can process it before
        // shutting down.
        return;
      }
      // we have a partial packet, but the stream has shut down.
      // we'll never get the rest of the packet, so we should
      // signal an error and then shut down.
      m_events->addEvent(Event(EventTypes::StreamInputFormatError, getEventTarget()));
      m_size = 0;
    }
  }

  // pass event
  StreamFilter::filterEvent(event);
}
