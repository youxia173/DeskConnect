/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 DeskConnect Contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>
#include <memory>
#include <functional>
#include <atomic>
#include <string>
#include <vector>

namespace deskflow {

class ClipboardCache;

// Paths are borrowed by native readers. Only clipboard downloads carry a
// cache owner, never an explicit receive directory or a sender's source file.
struct ClipboardPaste
{
  std::vector<std::string> paths;
  std::shared_ptr<ClipboardCache> cache;
};
using PastePull = std::function<ClipboardPaste()>;

struct FileOffer
{
  std::string name;      //!< validated relative path; trailing slash denotes a directory
  uint64_t size = 0;     //!< file size in bytes
  std::string localPath; //!< absolute local path (sender side)
};

//! Expand NUL-separated source paths into a safe manifest, including empty directories.
std::vector<FileOffer> fileOffersFromClipboardData(const std::string &filesData);
//! Worker variant: no settings access; cancellation is checked between entries.
std::vector<FileOffer> fileOffersFromClipboardData(
    const std::string &filesData, uint64_t limit, const std::atomic_bool *cancelled
);
std::vector<std::string> pathsFromClipboardData(const std::string &data);
bool isSafeTransferPath(const std::string &path);

//! Encode absolute local paths as NUL-separated clipboard Files payload.
std::string clipboardDataFromPaths(const std::vector<std::string> &paths);

//! Convert NUL-separated Files payload to text/uri-list (file:// lines).
std::string uriListFromClipboardData(const std::string &filesData);

//! Convert text/uri-list to NUL-separated local file and folder paths.
std::string clipboardDataFromUriList(const std::string &uriList);

//! Keep only the file name component; reject empty / "." / ".." / path separators.
std::string sanitizeFileName(const std::string &name);

//! Encode ordered relative file/directory paths for DDRG (NUL-separated).
std::string encodeDragInfo(const std::vector<FileOffer> &offers);

//! Decode DDRG payload, rejecting unsafe relative paths.
std::vector<std::string> decodeDragInfo(const std::string &info);

//! Unique path under receiveDir for basename (auto-rename on conflict).
std::string uniqueReceivePath(const std::string &receiveDir, const std::string &baseName);

//! Default receive directory (Downloads/DeskConnect).
std::string defaultReceiveDirectory();

//! Max transfer size in bytes from settings (0 = disabled).
uint64_t maxTransferBytes();

//! Whether file transfer is enabled in settings.
bool isFileTransferEnabled();

//! Whether send pacing is enabled (keeps mouse/keyboard responsive).
bool isTransferSpeedLimited();

//! Target send rate in bytes/sec; 0 means unlimited (full speed).
//! When limited, settings value is interpreted as MB/s (1024*1024 bytes each).
uint64_t transferSpeedLimitBytesPerSec();

//! Ensure receive directory exists; returns absolute path or empty on failure.
std::string ensureReceiveDirectory();

} // namespace deskflow
