/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "io/StreamBuffer.h"
#include "io/StreamFilter.h"

#include <array>
#include <mutex>

class IEventQueue;

//! Packetizing stream filter
/*!
Filters a stream to read and write packets.
*/
class PacketStreamFilter : public StreamFilter
{
public:
  PacketStreamFilter(IEventQueue *events, deskflow::IStream *stream, bool adoptStream = true);
  ~PacketStreamFilter() override = default;

  // IStream overrides
  void close() override;
  uint32_t read(void *buffer, uint32_t n) override;
  void write(const void *buffer, uint32_t n) override;
  void shutdownInput() override;
  void flush() override;
  void shutdownOutput() override;
  uint32_t getOutputSize() const override;
  bool isReady() const override;
  uint32_t getSize() const override;

protected:
  // StreamFilter overrides
  void filterEvent(const Event &) override;

private:
  void writePacket(const void *buffer, uint32_t count);
  void drainMotion();
  std::array<uint8_t, 8> m_motion{};
  bool m_pending = false;
  bool isReadyNoLock() const;
  bool readPacketSize();
  //! Read a bounded batch, yielding earlier during input.
  //! @return True when a complete packet first becomes readable.
  bool readMore();

private:
  mutable std::mutex m_mutex;
  uint32_t m_size = 0;
  StreamBuffer m_buffer;
  bool m_inputShutdown = false;
  IEventQueue *m_events = nullptr;
};
