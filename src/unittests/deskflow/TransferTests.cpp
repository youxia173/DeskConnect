/*
 * SPDX-FileCopyrightText: (C) 2026 DeskConnect Contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "arch/Arch.h"
#include "base/EventQueue.h"
#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/PacketStreamFilter.h"
#include "deskflow/StreamChunker.h"
#include "filetransfer/FileReceiveSession.h"
#include "filetransfer/ReceiveDirectory.h"
#include "filetransfer/ClipboardFiles.h"
#include "filetransfer/ClipboardCache.h"
#include <QStandardPaths>
#include "io/IStream.h"
#include "io/StreamBuffer.h"
#include "net/ISocketMultiplexerJob.h"
#include "net/NetworkAddress.h"
#include "net/SecureSocket.h"
#include "net/SocketMultiplexer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFileInfo>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#ifdef DESKCONNECT_TEST_WINDOWS_PASTE
#include "platform/MSWindowsFileDataObject.h"
#include <shlobj.h>
#endif

namespace {
class ContinuousStream : public deskflow::IStream
{
public:
  static constexpr uint32_t packetSize = 65536;
  uint64_t bytesRead = 0;
  uint64_t remaining = uint64_t(packetSize + 4) * 1024;
  void close() override
  {
  }
  void flush() override
  {
  }
  void shutdownInput() override
  {
  }
  void shutdownOutput() override
  {
  }
  void write(const void *, uint32_t) override
  {
  }
  void *getEventTarget() const override
  {
    return const_cast<ContinuousStream *>(this);
  }
  bool isReady() const override
  {
    return remaining != 0;
  }
  uint32_t getSize() const override
  {
    return static_cast<uint32_t>(remaining);
  }
  uint32_t read(void *buffer, uint32_t count) override
  {
    count = static_cast<uint32_t>(std::min<uint64_t>(count, remaining));
    auto *out = static_cast<char *>(buffer);
    for (uint32_t i = 0; i < count; ++i) {
      const auto pos = (bytesRead + i) % (packetSize + 4);
      if (out)
        out[i] = pos == 1 ? 1 : 0;
    }
    bytesRead += count;
    remaining -= count;
    return count;
  }
};

class RetrySocket : public SecureSocket
{
public:
  using SecureSocket::SecureSocket;
  using Result = JobResult;
  int writes = 0;
  std::function<void()> onWrite;
  JobResult doWrite() override
  {
    ++writes;
    if (onWrite)
      onWrite();
    return JobResult::New;
  }
};
} // namespace

class TransferTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void initTestCase()
  {
    m_arch.init();
    QStandardPaths::setTestModeEnabled(true);
    QVERIFY(m_temp.isValid());
    Settings::setSettingsFile(m_temp.filePath("settings.ini"));
    Settings::setStateFile(m_temp.filePath("state.ini"));
    Settings::setValue(Settings::FileTransfer::ReceiveDir, m_temp.path());
    m_log.setFilter(LogLevel::Level::Error);
  }

  //! Verify interactive peers yield after a header and respect pending input.
  void clipboardYieldsToInput()
  {
    struct Peer : ContinuousStream
    {
      uint32_t backlog = 0;
      size_t packets = 0;
      //! Count clipboard packets, discarding their payload.
      void write(const void *, uint32_t) override { ++packets; }
      //! @return Simulated number of bytes waiting to be written.
      uint32_t getOutputSize() const override { return backlog; }
    } slow, fast;
    EventQueue events;
    StreamChunker sender, other;
    const std::string image(512 * 1024, 'a');
    slow.noteInteractiveInput();
    sender.sendClipboard(image, kClipboardClipboard, 1, &slow, &events);
    QCOMPARE(slow.packets, size_t{1});
    slow.backlog = 4096;
    sender.sendClipboard(image, kClipboardSelection, 1, &slow, &events);
    QCOMPARE(slow.packets, size_t{1});
    other.sendClipboard(image, kClipboardClipboard, 1, &fast, &events);
    QVERIFY(fast.packets > slow.packets);
    sender.cancel();
    other.cancel();
  }

  //! Large packets spanning multiple interactive batches remain readable.
  void interactiveReceiveBudget()
  {
    EventQueue events;
    ContinuousStream source;
    PacketStreamFilter peer(&events, &source, false);
    peer.noteInteractiveInput();
    for (int i = 0; i < 3; ++i) {
      const auto before = source.bytesRead;
      events.dispatchEvent(Event(EventTypes::StreamInputReady, source.getEventTarget()));
      QVERIFY(source.bytesRead - before <= 32 * 1024);
    }
    QVERIFY(peer.isReady());
    QCOMPARE(peer.read(nullptr, ContinuousStream::packetSize), ContinuousStream::packetSize);
  }

  void perPeerMotionAndBarriers()
  {
    struct Peer : ContinuousStream
    {
      QByteArray wire;
      int calls = 0;
      void write(const void *p, uint32_t n) override
      {
        ++calls;
        wire.append(static_cast<const char *>(p), n);
      }
      uint32_t getOutputSize() const override { return static_cast<uint32_t>(wire.size()); }
    } slow, fast;
    EventQueue events;
    PacketStreamFilter a(&events, &slow, false), b(&events, &fast, false);
    auto move = [](PacketStreamFilter &peer, const char *op, int x, int y) {
      char data[8];
      memcpy(data, op, 4);
      qToBigEndian<qint16>(x, data + 4);
      qToBigEndian<qint16>(y, data + 6);
      peer.write(data, sizeof(data));
    };
    move(a, "DMMV", 1, 2);
    QCOMPARE(slow.calls, 1);
    QVERIFY(a.interactive());
    QVERIFY(!b.interactive());
    for (int i = 0; i < 8000; ++i)
      move(a, "DMMV", i, -i);
    QCOMPARE(slow.calls, 1);
    QCOMPARE(a.getOutputSize(), 24u);
    move(b, "DMMV", 8, 9);
    QCOMPARE(fast.calls, 1);
    QCOMPARE(fast.wire.toHex(), QByteArray("00000008444d4d5600080009"));
    a.write("DMDN\1", 5);
    QCOMPARE(slow.calls, 3);
    QCOMPARE(qFromBigEndian<qint16>(slow.wire.constData() + 20), 7999);
    QCOMPARE(qFromBigEndian<qint16>(slow.wire.constData() + 22), -7999);
    QVERIFY(slow.wire.endsWith("DMDN\1"));
    move(a, "DMRM", 32000, -32000);
    move(a, "DMRM", 700, -700);
    move(a, "DMRM", 100, -100);
    QCOMPARE(slow.calls, 4);
    QCOMPARE(qFromBigEndian<qint16>(slow.wire.constData() + slow.wire.size() - 4), 32700);
    move(a, "DMMV", 42, 10);
    QCOMPARE(slow.calls, 5);
    QVERIFY(slow.wire.endsWith(QByteArray::fromHex("444d524d0064ff9c")));
    slow.wire.clear();
    events.dispatchEvent(Event(EventTypes::StreamOutputFlushed, slow.getEventTarget()));
    QCOMPARE(slow.wire.toHex(), QByteArray("00000008444d4d56002a000a"));
    move(a, "DMMV", 77, 88);
    a.write("DKUP", 4);
    move(a, "DMMV", 99, 111);
    a.write("COUT", 4);
    QVERIFY(slow.wire.endsWith(QByteArray::fromHex(
        "00000008444d4d56004d005800000004444b555000000008444d4d560063006f00000004434f5554")));
    move(a, "DMRM", 1, 2);
    a.close();
    slow.wire.clear();
    events.dispatchEvent(Event(EventTypes::StreamOutputFlushed, slow.getEventTarget()));
    QVERIFY(slow.wire.isEmpty());
  }

  void continuousBufferReclaimsConsumedMemory()
  {
    StreamBuffer buffer;
    const std::string chunk(64 * 1024, 'x');
    buffer.write(chunk.data(), static_cast<uint32_t>(chunk.size()));
    buffer.write(chunk.data(), static_cast<uint32_t>(chunk.size()));
    // 256 MiB through a queue which never becomes empty.
    for (int i = 0; i < 4096; ++i) {
      const auto size = buffer.getSize();
      const auto *bytes = static_cast<const char *>(buffer.peek(size));
      QVERIFY(std::all_of(bytes, bytes + size, [](char c) { return c == 'x'; }));
      size_t allocated = 0;
      for (const auto &part : buffer.m_chunks) {
        allocated += part.capacity();
      }
      QVERIFY2(allocated <= 4 * size, "Consumed bytes remain allocated during continuous traffic");
      buffer.pop(static_cast<uint32_t>(chunk.size()));
      buffer.write(chunk.data(), static_cast<uint32_t>(chunk.size()));
    }
  }

  void continuousPacketsYieldToConsumers()
  {
    EventQueue events;
    ContinuousStream source;
    PacketStreamFilter packets(&events, &source, false);
    uint64_t received = 0;
    events.addHandler(EventTypes::StreamInputReady, packets.getEventTarget(), [&](const Event &) {
      std::string payload(ContinuousStream::packetSize, '\xff');
      while (packets.isReady()) {
        const auto count = packets.read(payload.data(), static_cast<uint32_t>(payload.size()));
        QCOMPARE(count, ContinuousStream::packetSize);
        QVERIFY(std::all_of(payload.begin(), payload.end(), [](char c) { return c == 0; }));
        received += count;
      }
    });
    while (source.remaining != 0) {
      const auto before = source.bytesRead;
      events.dispatchEvent(Event(EventTypes::StreamInputReady, source.getEventTarget()));
      QVERIFY(source.bytesRead - before <= 256 * 1024);
    }
    QCOMPARE(received, uint64_t(64 * 1024 * 1024));
  }

  void tlsWriteRetryPollsRequiredDirection()
  {
    EventQueue events;
    SocketMultiplexer multiplexer;
    for (bool needsRead : {false, true}) {
      RetrySocket socket(&events, &multiplexer, IArchNetwork::AddressFamily::INet);
      socket.m_writeRetry = true;
      socket.m_writeNeedsRead = needsRead;
      socket.m_secureReady = true;
      // No SSL context exists: attempting SSL_read instead of yielding would
      // also expose an invalid access in the original implementation.
      QCOMPARE(socket.doRead(), RetrySocket::Result::Retry);
      auto *job = socket.newJob();
      QVERIFY(job != nullptr);
      QCOMPARE(job->isReadable(), needsRead);
      QCOMPARE(job->isWritable(), !needsRead);
      QCOMPARE(job->run(!needsRead, needsRead, false), job);
      QCOMPARE(socket.writes, 0);
      auto *next = job->run(needsRead, !needsRead, false);
      QCOMPARE(socket.writes, 1);
      QVERIFY(next != job);
      delete job;
      delete next;
    }
  }

  void tcpReceivePausesAndResumesWithoutLosingBytes()
  {
    EventQueue events;
    QTcpServer listener;
    QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
    SocketMultiplexer multiplexer;
    TCPSocket receiver(&events, &multiplexer);
    NetworkAddress address("127.0.0.1", listener.serverPort());
    address.resolve();
    receiver.connect(address);
    QVERIFY(listener.waitForNewConnection(3000));
    auto *sender = listener.nextPendingConnection();
    QVERIFY(sender != nullptr);
    QByteArray payload(8 * 1024 * 1024, '\x59');
    QCOMPARE(sender->write(payload), qint64(payload.size()));
    sender->flush();
    QTest::qWait(100);
    QVERIFY(receiver.getSize() <= 1024 * 1024 + 4096);
    QElapsedTimer timeout;
    timeout.start();
    QByteArray result;
    char buffer[65536];
    while (result.size() < payload.size() && timeout.elapsed() < 10000) {
      const auto count = receiver.read(buffer, sizeof(buffer));
      result.append(buffer, count);
      if (count == 0)
        QTest::qWait(1);
    }
    QCOMPARE(result, payload);
    receiver.close();
  }

  void receiveDirectoryIsolation()
  {
    QString cancelled;
    deskflow::ReceiveDirectory cache(m_temp.path(), true);
    QVERIFY(cache.isValid());
    {
      deskflow::ReceiveDirectory batch(m_temp.path());
      QVERIFY(batch.isValid());
      cancelled = batch.path();
      QVERIFY(cancelled != cache.path());
      QCOMPARE(QFileInfo(cancelled).absolutePath(), m_temp.path());
      QFile file(batch.filePath("sample.msi"));
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    }
    QVERIFY(!QFileInfo::exists(cancelled));
    QVERIFY(QFileInfo::exists(cache.path()));
  }

  void clipboardCacheFollowsReadersAndNeverOwnsDownloads()
  {
    deskflow::FileReceiveSession session;
    QVERIFY(session.begin({"folder/", "folder/report.txt"}, 100, {}, true));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "0", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::InProgress);
    QCOMPARE(session.onChunk(ChunkType::DataStart, "3", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataChunk, "abc", 100), TransferState::InProgress);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::Finished);
    auto paste = session.takePaste();
    QVERIFY(paste.cache);
    QCOMPARE(paste.paths.size(), size_t(1));
    const auto root = QString::fromStdString(paste.paths[0]);
    const auto directory = QFileInfo(root).absolutePath();
    QCOMPARE(QFileInfo(directory).absolutePath(), deskflow::ClipboardCache::root());
    QVERIFY(!deskflow::ClipboardCache::acquire(directory));
    session.reset();
    const auto target = m_temp.filePath("pasted-report.txt");
    QVERIFY(QFile::copy(root + "/report.txt", target));
    auto reader = paste.cache;
    paste = {};
    QVERIFY(QFileInfo::exists(root));
    reader.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(directory), 5000);
    QCOMPARE(QFileInfo(target).size(), qint64(3));

    QVERIFY(session.begin({"manual.txt"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "0", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::Finished);
    const auto manual = QString::fromStdString(session.receivedPaths().front());
    QVERIFY(!session.isClipboardPaste());
    QVERIFY(!session.takePaste().cache);
    QVERIFY(!deskflow::ClipboardCache::acquire(QFileInfo(manual).absolutePath()));
    session.reset();
    QVERIFY(QFileInfo::exists(manual));
  }

  void replacedClipboardDoesNotTurnLateManifestIntoManualDownload()
  {
    using Manifest = deskflow::ClipboardFiles::Manifest;
    Settings::setValue(Settings::FileTransfer::Enabled, true);
    deskflow::ClipboardFiles files(nullptr, nullptr, [](const auto &) {}, [](const auto &) { return false; });
    files.handle(R"({"v":1,"op":"begin","id":"previous"})");
    files.announce("", true);
    files.announce("", true);
    QCOMPARE(files.consumeManifest(), Manifest::Obsolete);
    QVERIFY(files.discarding());
    QCOMPARE(files.consumeManifest(), Manifest::Direct);
    QVERIFY(!files.discarding());
    files.handle(R"({"v":1,"op":"begin","id":"cancelled"})");
    files.handle(R"({"v":1,"op":"error","id":"cancelled"})");
    QCOMPARE(files.consumeManifest(), Manifest::Direct);
  }

  void receivesFileWithMatchingHash()
  {
    deskflow::FileReceiveSession session;
    constexpr uint64_t size = 64 * 1024 * 1024;
    QVERIFY(session.begin({"large.bin", "empty.bin"}, size));
    QCOMPARE(session.onChunk(ChunkType::DataStart, std::to_string(size), size), TransferState::Started);
    std::string chunk(64 * 1024, '\0');
    for (size_t i = 0; i < chunk.size(); ++i) {
      chunk[i] = static_cast<char>(i % 251);
    }
    QCryptographicHash expected(QCryptographicHash::Sha256);
    for (uint64_t sent = 0; sent < size; sent += chunk.size()) {
      QCOMPARE(session.onChunk(ChunkType::DataChunk, chunk, size), TransferState::InProgress);
      expected.addData(QByteArrayView(chunk.data(), chunk.size()));
    }
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", size), TransferState::InProgress);
    QCOMPARE(session.onChunk(ChunkType::DataStart, "0", size), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", size), TransferState::Finished);
    QCOMPARE(session.receivedPaths().size(), size_t(2));
    QFile received(QString::fromStdString(session.receivedPaths()[0]));
    QVERIFY(received.open(QIODevice::ReadOnly));
    QCryptographicHash actual(QCryptographicHash::Sha256);
    QVERIFY(actual.addData(&received));
    QCOMPARE(actual.result(), expected.result());
    QCOMPARE(QFile(QString::fromStdString(session.receivedPaths()[1])).size(), qint64(0));
  }

  void rejectsInvalidSequenceAndCleansPartialFile()
  {
    deskflow::FileReceiveSession session;
    QVERIFY(session.begin({"partial.bin"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::Error);
    QVERIFY(session.begin({"partial.bin"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "10", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataChunk, "abc", 100), TransferState::InProgress);
    QCOMPARE(session.onChunk(ChunkType::DataStart, "10", 100), TransferState::Error);
    QVERIFY(!QFile::exists(m_temp.filePath("partial.bin")));
    QVERIFY(session.begin({"partial.bin"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "10", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::Error);
    QVERIFY(!QFile::exists(m_temp.filePath("partial.bin")));
  }

  void rejectsOverflowAndSupportsLargeHeaders()
  {
    deskflow::FileReceiveSession session;
    QVERIFY(session.begin({"huge.bin"}, 0));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "5368709120", 0), TransferState::Started);
    session.reset();
    QVERIFY(!QFile::exists(m_temp.filePath("huge.bin")));
    QVERIFY(session.begin({"huge.bin"}, 0));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "18446744073709551615", 0), TransferState::Error);
    QVERIFY(!QFile::exists(m_temp.filePath("huge.bin")));
  }

  void preservesExistingFilesAndRejectsUnsafeNames()
  {
    QFile original(m_temp.filePath("existing.txt"));
    QVERIFY(original.open(QIODevice::WriteOnly));
    QCOMPARE(original.write("original"), qint64(8));
    original.close();
    deskflow::FileReceiveSession session;
    QVERIFY(session.begin({"existing.txt"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "3", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataChunk, "new", 100), TransferState::InProgress);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::Finished);
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), QByteArray("original"));
    for (const std::string name : {"../escape", "CON", "x:stream", "name.", "name "}) {
      QVERIFY(!session.begin({name}, 100));
    }
  }

#ifdef DESKCONNECT_TEST_WINDOWS_PASTE
  void windowsPasteRetiresCacheAfterLastStreamAndSupportsRepaste()
  {
    int downloads = 0;
    QString dir;
    auto *object = new MSWindowsFileDataObject([&]() -> deskflow::ClipboardPaste {
      ++downloads;
      deskflow::FileReceiveSession session;
      if (!session.begin({"a.txt", "b.txt"}, 100, {}, true)) return {};
      for (const auto *payload : {"abc", "xyz"}) {
        session.onChunk(ChunkType::DataStart, "3", 100);
        session.onChunk(ChunkType::DataChunk, payload, 100);
        session.onChunk(ChunkType::DataEnd, "", 100);
      }
      auto paste = session.takePaste();
      if (!paste.paths.empty()) dir = QFileInfo(QString::fromStdString(paste.paths.front())).absolutePath();
      return paste;
    }, [] { return std::vector<deskflow::FileOffer>{{"a.txt", 3, {}}, {"b.txt", 3, {}}}; });
    const auto release = [](MSWindowsFileDataObject *value) { value->Release(); };
    std::unique_ptr<MSWindowsFileDataObject, decltype(release)> owner(object, release);
    object->ready();
    FORMATETC content{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents")),
                      nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
    STGMEDIUM medium{};
    char data[4]{};
    ULONG read = 0;
    QCOMPARE(object->StartOperation(nullptr), HRESULT(S_OK));
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    QCOMPARE(downloads, 0);
    QCOMPARE(medium.pstm->Read(data, 3, &read), HRESULT(S_OK));
    QCOMPARE(QByteArray(data, 3), QByteArray("abc"));
    ReleaseStgMedium(&medium);
    const auto first = dir;
    QVERIFY(!first.isEmpty());
    QVERIFY(QFileInfo::exists(first));
    content.lindex = 1;
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    QCOMPARE(medium.pstm->Read(data, 1, &read), HRESULT(S_OK));
    QCOMPARE(object->EndOperation(S_OK, nullptr, DROPEFFECT_COPY), HRESULT(S_OK));
    QVERIFY(QFileInfo::exists(first));
    QCOMPARE(medium.pstm->Read(data + 1, 2, &read), HRESULT(S_OK));
    QCOMPARE(QByteArray(data, 3), QByteArray("xyz"));
    ReleaseStgMedium(&medium);
    QCOMPARE(downloads, 1);
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(first), 5000);

    // A preview followed by clipboard replacement, without a paste notification.
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    QCOMPARE(medium.pstm->Read(data, 1, &read), HRESULT(S_OK));
    ReleaseStgMedium(&medium);
    QCOMPARE(downloads, 2);
    QVERIFY(dir != first);
    object->cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(dir), 5000);
  }

  void windowsSyncPasteExpiresOnlyWhenIdle()
  {
    QString dir;
    auto *object = new MSWindowsFileDataObject([&]() -> deskflow::ClipboardPaste {
      deskflow::FileReceiveSession session;
      if (!session.begin({"sync.txt"}, 100, {}, true)) return {};
      session.onChunk(ChunkType::DataStart, "1", 100);
      session.onChunk(ChunkType::DataChunk, "x", 100);
      session.onChunk(ChunkType::DataEnd, "", 100);
      auto paste = session.takePaste();
      if (!paste.paths.empty()) dir = QFileInfo(QString::fromStdString(paste.paths.front())).absolutePath();
      return paste;
    }, [] { return std::vector<deskflow::FileOffer>{{"sync.txt", 1, {}}}; });
    const auto release = [](MSWindowsFileDataObject *value) { value->Release(); };
    std::unique_ptr<MSWindowsFileDataObject, decltype(release)> owner(object, release);
    object->ready();
    FORMATETC content{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents")),
                      nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
    STGMEDIUM medium{};
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    char byte = 0;
    ULONG count = 0;
    QCOMPARE(medium.pstm->Read(&byte, 1, &count), HRESULT(S_OK));
    QCOMPARE(byte, 'x');
    object->expireIdlePaste();
    QVERIFY(!dir.isEmpty() && QFileInfo::exists(dir));
    ReleaseStgMedium(&medium);
    object->expireIdlePaste();
    QVERIFY(QFileInfo::exists(dir));
    QTRY_VERIFY_WITH_TIMEOUT((object->expireIdlePaste(), !QFileInfo::exists(dir)), 5000);
  }

  void windowsClipboardMetadataDoesNotDownloadFiles()
  {
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    QVERIFY(QDir().mkpath(cache.filePath("original/empty")));
    QFile file(cache.filePath("original/report.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("payload"), qint64(7));
    file.close();
    int downloads = 0;
    int listings = 0;
    auto *object = new MSWindowsFileDataObject([&]() {
      ++downloads;
      return deskflow::ClipboardPaste{{cache.filePath("original").toStdString()}, {}};
    }, [&]() {
      ++listings;
      return std::vector<deskflow::FileOffer>{{"original/", 0, {}},
          {"original/empty/", 0, {}}, {"original/report.txt", 7, {}}};
    });
    const auto release = [](MSWindowsFileDataObject *value) { value->Release(); };
    std::unique_ptr<MSWindowsFileDataObject, decltype(release)> owner(object, release);
    object->ready();
    FORMATETC paths{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    QCOMPARE(object->QueryGetData(&paths), HRESULT(DV_E_FORMATETC));
    IEnumFORMATETC *formats = nullptr;
    QCOMPARE(object->EnumFormatEtc(DATADIR_GET, &formats), HRESULT(S_OK));
    formats->Release();
    QCOMPARE(listings, 0);
    QCOMPARE(downloads, 0);
    FORMATETC descriptor{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)),
                         nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM metadata{};
    QCOMPARE(object->GetData(&descriptor, &metadata), HRESULT(S_OK));
    auto *group = static_cast<FILEGROUPDESCRIPTORW *>(GlobalLock(metadata.hGlobal));
    QVERIFY(group);
    QCOMPARE(group->cItems, UINT(3));
    QCOMPARE(QString::fromWCharArray(group->fgd[0].cFileName), QStringLiteral("original"));
    QCOMPARE(QString::fromWCharArray(group->fgd[2].cFileName), QStringLiteral("original\\report.txt"));
    GlobalUnlock(metadata.hGlobal);
    ReleaseStgMedium(&metadata);
    QCOMPARE(listings, 1);
    QCOMPARE(downloads, 0);
    FORMATETC content{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents")),
                      nullptr, DVASPECT_CONTENT, 2, TYMED_ISTREAM};
    auto contentProbe = content;
    contentProbe.lindex = -1;
    QCOMPARE(object->QueryGetData(&contentProbe), HRESULT(S_OK));
    QCOMPARE(downloads, 0);
    STGMEDIUM medium{};
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    STATSTG stat{};
    QCOMPARE(medium.pstm->Stat(&stat, STATFLAG_NONAME), HRESULT(S_OK));
    QCOMPARE(stat.cbSize.QuadPart, ULONGLONG(7));
    LARGE_INTEGER offset{};
    QCOMPARE(medium.pstm->Seek(offset, STREAM_SEEK_SET, nullptr), HRESULT(S_OK));
    QCOMPARE(downloads, 0);
    char data[8]{};
    ULONG count = 0;
    QCOMPARE(medium.pstm->Read(data, 7, &count), HRESULT(S_OK));
    QCOMPARE(count, ULONG(7));
    QCOMPARE(QByteArray(data, 7), QByteArray("payload"));
    QCOMPARE(downloads, 1);
    ReleaseStgMedium(&medium);
    QCOMPARE(object->GetData(&content, &medium), HRESULT(S_OK));
    QCOMPARE(medium.pstm->Read(data, 7, &count), HRESULT(S_OK));
    QCOMPARE(downloads, 1);
    ReleaseStgMedium(&medium);
    object->cancel();
    QCOMPARE(object->GetData(&content, &medium), HRESULT(E_ABORT));
  }
#endif

  void clipboardCopyOnlyOffersAndRejectsStalePasteRequests()
  {
    Settings::setValue(Settings::FileTransfer::Enabled, true);
    QTemporaryDir source;
    QVERIFY(source.isValid());
    QVERIFY(QDir().mkpath(source.filePath("folder/empty")));
    std::vector<std::string> controls;
    int sends = 0;
    deskflow::ClipboardFiles files(nullptr, nullptr,
        [&](const std::string &message) { controls.push_back(message); },
        [&](const std::vector<std::string> &paths) {
          ++sends;
          return paths.size() == 1;
        });
    files.announce(deskflow::clipboardDataFromPaths({source.filePath("folder").toStdString()}));
    QCOMPARE(sends, 0);
    QCOMPARE(controls.size(), size_t(1));
    const auto offer = QJsonDocument::fromJson(QByteArray::fromStdString(controls.back())).object();
    QCOMPARE(offer.value("names").toArray().size(), qsizetype(1));
    const auto token = offer.value("id").toString();
    auto request = [&](const QString &id) {
      return QJsonDocument(QJsonObject{{"v", 1}, {"op", "request"}, {"id", id}})
          .toJson(QJsonDocument::Compact).toStdString();
    };
    files.handle(request("stale-token"));
    QCOMPARE(sends, 0);
    files.handle(request(token));
    QCOMPARE(sends, 1);
    files.sendFinished(true);
    // Re-copying the same source path issues a fresh token, so modified files
    // do not reuse an earlier successful destination cache.
    files.announce(deskflow::clipboardDataFromPaths({source.filePath("folder").toStdString()}), true);
    files.handle(request(token));
    QCOMPARE(sends, 1);
    // A new text copy invalidates the old file offer.
    files.announce("");
    files.handle(request(token));
    QCOMPARE(sends, 1);
  }

  void transfersFolderTreesEmptyDirectoriesAndMultipleRoots()
  {
    QTemporaryDir source;
    QVERIFY(source.isValid());
    const auto folder = source.filePath(QString::fromUtf8(u8"资料"));
    QVERIFY(QDir().mkpath(folder + "/nested/empty"));
    QFile input(folder + "/nested/file.txt");
    QVERIFY(input.open(QIODevice::WriteOnly));
    QCOMPARE(input.write("payload"), qint64(7));
    input.close();
    QFile empty(source.filePath("zero.bin"));
    QVERIFY(empty.open(QIODevice::WriteOnly));
    empty.close();
    const auto clipboard = deskflow::clipboardDataFromPaths({folder.toStdString(), empty.fileName().toStdString()});
    QCOMPARE(deskflow::clipboardDataFromUriList(deskflow::uriListFromClipboardData(clipboard)), clipboard);
    const auto offers = deskflow::fileOffersFromClipboardData(clipboard);
    QCOMPARE(offers.size(), size_t(5));
    const auto names = deskflow::decodeDragInfo(deskflow::encodeDragInfo(offers));
    QCOMPARE(names.size(), offers.size());
    deskflow::FileReceiveSession session;
    QVERIFY(session.begin(names, 100));
    for (size_t index = 0; index < offers.size(); ++index) {
      const auto &offer = offers[index];
      QCOMPARE(session.onChunk(ChunkType::DataStart, std::to_string(offer.size), 100), TransferState::Started);
      if (offer.size) {
        QFile file(QString::fromStdString(offer.localPath));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(session.onChunk(ChunkType::DataChunk, file.readAll().toStdString(), 100), TransferState::InProgress);
      }
      QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100),
               index + 1 == offers.size() ? TransferState::Finished : TransferState::InProgress);
    }
    QCOMPARE(session.receivedPaths().size(), size_t(2));
    const auto receivedFolder = QString::fromStdString(session.receivedPaths()[0]);
    QVERIFY(QDir(receivedFolder + "/nested/empty").exists());
    QFile received(receivedFolder + "/nested/file.txt");
    QVERIFY(received.open(QIODevice::ReadOnly));
    QCOMPARE(received.readAll(), QByteArray("payload"));
    const auto roots = session.receivedPaths();
    session.reset();
    // Successful roots survive for repeated native paste.
    QVERIFY(QFileInfo::exists(QString::fromStdString(roots[0])));
    QVERIFY(QFileInfo::exists(QString::fromStdString(roots[1])));
  }

  void rejectsUnsafeFolderManifestsAndRemovesIncompleteTrees()
  {
    deskflow::FileReceiveSession session;
    const std::vector<std::vector<std::string>> invalid = {
             {"../escape"}, {"root/", "root/../escape"},
             {"root/", "root//bad"}, {"root/", "root/C:stream"},
             {"root/", "ROOT/"}, {"file", "file/child"}, {"missing/child"}};
    for (const auto &names : invalid) {
      QVERIFY(!session.begin(names, 100));
    }
    QVERIFY(session.begin({"root/", "root/partial.bin"}, 100));
    QCOMPARE(session.onChunk(ChunkType::DataStart, "0", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataEnd, "", 100), TransferState::InProgress);
    const auto root = QString::fromStdString(session.receivedPaths().front());
    const auto staging = QFileInfo(root).absolutePath();
    QCOMPARE(session.onChunk(ChunkType::DataStart, "10", 100), TransferState::Started);
    QCOMPARE(session.onChunk(ChunkType::DataChunk, "partial", 100), TransferState::InProgress);
    session.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), 3000);
  }

private:
  Arch m_arch;
  Log m_log;
  QTemporaryDir m_temp;
};

QTEST_MAIN(TransferTests)
#include "TransferTests.moc"
