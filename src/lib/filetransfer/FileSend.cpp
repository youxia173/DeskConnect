/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 DeskConnect Contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "filetransfer/FileSend.h"

#include "base/EventTypes.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/Stopwatch.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"

#include <QString>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

namespace deskflow {

namespace {
constexpr qint64 kFileChunkSize = 64 * 1024;
// Full-speed turns run until this wall time or the safety chunk cap, then yield
// so mouse/keyboard/keepalive can run. Keep bursts modest: multi-GB full-speed
// floods can drop the TLS session ("error writing to client").
constexpr double kFullSpeedTurnBudgetSec = 0.008;
constexpr int kFullSpeedMaxChunksPerPump = 64; // safety: 4 MiB max per turn
// newOneShotTimer requires duration > 0; keep a tiny yield even at full speed.
constexpr double kMinPumpIntervalSec = 0.001;
// The same socket carries mouse, keyboard and CALV, and messages leave in the
// order they were queued. A configured rate faster than the link would grow the
// output buffer without bound, so input ends up seconds behind. Stop feeding the
// socket once this much is still pending and let the link set the real pace.
constexpr uint32_t kMaxQueuedOutputBytes = 128 * 1024;
constexpr double kDrainPollIntervalSec = 0.004;

bool validOffers(const std::vector<FileOffer> &offers, uint64_t &total)
{
  if (offers.size() > std::numeric_limits<uint16_t>::max()) {
    return false;
  }
  total = 0;
  for (const auto &offer : offers) {
    if (!isSafeTransferPath(offer.name) || (offer.name.back() == '/' && offer.size != 0)) {
      return false;
    }
    if (offer.size > static_cast<uint64_t>(std::numeric_limits<qint64>::max()) ||
        offer.size > std::numeric_limits<uint64_t>::max() - total) {
      return false;
    }
    total += offer.size;
  }
  return encodeDragInfo(offers).size() <= PROTOCOL_MAX_STRING_LENGTH;
}
} // namespace

struct FileSendSession::PendingOffers
{
  std::atomic_bool cancelled{false};
  std::atomic_bool ready{false};
  bool allowFolders = false;
  std::vector<FileOffer> offers;
};

void FileSendSession::cancelPreparation()
{
  if (m_pending) {
    m_pending->cancelled = true;
    m_pending.reset();
  }
}

bool FileSendSession::startPaths(
    IStream *stream, IEventQueue *events, const std::string &paths, bool allowFolders,
    DoneCallback onDone, ProgressCallback onProgress
)
{
  if (!stream || !events || paths.empty() || m_active || !isFileTransferEnabled()) {
    return false;
  }
  cancel(false);
  const auto limit = maxTransferBytes(); // Settings stays on the core thread.
  auto pending = std::make_shared<PendingOffers>();
  pending->allowFolders = allowFolders;
  try {
    // The worker owns only its result state and source paths, never this, a
    // socket or a screen. Cancellation/destruction never waits for filesystem IO.
    std::thread([pending, paths, limit]() {
      try {
        pending->offers = fileOffersFromClipboardData(paths, limit, &pending->cancelled);
      } catch (...) {
        pending->offers.clear();
      }
      pending->ready.store(true, std::memory_order_release);
    }).detach();
  } catch (...) {
    return false;
  }
  m_pending = std::move(pending);
  m_stream = stream;
  m_events = events;
  m_fingerprint = paths;
  m_onDone = std::move(onDone);
  m_onProgress = std::move(onProgress);
  m_active = true;
  LOG_INFO("preparing file transfer manifest asynchronously");
  schedulePump();
  return true;
}

FileSendSession::~FileSendSession()
{
  cancel();
}

void FileSendSession::clearTimer()
{
  if (m_events != nullptr && m_timer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_timer);
    m_events->deleteTimer(m_timer);
  }
  m_timer = nullptr;
}

void FileSendSession::invokeDone(bool success)
{
  DoneCallback cb;
  cb.swap(m_onDone);
  if (cb) {
    cb(success);
  }
}

void FileSendSession::cancel(bool notifyDone)
{
  cancelPreparation();
  clearTimer();
  if (m_file.isOpen()) {
    m_file.close();
  }
  const bool wasActive = m_active;
  m_active = false;
  m_startedFile = false;
  m_forceFullSpeed = false;
  m_waitingForDrain = false;
  m_stream = nullptr;
  m_events = nullptr;
  m_offers.clear();
  m_index = 0;
  m_sent = 0;
  m_completedBytes = 0;
  m_totalBytes = 0;
  m_lastChunkBytes = 0;
  m_fingerprint.clear();
  m_onProgress = {};
  if (wasActive && notifyDone) {
    invokeDone(false);
  } else {
    m_onDone = {};
  }
}

void FileSendSession::setFullSpeedForSession()
{
  if (!m_active || m_forceFullSpeed) {
    return;
  }
  m_forceFullSpeed = true;
  LOG_INFO("file transfer speed limit disabled for this send");
  // Reschedule immediately so the next chunk is not delayed by the old interval.
  if (m_events != nullptr) {
    schedulePump();
  }
}

uint64_t FileSendSession::effectiveLimitBytesPerSec() const
{
  if (m_forceFullSpeed) {
    return 0;
  }
  return transferSpeedLimitBytesPerSec();
}

bool FileSendSession::start(
    IStream *stream, IEventQueue *events, const std::vector<FileOffer> &offers, std::string fingerprint,
    DoneCallback onDone, ProgressCallback onProgress
)
{
  if (stream == nullptr || events == nullptr || offers.empty() || !isFileTransferEnabled()) {
    return false;
  }

  const uint64_t maxBytes = maxTransferBytes();
  uint64_t total = 0;
  if (!validOffers(offers, total)) {
    LOG_ERR("file transfer: invalid file list or size");
    return false;
  }
  if (maxBytes > 0 && total > maxBytes) {
    LOG_WARN(
        "clipboard file transfer skipped: %llu bytes exceeds limit %llu", static_cast<unsigned long long>(total),
        static_cast<unsigned long long>(maxBytes)
    );
    return false;
  }

  // Cancel without invoking done on the new callback.
  cancelPreparation();
  clearTimer();
  if (m_file.isOpen()) {
    m_file.close();
  }
  if (m_active) {
    m_active = false;
    DoneCallback oldCb;
    oldCb.swap(m_onDone);
    if (oldCb) {
      oldCb(false);
    }
  }
  m_onDone = {};
  m_onProgress = {};
  m_startedFile = false;
  m_forceFullSpeed = false;
  m_waitingForDrain = false;
  m_offers.clear();
  m_index = 0;
  m_sent = 0;
  m_completedBytes = 0;
  m_totalBytes = 0;
  m_lastChunkBytes = 0;
  m_fingerprint.clear();

  m_stream = stream;
  m_events = events;
  m_offers = offers;
  m_fingerprint = std::move(fingerprint);
  m_onDone = std::move(onDone);
  m_onProgress = std::move(onProgress);
  m_index = 0;
  m_sent = 0;
  m_completedBytes = 0;
  m_totalBytes = total;
  m_startedFile = false;
  m_active = true;

  const std::string drag = encodeDragInfo(m_offers);
  ProtocolUtil::writef(m_stream, kMsgDDragInfo, static_cast<uint16_t>(m_offers.size()), &drag);
  const uint64_t limitBps = effectiveLimitBytesPerSec();
  if (limitBps > 0) {
    LOG_INFO(
        "sending %zu clipboard file(s) asynchronously (limited to %llu KiB/s)", m_offers.size(),
        static_cast<unsigned long long>(limitBps / 1024ull)
    );
  } else {
    LOG_INFO("sending %zu clipboard file(s) asynchronously (full speed)", m_offers.size());
  }
  emitProgress(true);

  schedulePump();
  return true;
}

void FileSendSession::schedulePump()
{
  if (!m_active || m_events == nullptr) {
    return;
  }
  clearTimer();

  double interval = kMinPumpIntervalSec;
  const uint64_t limitBps = effectiveLimitBytesPerSec();
  if (limitBps > 0) {
    const uint64_t bytes = m_lastChunkBytes > 0 ? m_lastChunkBytes : static_cast<uint64_t>(kFileChunkSize);
    interval = static_cast<double>(bytes) / static_cast<double>(limitBps);
    if (interval < kMinPumpIntervalSec) {
      interval = kMinPumpIntervalSec;
    }
  }
  if (m_waitingForDrain && interval < kDrainPollIntervalSec) {
    interval = kDrainPollIntervalSec;
  }

  m_timer = m_events->newOneShotTimer(interval, nullptr);
  m_events->addHandler(EventTypes::Timer, m_timer, [this](const auto &) { pump(); });
}

bool FileSendSession::openCurrentFile()
{
  if (m_index >= m_offers.size()) {
    return false;
  }
  const auto &offer = m_offers[m_index];
  if (offer.name.back() == '/') {
    m_sent = 0;
    m_startedFile = true;
    const std::string sizeStr = "0";
    ProtocolUtil::writef(m_stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataStart), &sizeStr);
    return true;
  }
  m_file.setFileName(QString::fromStdString(offer.localPath));
  if (!m_file.open(QIODevice::ReadOnly)) {
    LOG_ERR("failed to open file for transfer: %s", offer.localPath.c_str());
    return false;
  }
  const qint64 currentSize = m_file.size();
  if (currentSize < 0 || static_cast<uint64_t>(currentSize) < offer.size) {
    LOG_ERR("file shrank or its size could not be read before transfer: %s", offer.localPath.c_str());
    m_file.close();
    return false;
  }
  // Sending the application's own log writes more log entries between the
  // offer and this asynchronous open. Transfer only the originally offered
  // prefix; the pump already bounds every read by offer.size. Appended data
  // must neither abort the transfer nor extend it indefinitely.
  if (static_cast<uint64_t>(currentSize) > offer.size) {
    LOG_INFO("file grew before transfer; sending the originally offered %llu bytes: %s",
             static_cast<unsigned long long>(offer.size), offer.localPath.c_str());
  }
  m_sent = 0;
  m_startedFile = true;
  const std::string sizeStr = QString::number(static_cast<qulonglong>(offer.size)).toStdString();
  ProtocolUtil::writef(m_stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataStart), &sizeStr);
  LOG_INFO(
      "sending file \"%s\" (%llu bytes)", offer.name.c_str(), static_cast<unsigned long long>(offer.size)
  );
  emitProgress(true);
  return true;
}

void FileSendSession::finishCurrentFile()
{
  std::string empty;
  ProtocolUtil::writef(m_stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataEnd), &empty);
  if (m_file.isOpen()) {
    m_file.close();
  }
  if (m_index < m_offers.size()) {
    m_completedBytes += m_offers[m_index].size;
  }
  m_startedFile = false;
  ++m_index;
  m_sent = 0;
  m_lastChunkBytes = 0;
  emitProgress(true);
}

void FileSendSession::completeOk()
{
  LOG_INFO("clipboard file transfer send complete (%zu file(s))", m_offers.size());
  emitProgress(true);
  const auto fp = m_fingerprint;
  clearTimer();
  if (m_file.isOpen()) {
    m_file.close();
  }
  m_active = false;
  m_startedFile = false;
  m_forceFullSpeed = false;
  m_stream = nullptr;
  m_events = nullptr;
  m_offers.clear();
  m_index = 0;
  m_sent = 0;
  m_completedBytes = 0;
  m_totalBytes = 0;
  m_lastChunkBytes = 0;
  m_onProgress = {};
  m_fingerprint = fp;
  invokeDone(true);
}

void FileSendSession::fail(const char *reason)
{
  cancelPreparation();
  LOG_ERR("clipboard file transfer aborted: %s", reason);
  clearTimer();
  if (m_file.isOpen()) {
    m_file.close();
  }
  m_active = false;
  m_startedFile = false;
  m_forceFullSpeed = false;
  m_stream = nullptr;
  m_events = nullptr;
  m_offers.clear();
  m_index = 0;
  m_sent = 0;
  m_completedBytes = 0;
  m_totalBytes = 0;
  m_lastChunkBytes = 0;
  m_onProgress = {};
  m_fingerprint.clear();
  invokeDone(false);
}

uint64_t FileSendSession::sessionBytesDone() const
{
  return m_completedBytes + m_sent;
}

void FileSendSession::emitProgress(bool force)
{
  if (!m_onProgress || m_offers.empty()) {
    return;
  }
  TransferProgressInfo info;
  info.sending = true;
  info.fileCount = m_offers.size();
  info.fileIndex = std::min(m_index, m_offers.size() - 1);
  info.name = m_offers[info.fileIndex].name;
  info.bytesDone = sessionBytesDone();
  info.bytesTotal = m_totalBytes;
  // force is reserved for call-site throttling helpers; always notify here.
  (void)force;
  m_onProgress(info);
}

void FileSendSession::pump()
{
  clearTimer();
  if (!m_active || m_stream == nullptr) {
    return;
  }

  if (m_pending) {
    if (!m_pending->ready.load(std::memory_order_acquire)) {
      schedulePump();
      return;
    }
    const auto pending = std::move(m_pending);
    uint64_t total = 0;
    if (pending->offers.empty() || !validOffers(pending->offers, total) ||
        (!pending->allowFolders && std::any_of(pending->offers.begin(), pending->offers.end(), [](const auto &offer) {
          return offer.name.find('/') != std::string::npos;
        }))) {
      fail("source unreadable, invalid folder/name, size/count limit, or peer needs update");
      return;
    }
    const bool fullSpeed = m_forceFullSpeed;
    m_active = false;
    // Keep the existing callbacks intact if start rejects the prepared list.
    try {
      if (!start(m_stream, m_events, pending->offers, m_fingerprint, m_onDone, m_onProgress)) {
        fail("could not start prepared file transfer");
        return;
      }
    } catch (...) {
      fail("could not send prepared file manifest");
      return;
    }
    if (fullSpeed) {
      setFullSpeedForSession();
    }
    return;
  }

  try {
    const uint64_t limitBps = effectiveLimitBytesPerSec();
    Stopwatch turn;
    const bool interactive = m_stream->interactive();
    const uint32_t backlog = interactive ? 32 * 1024 : kMaxQueuedOutputBytes;
    const uint64_t chunkSize = interactive ? 16 * 1024 : kFileChunkSize;
    int chunksSent = 0;
    m_waitingForDrain = false;

    while (m_active && m_stream != nullptr) {
      if (m_stream->getOutputSize() >= backlog) {
        m_waitingForDrain = true;
        break;
      }
      if (limitBps == 0) {
        if (chunksSent >= (interactive ? 2 : kFullSpeedMaxChunksPerPump) || turn.getTime() >= kFullSpeedTurnBudgetSec) {
          break;
        }
      } else if (chunksSent >= 1) {
        break;
      }

      if (!m_startedFile) {
        if (m_index >= m_offers.size()) {
          completeOk();
          return;
        }
        if (!openCurrentFile()) {
          fail("could not open next file");
          return;
        }
      }

      const auto &offer = m_offers[m_index];
      if (m_sent >= offer.size) {
        finishCurrentFile();
        // Continue into the next file within this burst when unlimited.
        if (limitBps != 0) {
          schedulePump();
          return;
        }
        continue;
      }

      const qint64 toRead = static_cast<qint64>(std::min<uint64_t>(
          chunkSize, offer.size - m_sent
      ));
      const QByteArray data = m_file.read(toRead);
      if (data.isEmpty() && m_sent < offer.size) {
        fail("unexpected EOF");
        return;
      }
      std::string payload(data.constData(), static_cast<size_t>(data.size()));
      ProtocolUtil::writef(m_stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataChunk), &payload);
      m_sent += static_cast<uint64_t>(data.size());
      m_lastChunkBytes = static_cast<uint64_t>(data.size());
      ++chunksSent;
      emitProgress(false);

      if (m_sent >= offer.size) {
        finishCurrentFile();
        if (limitBps != 0) {
          break;
        }
      }
    }

    if (m_active) {
      schedulePump();
    }
  } catch (...) {
    fail("write failed");
  }
}

bool writeFileOffersToStream(IStream *stream, const std::vector<FileOffer> &offers)
{
  // Sync fallback for callers without an event queue (should be rare).
  // Prefer FileSendSession::start for production paths.
  if (stream == nullptr || offers.empty() || !isFileTransferEnabled()) {
    return false;
  }

  const uint64_t maxBytes = maxTransferBytes();
  uint64_t total = 0;
  if (!validOffers(offers, total)) {
    return false;
  }
  if (maxBytes > 0 && total > maxBytes) {
    LOG_WARN(
        "clipboard file transfer skipped: %llu bytes exceeds limit %llu", static_cast<unsigned long long>(total),
        static_cast<unsigned long long>(maxBytes)
    );
    return false;
  }

  const std::string drag = encodeDragInfo(offers);
  ProtocolUtil::writef(stream, kMsgDDragInfo, static_cast<uint16_t>(offers.size()), &drag);

  const uint64_t limitBps = transferSpeedLimitBytesPerSec();

  for (const auto &offer : offers) {
    QFile file(QString::fromStdString(offer.localPath));
    if (offer.name.back() != '/' && !file.open(QIODevice::ReadOnly)) {
      LOG_ERR("failed to open file for transfer: %s", offer.localPath.c_str());
      return false;
    }

    const std::string sizeStr = QString::number(static_cast<qulonglong>(offer.size)).toStdString();
    ProtocolUtil::writef(stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataStart), &sizeStr);

    uint64_t sent = 0;
    while (sent < offer.size) {
      const QByteArray chunk = file.read(static_cast<qint64>(std::min<uint64_t>(kFileChunkSize, offer.size - sent)));
      if (chunk.isEmpty() && sent < offer.size) {
        LOG_ERR("unexpected EOF transferring %s", offer.localPath.c_str());
        return false;
      }
      std::string payload(chunk.constData(), static_cast<size_t>(chunk.size()));
      ProtocolUtil::writef(stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataChunk), &payload);
      sent += static_cast<uint64_t>(chunk.size());
      if (limitBps > 0 && chunk.size() > 0) {
        const double seconds = static_cast<double>(chunk.size()) / static_cast<double>(limitBps);
        const int ms = static_cast<int>(std::ceil(seconds * 1000.0));
        if (ms > 0) {
          QThread::msleep(static_cast<unsigned long>(ms));
        }
      }
    }

    std::string empty;
    ProtocolUtil::writef(stream, kMsgDFileTransfer, static_cast<uint8_t>(ChunkType::DataEnd), &empty);
    LOG_INFO("sent file \"%s\" (%llu bytes)", offer.name.c_str(), static_cast<unsigned long long>(offer.size));
  }

  return true;
}

} // namespace deskflow
