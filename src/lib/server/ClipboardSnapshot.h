// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace deskflow::server {

//! Last complete wire representation. An empty buffer means a pending offer.
struct ClipboardSnapshot
{
  std::string data;
  std::string source;
  uint32_t sequence = 0;
  bool bitmap = false;

  //! Identify an older peer mirroring one bitmap onto both clipboard IDs.
  //! @param[in] peer Canonical name of the selection sender.
  //! @param[in] seq Screen entry sequence from the selection message.
  //! @param[in] bytes Complete serialized selection, including every format.
  //! @return True only for identical data from the same sender and entry.
  bool mirrorsBitmap(std::string_view peer, uint32_t seq, std::string_view bytes) const
  {
    return bitmap && sequence == seq && source == peer && data == bytes;
  }

  //! Decide whether to restore a snapshot on screen entry.
  //! @param[in] target Canonical name of the destination.
  //! @param[in] primary True for the local screen, which receives live pushes.
  //! @param[in] limit Maximum serialized bytes.
  //! @return False for pending, oversize or already delivered image data.
  bool shouldRestore(std::string_view target, bool primary, size_t limit) const
  {
    return !data.empty() && data.size() <= limit && !(bitmap && (primary || source == target));
  }
};

} // namespace deskflow::server
