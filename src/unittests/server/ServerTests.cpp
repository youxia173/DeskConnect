/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2014 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ServerTests.h"
#include "server/ClipboardSnapshot.h"
#include "common/GameMouseKey.h"
#include "common/GameMousePolicy.h"

void ServerTests::clipboardBitmapRouting()
{
  using deskflow::server::ClipboardSnapshot;
  const ClipboardSnapshot image{std::string("aa\0bb", 5), "phone", 27, true};
  QVERIFY(image.mirrorsBitmap("phone", 27, image.data));
  QVERIFY(!image.mirrorsBitmap("phone", 27, std::string("aa\0cc", 5)));
  QVERIFY(!image.mirrorsBitmap("phone", 28, image.data));
  QVERIFY(!image.mirrorsBitmap("other", 27, image.data));
  QVERIFY(!image.shouldRestore("phone", false, 10));
  QVERIFY(!image.shouldRestore("host", true, 10));
  QVERIFY(image.shouldRestore("other", false, image.data.size()));
  QVERIFY(!image.shouldRestore("other", false, image.data.size() - 1));
  QVERIFY(!ClipboardSnapshot{}.shouldRestore("other", false, 10));
  const ClipboardSnapshot text{"hello", "phone", 27, false};
  QVERIFY(!text.mirrorsBitmap("phone", 27, text.data));
  QVERIFY(text.shouldRestore("phone", false, 10));
}

void ServerTests::gameMousePolicy()
{
  using namespace gameMouse;
  Policy p;
  QVERIFY(!p.begin(modeFrom(0)));
  QVERIFY(!p.report(false));
  QVERIFY(p.report(true));
  QVERIFY(!p.toggle());
  QVERIFY(!p.report(true)); // heartbeat must not cancel manual exit
  QVERIFY(!p.report(false));
  QVERIFY(p.report(true));
  QVERIFY(!p.report(false));
  QVERIFY(p.toggle());
  QVERIFY(p.report(false));
  QVERIFY(!p.toggle());
  QVERIFY(p.begin(modeFrom(1)));
  QVERIFY(p.report(false));
  QVERIFY(!p.toggle());
  QVERIFY(!p.report(true));
  QVERIFY(!p.begin(modeFrom(2)));
  QVERIFY(!p.report(true));
  QVERIFY(p.toggle());
  QVERIFY(p.report(false));
  QVERIFY(!p.begin(Mode::Smart));

  CaptureProbe probe;
  QVERIFY(!probe.observe(true));
  QVERIFY(!probe.observe(false));
  QVERIFY(!probe.observe(true));
  QVERIFY(probe.observe(true));
  QVERIFY(probe.active());
  for (int i = 0; i < 11; ++i)
    QVERIFY(!probe.observe(true));
  QVERIFY(probe.observe(true));
  QVERIFY(!probe.observe(false));
  QVERIFY(probe.observe(false));
  QVERIFY(!probe.active());
  probe.reset();
  QVERIFY(!probe.active());
}

void ServerTests::gameShortcut()
{
  using namespace gameMouse;
  QCOMPARE(parse("Ctrl+Shift+F9"), encode(kKeyF9, KeyModifierControl | KeyModifierShift | KeyModifierNumLock));
  QCOMPARE(parse("Ctrl+Alt+G"), encode('g', KeyModifierControl | KeyModifierAlt | KeyModifierCapsLock));
  QVERIFY(parse("Ctrl+F9") != encode(kKeyF9, KeyModifierControl | KeyModifierShift));
  QCOMPARE(parse("F12"), encode(kKeyF12, 0));
  QCOMPARE(parse(""), 0u);
  QCOMPARE(parse("A"), 0u);
  QCOMPARE(parse("Ctrl+F13"), 0u);
}
#include "server/EdgeReturnGuard.h"

#include "arch/Arch.h"
#include "base/EventQueue.h"
#include "base/Log.h"
#include "io/IStream.h"
#include "server/ClientProxy1_0.h"
#include "server/Server.h"

void ServerTests::SwitchToScreenInfo_alloc_screen()
{
  auto actual = new Server::SwitchToScreenInfo("test");
  QCOMPARE(actual->m_screen, "test");
  delete actual;
}

void ServerTests::KeyboardBroadcastInfo_alloc_stateAndSceens()
{
  auto info = new Server::KeyboardBroadcastInfo(Server::KeyboardBroadcastInfo::State::kOn, "test");
  QCOMPARE(info->m_state, Server::KeyboardBroadcastInfo::State::kOn);
  QCOMPARE(info->m_screens, "test");
  delete info;
}

void ServerTests::clientCloseQueuesMessageWithoutWaitingForPeer()
{
  class BackloggedStream : public deskflow::IStream
  {
  public:
    QByteArray output;
    bool waitedForPeer = false;
    bool closed = false;
    void close() override
    {
      closed = true;
    }
    uint32_t read(void *, uint32_t) override
    {
      return 0;
    }
    void write(const void *data, uint32_t size) override
    {
      output.append(static_cast<const char *>(data), size);
    }
    void flush() override
    {
      waitedForPeer = true;
    }
    void shutdownInput() override
    {
    }
    void shutdownOutput() override
    {
    }
    void *getEventTarget() const override
    {
      return const_cast<BackloggedStream *>(this);
    }
    bool isReady() const override
    {
      return false;
    }
    uint32_t getSize() const override
    {
      return 0;
    }
    uint32_t getOutputSize() const override
    {
      return static_cast<uint32_t>(output.size());
    }
  };
  Arch arch;
  arch.init();
  Log log;
  EventQueue events;
  auto *stream = new BackloggedStream;
  ClientProxy1_0 client("stalled-peer", stream, &events);
  stream->output.clear();
  client.close(kMsgCClose);
  QVERIFY(!stream->waitedForPeer);
  QVERIFY(!stream->closed);
  QCOMPARE(stream->output, QByteArray(kMsgCClose));

  // Heartbeat expiry must release input synchronously. Stream shutdown
  // and the queued disconnection event can both take seconds.
  int releases = 0;
  client.setInputRelease([&] {
    QVERIFY(!stream->closed);
    QVERIFY(client.disconnecting());
    ++releases;
  });
  QVERIFY(events.dispatchEvent(Event(EventTypes::Timer, &client)));
  QCOMPARE(releases, 1);
  QVERIFY(stream->closed);
  QVERIFY(!events.dispatchEvent(Event(EventTypes::Timer, &client)));
  QCOMPARE(releases, 1);
}

void ServerTests::immediateEdgeReturn()
{
  using enum Direction;
  using namespace std::chrono_literals;
  EdgeReturnGuard guard;
  const auto start = EdgeReturnGuard::Clock::now();
  for (auto [from, back] : {std::pair{Left, Right}, {Right, Left}, {Top, Bottom}, {Bottom, Top}}) {
    guard.enter(from, start);
    QVERIFY(guard.blocks(back, start + 5ms));
    QVERIFY(!guard.blocks(from, start + 5ms));
    QVERIFY(!guard.blocks(back, start + 100ms));
    guard.observe(30, 30, 100, 100);
    QVERIFY(!guard.blocks(back, start + 15ms));
  }
  guard.enter(NoDirection, start);
  QVERIFY(!guard.blocks(Left, start));
}

QTEST_MAIN(ServerTests)
