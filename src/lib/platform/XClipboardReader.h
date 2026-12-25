// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardTypes.h"
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <X11/Xlib.h>

//! Single-flight reader. Only the event thread touches the state below.
class XClipboardReader
{
  using Clock = std::chrono::steady_clock;
  struct Result
  {
    std::unique_ptr<Clipboard> clipboard;
    std::string files;
    std::string wire;
    IClipboard::Time timestamp = 0;
    bool unchanged = false;
  };

public:
  //! Bind to a selection without sharing the event thread's X connection.
  //! @param[in] display Display name, copied for worker use.
  //! @param[in] id CLIPBOARD or PRIMARY.
  XClipboardReader(const char *display, ClipboardID id) : m_display(display), m_id(id) {}

  //! Coalesce rapid updates and supersede reads from previous owners.
  //! @param[in] owner External X window, or None to invalidate a snapshot.
  //! @param[in] changed True for a new copy, including one by the same window.
  void request(Window owner, bool changed);

  //! Collect a ready result or launch one deferred read, without waiting.
  //! @param[in] display Input display, used only to verify current ownership.
  //! @param[in] selection X selection atom.
  //! @return True when a complete new snapshot is ready to publish.
  bool advance(Display *display, Atom selection);

  //! Copy the most recent valid snapshot into a caller-owned clipboard.
  //! @param[in] owner Current selection owner.
  //! @param[out] dst Destination clipboard.
  //! @return False if the snapshot is missing or no longer current.
  bool copy(Window owner, IClipboard *dst) const;

  //! @return True while awaiting a read or completion.
  bool busy() const { return m_pending || m_job.valid(); }
  //! @return Complete serialized snapshot for duplicate suppression.
  const std::string &wire() const { return m_result.wire; }
  //! @return Local file list, excluded from the serialized snapshot.
  const std::string &files() const { return m_result.files; }
  //! @return Whether this read followed an explicit ownership change.
  bool freshCopy() const { return m_changed; }

private:
  //! Fetch and convert data exclusively on a private worker display.
  //! @param[in] display Display name.
  //! @param[in] id Clipboard identifier.
  //! @param[in] owner Expected selection owner.
  //! @param[in] previous Nonzero timestamp of a cached selection.
  //! @return Complete snapshot, unchanged marker or an empty result on failure.
  static Result read(std::string display, ClipboardID id, Window owner, IClipboard::Time previous);

  const std::string m_display;
  const ClipboardID m_id;
  Window m_owner = None;
  bool m_pending = false;
  bool m_changed = false;
  unsigned m_failures = 0;
  Clock::time_point m_due{};
  Result m_result;
  std::future<Result> m_job;
};
