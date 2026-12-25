/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ServerProxyTests.h"

#include "base/Event.h"
#include "base/IEventQueue.h"
#include "client/Client.h"
#include "client/ServerProxy.h"
#include "deskflow/AppUtil.h"
#include "deskflow/ProtocolTypes.h"
#include "io/IStream.h"
#include "deskflow/ipc/CoreIpcServer.h"
#include "server/ClientProxy1_6.h"
#include "deskflow/ClipboardResume.h"
#include "deskflow/ProtocolUtil.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "platform/MSWindowsClipboardBitmapConverter.h"
#endif

#include <QTest>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace {

class TestAppUtil : public AppUtil
{
public:
  int run() override
  {
    return 0;
  }

  std::vector<std::string> getKeyboardLayoutList() override
  {
    return {"en"};
  }

  std::string getCurrentLanguageCode() override
  {
    return "en";
  }
};

class FakeStream : public deskflow::IStream
{
public:
  void push(const std::string &bytes)
  {
    m_chunks.push_back(bytes);
  }

  void close() override
  {
    m_chunks.clear();
    m_inputShutdown = true;
  }

  uint32_t read(void *buffer, uint32_t size) override
  {
    if (m_inputShutdown || m_chunks.empty() || size == 0) {
      return 0;
    }

    auto &front = m_chunks.front();
    const size_t bytesToRead = std::min(static_cast<size_t>(size), front.size());
    if (buffer != nullptr) {
      std::memcpy(buffer, front.data(), bytesToRead);
    }

    front.erase(0, bytesToRead);
    if (front.empty()) {
      m_chunks.pop_front();
    }
    return static_cast<uint32_t>(bytesToRead);
  }

  std::string written;
  void write(const void *buffer, uint32_t length) override
  {
    written.append(static_cast<const char *>(buffer), length);
  }

  void flush() override
  {
  }

  void shutdownInput() override
  {
    close();
  }

  void shutdownOutput() override
  {
  }

  void *getEventTarget() const override
  {
    return const_cast<FakeStream *>(this);
  }

  bool isReady() const override
  {
    return !m_inputShutdown && !m_chunks.empty();
  }

  uint32_t getSize() const override
  {
    size_t total = 0;
    for (const auto &chunk : m_chunks) {
      total += chunk.size();
    }
    return static_cast<uint32_t>(std::min<size_t>(total, UINT32_MAX));
  }

private:
  std::deque<std::string> m_chunks;
  bool m_inputShutdown = false;
};

class RecordingEventQueue : public IEventQueue
{
public:
  ~RecordingEventQueue() override
  {
    for (const auto &event : m_addedEvents) {
      Event::deleteData(event);
    }
  }

  int loop() override
  {
    return 0;
  }

  void adoptBuffer(IEventQueueBuffer *) override
  {
  }

  bool getEvent(Event &, double = -1.0) override
  {
    return false;
  }

  bool dispatchEvent(const Event &event) override
  {
    const auto handler = m_handlers.find(HandlerKey{event.getType(), event.getTarget()});
    if (handler == m_handlers.end()) {
      return false;
    }

    const auto callback = handler->second;
    callback(event);
    return true;
  }

  void addEvent(Event &&event) override
  {
    m_addedEvents.emplace_back(std::move(event));
  }

  EventQueueTimer *newTimer(double, void *) override
  {
    return timer();
  }

  EventQueueTimer *newOneShotTimer(double, void *) override
  {
    return timer();
  }

  void deleteTimer(EventQueueTimer *) override
  {
  }

  void addHandler(EventTypes type, void *target, const EventHandler &handler) override
  {
    m_handlers[HandlerKey{type, target}] = handler;
  }

  void removeHandler(EventTypes type, void *target) override
  {
    m_handlers.erase(HandlerKey{type, target});
  }

  void removeHandlers(void *target) override
  {
    for (auto it = m_handlers.begin(); it != m_handlers.end();) {
      if (it->first.target == target) {
        it = m_handlers.erase(it);
      } else {
        ++it;
      }
    }
  }

  void waitForReady() const override
  {
  }

  void *getSystemTarget() override
  {
    return this;
  }

  EventQueueTimer *timer()
  {
    return reinterpret_cast<EventQueueTimer *>(&m_timerStorage);
  }

  const std::vector<Event> &addedEvents() const
  {
    return m_addedEvents;
  }

private:
  struct HandlerKey
  {
    EventTypes type;
    void *target;

    bool operator<(const HandlerKey &other) const
    {
      if (type != other.type) {
        return static_cast<uint32_t>(type) < static_cast<uint32_t>(other.type);
      }
      return std::less<void *>{}(target, other.target);
    }
  };

  int m_timerStorage = 0;
  std::map<HandlerKey, EventHandler> m_handlers;
  std::vector<Event> m_addedEvents;
};

class TestServerProxy : public ServerProxy
{
public:
  using ServerProxy::ServerProxy;

  bool parseHandshakeMessageReturnsDisconnect(const uint8_t *code)
  {
    return parseHandshakeMessage(code) == ConnectionResult::Disconnect;
  }
};

Client *undereferenceableClient()
{
  // These paths must queue cleanup without calling through to Client.
  return reinterpret_cast<Client *>(0x1);
}

TestAppUtil &testAppUtil()
{
  static TestAppUtil util;
  return util;
}

const Client::DisconnectRequest *disconnectRequest(const RecordingEventQueue &events)
{
  if (events.addedEvents().size() != 1) {
    return nullptr;
  }
  return static_cast<const Client::DisconnectRequest *>(events.addedEvents().front().getDataObject());
}

} // namespace

void ServerProxyTests::initTestCase()
{
  (void)testAppUtil();
  m_log.setFilter(LogLevel::Level::Debug);
}

void ServerProxyTests::handleKeepAliveAlarm_timeout_queuesDisconnectRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  ServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(events.dispatchEvent(Event(EventTypes::Timer, events.timer())));

  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto &event = events.addedEvents().front();
  QVERIFY(event.getType() == EventTypes::ClientDisconnectRequested);
  QCOMPARE(event.getTarget(), stream.getEventTarget());

  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Disconnect);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("server is not responding"));
}

void ServerProxyTests::handleData_incompleteMessage_queuesDisconnectRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  stream.push("DF");
  ServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));

  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto &event = events.addedEvents().front();
  QVERIFY(event.getType() == EventTypes::ClientDisconnectRequested);
  QCOMPARE(event.getTarget(), stream.getEventTarget());

  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Disconnect);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("incomplete message from server"));
}

void ServerProxyTests::parseHandshakeMessage_protocolError_queuesRefusalRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  TestServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(proxy.parseHandshakeMessageReturnsDisconnect(reinterpret_cast<const uint8_t *>(kMsgEBad)));
  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Refuse);
  QVERIFY(request->refusalReason() == deskflow::core::ConnectionRefusal::ProtocolError);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("server reported a protocol error"));
}

void ServerProxyTests::announceScreen_requiresNegotiation()
{
  RecordingEventQueue events;
  FakeStream stream;
  ServerProxy proxy(undereferenceableClient(), &stream, &events);
  stream.written.clear();
  proxy.announceScreen(true);
  proxy.announceScreen(false);
  QVERIFY(stream.written.empty());
  proxy.m_screenOffers = true;
  proxy.announceScreen(true);
  proxy.announceScreen(false);
  QCOMPARE(stream.written, std::string("DSOF\1DSOF\0", 10));
}

void ServerProxyTests::probeNegotiationAndEcho()
{
  new deskflow::core::ipc::CoreIpcServer(qApp); // No listening socket in tests.
  RecordingEventQueue events;
  FakeStream client;
  ServerProxy proxy(undereferenceableClient(), &client, &events);
  proxy.sampleLatency();
  QVERIFY(client.written.empty()); // No QIRT on a legacy connection.
  proxy.m_inputProbes = true;
  proxy.sampleLatency();
  QCOMPARE(client.written, std::string("QIRT\0\0\0\1", 8));
  proxy.sampleLatency();
  QCOMPARE(client.written.size(), size_t(8)); // Only one outstanding request.

  auto *stream = new FakeStream;
  ClientProxy1_5 host("test", stream, reinterpret_cast<Server *>(0x1), &events);
  stream->written.clear();
  stream->push(client.written.substr(4));
  QVERIFY(host.parseMessage(reinterpret_cast<const uint8_t *>(client.written.data())));
  QCOMPARE(stream->written, std::string("RIRT\0\0\0\1", 8));
  client.push(stream->written.substr(4));
  const auto *code = reinterpret_cast<const uint8_t *>(stream->written.data());
  QVERIFY(proxy.parseMessage(code) == ServerProxy::ConnectionResult::Okay);
  QVERIFY(!proxy.m_latency.pending());
  QCOMPARE(client.written.size(), size_t(8)); // No extra CNOP.
  stream->push("bad");
  QVERIFY(!host.parseMessage(reinterpret_cast<const uint8_t *>(client.written.data())));
}

void ServerProxyTests::bitmapResume()
{
  using namespace deskflow::clipboard;
  RecordingEventQueue events;
  auto *stream = new FakeStream;
  ClientProxy1_6 peer("test", stream, reinterpret_cast<Server *>(0x1), &events);
  Clipboard image;
  image.open(0);
  image.empty();
  image.add(IClipboard::Format::Bitmap, std::string("ab\0cd", 5));
  image.close();
  const auto wire = image.marshall();
  OptionsList options{kOptionClipboardSharing, 1};
  QVERIFY(!hasBitmapOffer(options));
  peer.offerBitmapResume(options, wire);
  stream->written.clear();
  peer.setOptions(options);
  QVERIFY(stream->written.starts_with("DSOP"));
  stream->push(stream->written.substr(4));
  OptionsList decoded;
  QVERIFY(ProtocolUtil::readf(stream, kMsgDSetOptions + 4, &decoded));
  QVERIFY(hasBitmapOffer(decoded));
  QVERIFY(matchesBitmapOffer(decoded, wire));
  auto changed = wire;
  changed.back() ^= 1;
  QVERIFY(!matchesBitmapOffer(decoded, changed));
  decoded.pop_back();
  QVERIFY(!hasBitmapOffer(decoded));

  FakeStream reply;
  ProtocolUtil::writef(&reply, kMsgCBitmapRetained, kClipboardClipboard);
  const auto confirm = [&]() {
    stream->push(reply.written.substr(4));
    return peer.parseMessage(reinterpret_cast<const uint8_t *>(reply.written.data()));
  };
  QVERIFY(confirm());
  stream->written.clear();
  for (int i = 0; i < 3; ++i)
    peer.setClipboard(kClipboardClipboard, &image);
  QVERIFY(stream->written.empty());

  // A new local copy must push even if the bytes match.
  peer.setClipboardDirty(kClipboardClipboard, true);
  peer.setClipboard(kClipboardClipboard, &image);
  QVERIFY(stream->written.starts_with("DCLP"));

  auto *otherStream = new FakeStream;
  ClientProxy1_6 other("other", otherStream, reinterpret_cast<Server *>(0x1), &events);
  OptionsList legacy;
  other.offerBitmapResume(legacy, wire);
  otherStream->written.clear();
  other.setClipboard(kClipboardClipboard, &image); // Legacy peer never confirms.
  QVERIFY(otherStream->written.starts_with("DCLP"));

  // A new grab invalidates a late confirmation for the previous bitmap.
  OptionsList pending;
  peer.offerBitmapResume(pending, wire);
  peer.grabClipboard(kClipboardClipboard);
  QVERIFY(confirm());
  stream->written.clear();
  peer.setClipboard(kClipboardClipboard, &image);
  QVERIFY(stream->written.starts_with("DCLP"));
}

#ifdef Q_OS_WIN
void ServerProxyTests::largeBitmapResume()
{
  // Exercise a real DIB handle without touching the user's system clipboard.
  std::string dib(sizeof(BITMAPINFOHEADER) + 3060 * 3060 * 4, '\0');
  auto *raw = reinterpret_cast<quint8 *>(dib.data());
  qToLittleEndian<quint32>(sizeof(BITMAPINFOHEADER), raw);
  qToLittleEndian<quint32>(3060, raw + 4);
  qToLittleEndian<quint32>(3060, raw + 8);
  qToLittleEndian<quint16>(1, raw + 12);
  qToLittleEndian<quint16>(32, raw + 14);
  auto serialize = [](const std::string &pixels) {
    Clipboard image;
    image.open(0);
    image.empty();
    image.add(IClipboard::Format::Bitmap, pixels);
    image.close();
    return image.marshall();
  };
  const auto wire = serialize(dib);
  QCOMPARE(wire.size(), size_t(37454452));
  const auto offer = deskflow::clipboard::bitmapOffer(wire);
  MSWindowsClipboardBitmapConverter converter;
  const auto handle = converter.fromIClipboard(dib);
  QVERIFY(handle != nullptr);
  auto retained = converter.toIClipboard(handle);
  GlobalFree(handle);
  QVERIFY(deskflow::clipboard::matchesBitmapOffer(offer, serialize(retained)));
  retained.back() ^= 1;
  QVERIFY(!deskflow::clipboard::matchesBitmapOffer(offer, serialize(retained)));
}

#endif

void ServerProxyTests::latencyWindow()
{
  deskflow::InputLatencyMonitor monitor;
  monitor.tick(0);
  monitor.tick(207000);
  monitor.noteDispatch(30000);
  monitor.noteDispatch(10);
  auto sample = monitor.sample(154000, 207000);
  for (int i = 1; i <= 19; ++i)
    sample = monitor.sample(12000, 207000 + i * 150000);
  QCOMPARE(sample.current, 12000);
  QCOMPARE(sample.peak, 154000);
  QCOMPARE(sample.p95, 12000);
  QCOMPARE(sample.average, 19100);
  QCOMPARE(sample.jitter, 142000 / 19);
  QCOMPARE(sample.dispatch, 30000);
  QCOMPARE(sample.timerLag, 57000);
  sample = monitor.sample(10000, 5207000);
  QCOMPARE(sample.peak, 12000);
  QCOMPARE(sample.dispatch, 0);
  QCOMPARE(sample.timerLag, 0);
  sample = monitor.sample(8000, 10207000);
  QCOMPARE(sample.peak, 8000);
  QCOMPARE(sample.jitter, 0);
  const auto decoded = deskflow::InputLatency::fromIpc(sample.toIpc());
  QVERIFY(decoded.has_value());
  QCOMPARE(decoded->peak, 8000);
  QCOMPARE(decoded->average, 8000);
  QVERIFY(!deskflow::InputLatency::fromIpc("1,-2,0,0,0,0,0"));
}

void ServerProxyTests::delayedProbe()
{
  deskflow::InputLatencyMonitor monitor;
  auto seq = monitor.start(1000);
  QVERIFY(!monitor.reply(seq + 1, 3000));
  QVERIFY(monitor.pending());
  auto waiting = monitor.sample(0, 151000);
  QVERIFY(waiting.source == deskflow::InputLatency::Source::Waiting);
  QCOMPARE(waiting.current, 150000);
  QCOMPARE(waiting.peak, 0);
  const auto late = monitor.reply(seq, 407000);
  QVERIFY(late.has_value());
  QCOMPARE(late->current, 406000);
  QCOMPARE(late->p95, 406000);
  QVERIFY(!monitor.reply(seq, 500000));
  seq = monitor.start(600000);
  const auto fast = monitor.reply(seq, 606000);
  QVERIFY(fast.has_value());
  QCOMPARE(fast->current, 6000);
  QCOMPARE(fast->peak, 406000);
  QCOMPARE(fast->jitter, 400000);
  QCOMPARE(fast->average, 206000);
}

QTEST_MAIN(ServerProxyTests)
