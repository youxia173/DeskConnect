/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/Settings.h" // must include first

#include "platform/XInputWatchdog.h"
#include "platform/XWindowsScreen.h"

#include "arch/Arch.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/Stopwatch.h"
#include "deskflow/App.h"
#include "deskflow/ClientApp.h"
#include "deskflow/Clipboard.h"
#include "deskflow/KeyMap.h"
#include "deskflow/ScreenException.h"
#include "filetransfer/FileTransfer.h"
#include "platform/MouseLocatorTrigger.h"
#include "platform/XDGKeyUtil.h"
#include "platform/XWindowsClipboard.h"
#include "platform/XWindowsClipboardFiles.h"
#include "deskflow/ipc/CoreIpc.h"
#include "platform/XWindowsConfig.h"
#include "platform/XWindowsEventQueueBuffer.h"
#include "platform/XWindowsKeyState.h"
#include "platform/XWindowsScreenSaver.h"
#include "platform/XWindowsUtil.h"

#include <X11/X.h>
#include <X11/Xutil.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#define XK_MISCELLANY
#define XK_XKB_KEYS
#include <X11/keysymdef.h>
#if HAVE_X11_EXTENSIONS_DPMS_H
extern "C"
{
#include <X11/extensions/dpms.h>
}
#endif
#if HAVE_X11_EXTENSIONS_XTEST_H
#include <X11/extensions/XTest.h>
#else
#error The XTest extension is required to build deskflow
#endif
#if HAVE_X11_EXTENSIONS_XINERAMA_H
// Xinerama.h may lack extern "C" for inclusion by C++
extern "C"
{
#include <X11/extensions/Xinerama.h>
}
#endif
#if HAVE_X11_EXTENSIONS_XRANDR_H
#include <X11/extensions/Xrandr.h>
#endif
#if HAVE_XKB_EXTENSION
#include <X11/XKBlib.h>
#endif
#ifdef HAVE_XI2
#include <X11/extensions/XInput2.h>
#endif
#if HAVE_XFIXES
#include <X11/extensions/Xfixes.h>
#endif

static int xi_opcode;

//
// XWindowsScreen
//

// NOTE -- the X display is shared among several objects but is owned
// by the XWindowsScreen.  Xlib is not reentrant so we must ensure
// that no two objects can simultaneously call Xlib with the display.
// this is easy since we only make X11 calls from the main thread.
// we must also ensure that these objects do not use the display in
// their destructors or, if they do, we can tell them not to.  This
// is to handle unexpected disconnection of the X display, when any
// call on the display is invalid.  In that situation we discard the
// display and the X11 event queue buffer, ignore any calls that try
// to use the display, and wait to be destroyed.

XWindowsScreen *XWindowsScreen::s_screen = nullptr;

XWindowsScreen::XWindowsScreen(const char *displayName, bool isPrimary, IEventQueue *events)
    : PlatformScreen(events),
      m_isPrimary(isPrimary),
      m_isOnScreen(m_isPrimary),
      m_events(events)
{
  assert(s_screen == nullptr);
  s_screen = this;

  if (XInitThreads() == 0) {
    throw std::runtime_error("XInitThreads() returned zero");
  }

  // set the X I/O error handler so we catch the display disconnecting
  XSetIOErrorHandler(&XWindowsScreen::ioErrorHandler);

  try {
    m_display = openDisplay(displayName);
    m_root = DefaultRootWindow(m_display);
    saveShape();
    m_window = openWindow();
    m_screensaver = new XWindowsScreenSaver(m_display, m_window, getEventTarget(), events);
    m_keyState = new XWindowsKeyState(m_display, m_xkb, events, m_keyMap);
    LOG_DEBUG("screen shape: %d,%d %dx%d %s", m_x, m_y, m_w, m_h, m_xinerama ? "(xinerama)" : "");
    LOG_DEBUG("window is 0x%08x", m_window);
  } catch (...) {
    if (m_display != nullptr) {
      XCloseDisplay(m_display);
    }
    throw;
  }

  // primary/secondary screen only initialization
  if (m_isPrimary) {
#ifdef HAVE_XI2
    m_xi2detected = detectXI2();
    if (m_xi2detected) {
      LOG_INFO("XInput2 detected; enabling raw motion/button events (mouse locator)");
      selectXIRawMotion();
    } else
#endif
    {
      LOG_INFO("XInput2 not available; falling back to selected window events");
      // start watching for events on other windows
      selectEvents(m_root);
    }

    // Only progress on this event loop renews the watchdog, even with idle devices.
    openIM();
    m_watchdog = std::make_unique<XInputWatchdog>();
    m_watchdogTimer = m_events->newTimer(std::chrono::duration<double>(XInputWatchdog::heartbeat).count(), nullptr);
    m_events->addHandler(EventTypes::Timer, m_watchdogTimer, [this](const auto &) {
      if (m_inputGrabbed)
        m_watchdog->arm();
    });
  } else {
    // become impervious to server grabs
    XTestGrabControl(m_display, True);
  }

  // disable sleep if the flag is set
  if (Settings::value(Settings::Core::PreventSleep).toBool()) {
    m_powerManager.disableSleep();
  }

  // initialize the clipboards
  for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
    m_clipboard[id] = new XWindowsClipboard(m_display, m_window, id);
  }

  startClipboardMonitor();

  // install event handlers
  m_events->addHandler(EventTypes::System, m_events->getSystemTarget(), [this](const auto &e) {
    handleSystemEvent(e);
  });

  // install the platform event queue
  m_events->adoptBuffer(new XWindowsEventQueueBuffer(m_display, m_window, m_events));
}

XWindowsScreen::~XWindowsScreen()
{
  assert(s_screen != nullptr);
  assert(m_display != nullptr);

  if (m_watchdogTimer) {
    releaseInputGrab();
    m_events->removeHandler(EventTypes::Timer, m_watchdogTimer);
    m_events->deleteTimer(m_watchdogTimer);
    m_watchdog.reset();
  }
  clearDelayedFilePaste();
  m_events->adoptBuffer(nullptr);
  m_events->removeHandler(EventTypes::System, m_events->getSystemTarget());
  stopClipboardMonitor();
  for (auto clipboard : m_clipboard) {
    delete clipboard;
  }
  delete m_keyState;
  delete m_screensaver;
  m_keyState = nullptr;
  m_screensaver = nullptr;
  if (m_display != nullptr) {
    // FIXME -- is it safe to clean up the IC and IM without a display?
    if (m_ic != nullptr) {
      XDestroyIC(m_ic);
    }
    if (m_im != nullptr) {
      XCloseIM(m_im);
    }
    XDestroyWindow(m_display, m_window);
    XCloseDisplay(m_display);
  }
  XSetIOErrorHandler(nullptr);

  s_screen = nullptr;
}

void XWindowsScreen::enable()
{
  if (!m_isPrimary) {
    // get the keyboard control state
    XKeyboardState keyControl;
    XGetKeyboardControl(m_display, &keyControl);
    m_autoRepeat = (keyControl.global_auto_repeat == AutoRepeatModeOn);
    m_keyState->setAutoRepeat(keyControl);

    // move hider window under the cursor center
    XMoveWindow(m_display, m_window, m_xCenter, m_yCenter);

    // raise and show the window
    // FIXME -- take focus?
    XMapRaised(m_display, m_window);

    // warp the mouse to the cursor center
    fakeMouseMove(m_xCenter, m_yCenter);
  }
}

void XWindowsScreen::disable()
{
  LOG_INFO("X11 input capture disable: grabbed=%d onScreen=%d", m_inputGrabbed, m_isOnScreen);
  releaseInputGrab();
  if (m_ic != nullptr)
    XUnsetICFocus(m_ic);

  // restore auto-repeat state
  if (!m_isPrimary && m_autoRepeat) {
    // XAutoRepeatOn(m_display);
  }
}

void XWindowsScreen::enter()
{
  LOG_INFO("X11 input capture return begin: grabbed=%d", m_inputGrabbed);
  // Release local input before any synchronous focus/screensaver queries.
  releaseInputGrab();
  screensaver(false);

  // release input context focus
  if (m_ic != nullptr) {
    XUnsetICFocus(m_ic);
  }

  // set the input focus to what it had been when we took it
  if (m_lastFocus != None) {
    // the window may not exist anymore so ignore errors
    XWindowsUtil::ErrorLock lock(m_display);
    XSetInputFocus(m_display, m_lastFocus, m_lastFocusRevert, CurrentTime);
  }

#if HAVE_X11_EXTENSIONS_DPMS_H
  // Force the DPMS to turn screen back on since we don't
  // actually cause physical hardware input to trigger it
  int dummy;
  CARD16 powerlevel;
  if (BOOL enabled; DPMSQueryExtension(m_display, &dummy, &dummy) && DPMSCapable(m_display) &&
                    DPMSInfo(m_display, &powerlevel, &enabled)) {
    if (enabled && powerlevel != DPMSModeOn)
      DPMSForceLevel(m_display, DPMSModeOn);
  }
#endif

  // maybe call this if entering for the screensaver
  // set keyboard focus to root window.  the screensaver should then
  // pick up key events for when the user enters a password to unlock.
  // XSetInputFocus(m_display, PointerRoot, PointerRoot, CurrentTime);

  if (!m_isPrimary) {
    // get the keyboard control state
    XKeyboardState keyControl;
    XGetKeyboardControl(m_display, &keyControl);
    m_autoRepeat = (keyControl.global_auto_repeat == AutoRepeatModeOn);
    m_keyState->setAutoRepeat(keyControl);

    // turn off auto-repeat.  we do this so fake key press events don't
    // cause the local server to generate their own auto-repeats of
    // those keys.
    // XAutoRepeatOff(m_display);
  }

  // now on screen
  m_isOnScreen = true;
  m_captureLogTimer.invalidate();
  m_rawMotionRemainderX = 0.0;
  m_rawMotionRemainderY = 0.0;
  // A clipboard owner may have changed while local input was captured.
  // Recheck only after the keyboard/pointer grabs have been released.
  if (m_isPrimary)
    pollExternalClipboard();
  LOG_INFO("X11 input capture return complete: grabbed=%d", m_inputGrabbed);
}

bool XWindowsScreen::canLeave()
{
  // Resetting an external input method may wait for a reply. Do it while
  // the user's keyboard and pointer still belong to the local desktop.
  if (m_ic != nullptr) {
    if (char *discarded = XmbResetIC(m_ic))
      XFree(discarded);
    m_filtered.clear();
  }
  LOG_INFO("X11 input capture begin: mapping grab window");
  if (m_watchdog)
    m_watchdog->arm();
  // raise and show the window, required to grab mouse and keyboard
  XMapRaised(m_display, m_window);
  XFlush(m_display);

  // see if grabbing the mouse and keyboard, if primary, is possible
  if (m_isPrimary && !grabMouseAndKeyboard()) {
    // Never leave the fullscreen grab window mapped without a grab — it can
    // swallow pointer events and make the desktop feel dead until something
    // else unmaps it.
    releaseInputGrab();
    LOG_WARN("can't grab mouse/keyboard; staying on primary screen");
    return false;
  }
  LOG_INFO("X11 input capture ready: grabbed=%d", m_inputGrabbed);
  return true;
}

void XWindowsScreen::leave()
{
  // Under XGrabPointer, parking on the jump-edge (instead of center) can break
  // relative tracking / edge switching on X11. Keep primary park at center;
  // secondary still parks at the leave point for unused-monitor visibility.
  if (m_isPrimary) {
    m_parkX = m_xCenter;
    m_parkY = m_yCenter;
  } else {
    m_parkX = m_xCursor;
    m_parkY = m_yCursor;
  }

  if (!m_isPrimary) {
    // restore the previous keyboard auto-repeat state.  if the user
    // changed the auto-repeat configuration while on the client then
    // that state is lost.  that's because we can't get notified by
    // the X server when the auto-repeat configuration is changed so
    // we can't track the desired configuration.
    if (m_autoRepeat) {
      // XAutoRepeatOn(m_display);
    }

    // move hider window under the parked cursor
    XMoveWindow(m_display, m_window, m_parkX, m_parkY);
  }

  // canLeave() already mapped + grabbed on primary; avoid a second grab race.
  if (!m_isPrimary)
    XMapRaised(m_display, m_window);

  // save current focus
  XGetInputFocus(m_display, &m_lastFocus, &m_lastFocusRevert);

  // take focus
  if (m_isPrimary || !m_preserveFocus) {
    XSetInputFocus(m_display, m_window, RevertToPointerRoot, CurrentTime);
  }

  // now warp the mouse.  we warp after showing the window so we're
  // guaranteed to get the mouse leave event and to prevent the
  // keyboard focus from changing under point-to-focus policies.
  if (m_isPrimary) {
    LOG_VERBOSE("parking cursor on leave: %+d, %+d", m_parkX, m_parkY);
    if (m_xi2detected) {
      // XI2 supplies physical deltas. The synthetic warp generates no raw
      // motion, so no round trip or queue drain is necessary here.
      XWarpPointer(m_display, None, m_root, 0, 0, 0, 0, m_parkX, m_parkY);
      XFlush(m_display);
      m_xCursor = m_parkX;
      m_yCursor = m_parkY;
    } else {
      warpCursor(m_parkX, m_parkY);
    }
  }

  // set input context focus to our window
  if (m_ic != nullptr) {
    XSetICFocus(m_ic);
  }

  // now off screen
  m_isOnScreen = false;
  m_captureLogTimer.start();
  m_captureMotionCount = 0;
  m_captureButtonCount = 0;
  m_captureKeyCount = 0;
  LOG_INFO("X11 input capture off-screen: grabbed=%d park=%d,%d", m_inputGrabbed, m_parkX, m_parkY);
  m_rawMotionRemainderX = 0.0;
  m_rawMotionRemainderY = 0.0;
}

bool XWindowsScreen::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  // fail if we don't have the requested clipboard
  if (m_clipboard[id] == nullptr) {
    return false;
  }

  // Phone/companion clipboard sync must win over an armed delayed file paste;
  // otherwise Linux keeps an empty CLIPBOARD after grab+ignored set.
  if (m_hasDelayedFilePaste && id == kClipboardClipboard) {
    if (clipboard == nullptr) {
      LOG_DEBUG("ignoring empty clipboard grab; delayed file paste is armed");
      return true;
    }
    bool hasContent = false;
    if (clipboard->open(0)) {
      const bool hasText =
          clipboard->has(IClipboard::Format::Text) && !clipboard->get(IClipboard::Format::Text).empty();
      const bool hasBitmap =
          clipboard->has(IClipboard::Format::Bitmap) && !clipboard->get(IClipboard::Format::Bitmap).empty();
      hasContent = hasText || hasBitmap;
      clipboard->close();
    }
    if (hasContent) {
      LOG_DEBUG("clearing delayed file paste; applying clipboard from peer");
      clearDelayedFilePaste();
    } else {
      LOG_DEBUG("ignoring clipboard update; delayed file paste is armed");
      return true;
    }
  } else if (id == kClipboardClipboard) {
    clearDelayedFilePaste();
  }

  // get the actual time.  ICCCM does not allow CurrentTime.
  Time timestamp = XWindowsUtil::getCurrentTime(m_display, m_clipboard[id]->getWindow());

  if (clipboard != nullptr) {
    // save clipboard data
    if (!Clipboard::copy(m_clipboard[id], clipboard, timestamp)) {
      return false;
    }
    // Remember what we published so the poll below does not send our own
    // data back to the peer that just gave it to us.
    if (id < kClipboardEnd) {
      m_lastClipboardMarshall[id] = IClipboard::marshall(clipboard);
    }
    return true;
  } else {
    // assert clipboard ownership
    if (!m_clipboard[id]->open(timestamp)) {
      return false;
    }
    m_clipboard[id]->empty();
    m_clipboard[id]->close();
    return true;
  }
}

void XWindowsScreen::prepareDelayedFilePaste(deskflow::PastePull pullFiles,
      std::function<std::vector<deskflow::FileOffer>()> listFiles)
{
  clearDelayedFilePaste();
  if (!pullFiles || !listFiles || m_clipboard[kClipboardClipboard] == nullptr) return;
  if (!XWindowsClipboardFiles::available()) {
    LOG_ERR("X11 file paste requires a build with FUSE 3; refusing eager download");
    ipcSendToClient(QStringLiteral("fileTransfer"), QStringLiteral("error|Linux file paste requires FUSE 3 support"));
    return;
  }
  m_hasDelayedFilePaste = true;
  // Replace the previous clipboard now, but never render file contents from a
  // SelectionRequest. The real virtual paths are installed once metadata mounts.
  auto *clipboard = m_clipboard[kClipboardClipboard];
  const Time time = XWindowsUtil::getCurrentTime(m_display, clipboard->getWindow());
  if (!clipboard->open(time)) { clearDelayedFilePaste(); return; }
  if (!clipboard->empty()) { clipboard->close(); clearDelayedFilePaste(); return; }
  clipboard->add(IClipboard::Format::Files, {});
  clipboard->close();
  m_virtualClipboardFiles = std::make_unique<XWindowsClipboardFiles>(
      m_events, std::move(pullFiles), std::move(listFiles), [this](const std::vector<std::string> &paths) {
        if (!m_hasDelayedFilePaste) return;
        auto *clipboard = m_clipboard[kClipboardClipboard];
        const Time time = XWindowsUtil::getCurrentTime(m_display, clipboard->getWindow());
        if (!clipboard->open(time)) return;
        if (!clipboard->empty()) { clipboard->close(); return; }
        const auto data = deskflow::clipboardDataFromPaths(paths);
        clipboard->add(IClipboard::Format::Files, data);
        clipboard->close();
        m_lastClipboardFiles = data;
        m_receivedFileClipboardFiles = data;
      });
}

void XWindowsScreen::clearDelayedFilePaste()
{
  m_hasDelayedFilePaste = false;
  m_virtualClipboardFiles.reset();
  m_receivedFileClipboardFiles.clear();
}

void XWindowsScreen::checkClipboards()
{
  pollExternalClipboard();
}

void XWindowsScreen::startClipboardMonitor()
{
  if (m_events == nullptr) {
    return;
  }

#if HAVE_XFIXES
  int errorBase = 0;
  m_xfixes = (XFixesQueryExtension(m_display, &m_xfixesEventBase, &errorBase) != 0);
  if (m_xfixes && m_clipboard[kClipboardClipboard] != nullptr) {
    XFixesSelectSelectionInput(
        m_display, m_window, m_clipboard[kClipboardClipboard]->getSelection(),
        XFixesSetSelectionOwnerNotifyMask | XFixesSelectionWindowDestroyNotifyMask |
            XFixesSelectionClientCloseNotifyMask
    );
    LOG_INFO("XFixes clipboard monitor enabled (Linux clipboard sync)");
  } else {
    LOG_INFO("XFixes unavailable; using clipboard poll for Linux sync");
  }
#endif

  if (m_clipboardPollTimer == nullptr) {
    // Clipboard managers often keep CLIPBOARD ownership, so SelectionClear
    // never reaches us; poll content as a fallback. A poll is a full ICCCM
    // read (~100ms of blocking X round trips), so keep it rare when XFixes
    // already reports every ownership change.
    double pollInterval = 0.4;
#if HAVE_XFIXES
    if (m_xfixes) {
      pollInterval = 2.0;
    }
#endif
    m_clipboardPollTimer = m_events->newTimer(pollInterval, nullptr);
    m_events->addHandler(EventTypes::Timer, m_clipboardPollTimer, [this](const auto &) { pollExternalClipboard(); });
  }
}

void XWindowsScreen::stopClipboardMonitor()
{
  if (m_events != nullptr && m_clipboardPollTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_clipboardPollTimer);
    m_events->deleteTimer(m_clipboardPollTimer);
  }
  m_clipboardPollTimer = nullptr;
}

void XWindowsScreen::onClipboardOwnershipChanged(ClipboardID id)
{
  if ((m_isPrimary && !m_isOnScreen) || id >= kClipboardEnd || m_clipboard[id] == nullptr) {
    return;
  }
  const Window owner = XGetSelectionOwner(m_display, m_clipboard[id]->getSelection());
  if (owner == m_window) {
    return;
  }
  LOG_DEBUG("clipboard %u ownership changed (owner=0x%08lx)", static_cast<unsigned>(id), static_cast<unsigned long>(owner));
  // Ownership changes are not necessarily content changes. Clipboard managers
  // also take ownership of data we just received from a peer. Use the same
  // fingerprint check as the fallback poll before announcing a local copy.
  if (id == kClipboardClipboard)
    pollExternalClipboard(true);
  else
    sendClipboardEvent(EventTypes::ClipboardGrabbed, id);
}

void XWindowsScreen::pollExternalClipboard(bool forceFileCopy)
{
  if (!m_clipboardDiagnosticTimer.isValid() || m_clipboardDiagnosticTimer.elapsed() >= 30000) {
    LOG_INFO("X11 clipboard monitor: onScreen=%d grabbed=%d busy=%d fileOffer=%d cachedBytes=%zu",
             m_isOnScreen, m_inputGrabbed, m_clipboardPollBusy, m_hasDelayedFilePaste,
             m_lastClipboardMarshall[kClipboardClipboard].size());
    m_clipboardDiagnosticTimer.restart();
  }
  if (m_isPrimary && !m_isOnScreen && m_captureLogTimer.isValid() && m_captureLogTimer.elapsed() >= 10000) {
    LOG_INFO("X11 input capture alive: grabbed=%d park=%d,%d motion=%u buttons=%u keys=%u", m_inputGrabbed,
             m_parkX, m_parkY, m_captureMotionCount, m_captureButtonCount, m_captureKeyCount);
    m_captureMotionCount = 0;
    m_captureButtonCount = 0;
    m_captureKeyCount = 0;
    m_captureLogTimer.restart();
  }
  if ((m_isPrimary && !m_isOnScreen) || m_clipboardPollBusy) {
    return;
  }
  m_clipboardPollBusy = true;

  // Android companion only consumes CLIPBOARD (id 0), not PRIMARY.
  const ClipboardID id = kClipboardClipboard;
  if (m_clipboard[id] == nullptr) {
    m_clipboardPollBusy = false;
    return;
  }

  const Window owner = XGetSelectionOwner(m_display, m_clipboard[id]->getSelection());
  if (owner == None && m_hasDelayedFilePaste) clearDelayedFilePaste();
  if (owner == m_window) {
    // We own CLIPBOARD (e.g. right after a phone→PC sync): the content is
    // whatever we published, so there is nothing external to detect and the
    // fingerprint is already up to date from setClipboard().
    m_clipboardPollBusy = false;
    return;
  }

  Clipboard probe;
  if (!getClipboard(id, &probe)) {
    m_clipboardPollBusy = false;
    return;
  }

  bool hasContent = false;
  std::string filesData;
  if (probe.open(0)) {
    if (probe.has(IClipboard::Format::Files)) {
      filesData = probe.get(IClipboard::Format::Files);
    }
    hasContent = (probe.has(IClipboard::Format::Text) && !probe.get(IClipboard::Format::Text).empty()) ||
                 (probe.has(IClipboard::Format::Bitmap) && !probe.get(IClipboard::Format::Bitmap).empty()) ||
                 !filesData.empty();
    probe.close();
  }
  if (!hasContent) {
    if (forceFileCopy) {
      LOG_WARN("X11 clipboard owner changed but no supported content was read (owner=0x%lx); polling will retry",
               static_cast<unsigned long>(owner));
    }
    m_clipboardPollBusy = false;
    return;
  }

  // Clipboard managers may take ownership of our virtual URI list. Keep the
  // mount alive and do not advertise its paths back to the source machine.
  if (m_hasDelayedFilePaste && !filesData.empty() && filesData == m_receivedFileClipboardFiles) {
    m_clipboardPollBusy = false;
    return;
  }
  if (m_hasDelayedFilePaste) clearDelayedFilePaste();

  const std::string data = probe.marshall();
  const bool freshFileCopy = forceFileCopy && !filesData.empty() && filesData != m_receivedFileClipboardFiles;
  if (!freshFileCopy && data == m_lastClipboardMarshall[id] && filesData == m_lastClipboardFiles) {
    m_clipboardPollBusy = false;
    return;
  }

  m_lastClipboardMarshall[id] = data;
  m_lastClipboardFiles = filesData;
  LOG_INFO("detected external CLIPBOARD change (%zu bytes); notifying server", data.size());
  sendClipboardEvent(EventTypes::ClipboardGrabbed, id);
  m_clipboardPollBusy = false;
}

void XWindowsScreen::openScreensaver(bool notify)
{
  m_screensaverNotify = notify;
  if (!m_screensaverNotify) {
    m_screensaver->disable();
  }
}

void XWindowsScreen::closeScreensaver()
{
  if (!m_screensaverNotify) {
    m_screensaver->enable();
  }
}

void XWindowsScreen::screensaver(bool activate)
{
  if (activate) {
    m_screensaver->activate();
  } else {
    m_screensaver->deactivate();
  }
}

void XWindowsScreen::resetOptions()
{
  m_xtestIsXineramaUnaware = true;
  m_preserveFocus = false;
}

void XWindowsScreen::setOptions(const OptionsList &options)
{
  if (options.size() % 2 != 0) {
    LOG_ERR("options are the incorrect size, can not process them");
    return;
  }
  for (uint32_t i = 0, n = options.size(); i < n; i += 2) {
    if (options[i] == kOptionXTestXineramaUnaware) {
      m_xtestIsXineramaUnaware = (options[i + 1] != 0);
      LOG_VERBOSE("library, XTest is Xinerama unaware %s", m_xtestIsXineramaUnaware ? "true" : "false");
    } else if (options[i] == kOptionScreenPreserveFocus) {
      m_preserveFocus = (options[i + 1] != 0);
      LOG_VERBOSE("preserve focus: %s", m_preserveFocus ? "true" : "false");
    }
  }
}

void XWindowsScreen::setSequenceNumber(uint32_t seqNum)
{
  m_sequenceNumber = seqNum;
}

bool XWindowsScreen::isPrimary() const
{
  return m_isPrimary;
}

std::string XWindowsScreen::getSecureInputApp() const
{
  // ignore on Linux
  return "";
}

void *XWindowsScreen::getEventTarget() const
{
  return const_cast<XWindowsScreen *>(this);
}

bool XWindowsScreen::getClipboard(ClipboardID id, IClipboard *clipboard) const
{
  assert(clipboard != nullptr);
  // Do not turn a remote virtual file offer back into a local file copy.
  if (id == kClipboardClipboard && m_hasDelayedFilePaste && m_clipboard[id] &&
      XGetSelectionOwner(m_display, m_clipboard[id]->getSelection()) == m_window) return false;

  // fail if we don't have the requested clipboard
  if (m_clipboard[id] == nullptr) {
    return false;
  }

  // get the actual time.  ICCCM does not allow CurrentTime.
  Time timestamp = XWindowsUtil::getCurrentTime(m_display, m_clipboard[id]->getWindow());

  // copy the clipboard
  return Clipboard::copy(clipboard, m_clipboard[id], timestamp);
}

void XWindowsScreen::getShape(int32_t &x, int32_t &y, int32_t &w, int32_t &h) const
{
  x = m_x;
  y = m_y;
  w = m_w;
  h = m_h;
}

void XWindowsScreen::getCursorPos(int32_t &x, int32_t &y) const
{
  Window root;
  Window window;
  int mx;
  int my;
  int xWindow;
  int yWindow;
  unsigned int mask;
  if (XQueryPointer(m_display, m_root, &root, &window, &mx, &my, &xWindow, &yWindow, &mask)) {
    x = mx;
    y = my;
  } else {
    x = m_xCenter;
    y = m_yCenter;
  }
}

void XWindowsScreen::reconfigure(uint32_t activeSides)
{
  const static auto sidesText = sidesMaskToString(activeSides);
  LOG_DEBUG("active sides: %s (0x%02x)", sidesText.c_str(), activeSides);
  m_activeSides = activeSides;
}

uint32_t XWindowsScreen::activeSides()
{
  return m_activeSides;
}

void XWindowsScreen::warpCursor(int32_t x, int32_t y)
{
  // warp mouse
  warpCursorNoFlush(x, y);

  // Never consume key/button releases or follow a continuously growing queue.
  constexpr int maxWarpMotions = 64;
  constexpr qint64 warpBudgetMs = 4;
  QElapsedTimer elapsed;
  elapsed.start();
  const int limit = std::min(maxWarpMotions, XEventsQueued(m_display, QueuedAlready));
  XEvent event;
  for (int i = 0; i < limit && elapsed.elapsed() < warpBudgetMs; ++i) {
    if (!XCheckMaskEvent(m_display, PointerMotionMask, &event))
      break;
  }

  // save position as last position
  m_xCursor = x;
  m_yCursor = y;
}

uint32_t XWindowsScreen::registerHotKey(KeyID key, KeyModifierMask mask)
{
  // only allow certain modifiers
  if ((mask & ~(KeyModifierShift | KeyModifierControl | KeyModifierAlt | KeyModifierSuper)) != 0) {
    LOG_DEBUG("could not map hotkey id=%04x mask=%04x", key, mask);
    return 0;
  }

  // fail if no keys
  if (key == kKeyNone && mask == 0) {
    return 0;
  }

  // convert to X
  unsigned int modifiers;
  if (!m_keyState->mapModifiersToX(mask, modifiers)) {
    // can't map all modifiers
    LOG_DEBUG("could not map hotkey id=%04x mask=%04x", key, mask);
    return 0;
  }
  XWindowsKeyState::KeycodeList keycodes;
  m_keyState->mapKeyToKeycodes(key, keycodes);
  if (key != kKeyNone && keycodes.empty()) {
    // can't map key
    LOG_DEBUG("could not map hotkey id=%04x mask=%04x", key, mask);
    return 0;
  }

  // choose hotkey id
  uint32_t id;
  if (!m_oldHotKeyIDs.empty()) {
    id = m_oldHotKeyIDs.back();
    m_oldHotKeyIDs.pop_back();
  } else {
    id = m_hotKeys.size() + 1;
  }
  HotKeyList &hotKeys = m_hotKeys[id];

  // all modifier hotkey must be treated specially.  for each modifier
  // we need to grab the modifier key in combination with all the other
  // requested modifiers.
  bool err = false;
  {
    XWindowsUtil::ErrorLock lock(m_display, &err);
    if (key == kKeyNone) {
      static const KeyModifierMask s_hotKeyModifiers[] = {
          KeyModifierShift, KeyModifierControl, KeyModifierAlt, KeyModifierMeta, KeyModifierSuper
      };

      XModifierKeymap *modKeymap = XGetModifierMapping(m_display);
      for (size_t j = 0; j < std::size(s_hotKeyModifiers) && !err; ++j) {
        // skip modifier if not in mask
        if ((mask & s_hotKeyModifiers[j]) == 0) {
          continue;
        }

        // skip with error if we can't map remaining modifiers
        unsigned int modifiers2;
        if (KeyModifierMask mask2 = (mask & ~s_hotKeyModifiers[j]); !m_keyState->mapModifiersToX(mask2, modifiers2)) {
          err = true;
          continue;
        }

        // compute modifier index for modifier.  there should be
        // exactly one X modifier missing
        int index;
        switch (modifiers ^ modifiers2) {
        case ShiftMask:
          index = ShiftMapIndex;
          break;

        case LockMask:
          index = LockMapIndex;
          break;

        case ControlMask:
          index = ControlMapIndex;
          break;

        case Mod1Mask:
          index = Mod1MapIndex;
          break;

        case Mod2Mask:
          index = Mod2MapIndex;
          break;

        case Mod3Mask:
          index = Mod3MapIndex;
          break;

        case Mod4Mask:
          index = Mod4MapIndex;
          break;

        case Mod5Mask:
          index = Mod5MapIndex;
          break;

        default:
          err = true;
          continue;
        }

        // grab each key for the modifier
        const KeyCode *modifiermap = modKeymap->modifiermap + index * modKeymap->max_keypermod;
        for (int k = 0; k < modKeymap->max_keypermod && !err; ++k) {
          KeyCode code = modifiermap[k];
          if (modifiermap[k] != 0) {
            XGrabKey(m_display, code, modifiers2, m_root, False, GrabModeAsync, GrabModeAsync);
            if (!err) {
              hotKeys.push_back(std::make_pair(code, modifiers2));
              m_hotKeyToIDMap[HotKeyItem(code, modifiers2)] = id;
            }
          }
        }
      }
      XFreeModifiermap(modKeymap);
    }

    // a non-modifier key must be insensitive to CapsLock, NumLock and
    // ScrollLock, so we have to grab the key with every combination of
    // those.
    else {
      // collect available toggle modifiers
      unsigned int modifier;
      unsigned int toggleModifiers[3];
      size_t numToggleModifiers = 0;
      if (m_keyState->mapModifiersToX(KeyModifierCapsLock, modifier)) {
        toggleModifiers[numToggleModifiers++] = modifier;
      }
      if (m_keyState->mapModifiersToX(KeyModifierNumLock, modifier)) {
        toggleModifiers[numToggleModifiers++] = modifier;
      }
      if (m_keyState->mapModifiersToX(KeyModifierScrollLock, modifier)) {
        toggleModifiers[numToggleModifiers++] = modifier;
      }

      for (auto j = keycodes.begin(); j != keycodes.end() && !err; ++j) {
        for (size_t i = 0; i < (1u << numToggleModifiers); ++i) {
          // add toggle modifiers for index i
          unsigned int tmpModifiers = modifiers;
          if ((i & 1) != 0) {
            tmpModifiers |= toggleModifiers[0];
          }
          if ((i & 2) != 0) {
            tmpModifiers |= toggleModifiers[1];
          }
          if ((i & 4) != 0) {
            tmpModifiers |= toggleModifiers[2];
          }

          // add grab
          XGrabKey(m_display, *j, tmpModifiers, m_root, False, GrabModeAsync, GrabModeAsync);
          if (!err) {
            hotKeys.push_back(std::make_pair(*j, tmpModifiers));
            m_hotKeyToIDMap[HotKeyItem(*j, tmpModifiers)] = id;
          }
        }
      }
    }
  }

  if (err) {
    // if any failed then unregister any we did get
    for (const auto &[keyCode, keyMask] : hotKeys) {
      XUngrabKey(m_display, keyCode, keyMask, m_root);
      m_hotKeyToIDMap.erase(HotKeyItem(keyCode, keyMask));
    }

    m_oldHotKeyIDs.push_back(id);
    m_hotKeys.erase(id);
    LOG(
        (CLOG_WARN "failed to register hotkey %s (id=%04x mask=%04x)", deskflow::KeyMap::formatKey(key, mask).c_str(),
         key, mask)
    );
    return 0;
  }

  LOG(
      (CLOG_DEBUG "registered hotkey %s (id=%04x mask=%04x) as id=%d", deskflow::KeyMap::formatKey(key, mask).c_str(),
       key, mask, id)
  );
  return id;
}

void XWindowsScreen::unregisterHotKey(uint32_t id)
{
  // look up hotkey
  HotKeyMap::iterator i = m_hotKeys.find(id);
  if (i == m_hotKeys.end()) {
    return;
  }

  // unregister with OS
  bool err = false;
  {
    XWindowsUtil::ErrorLock lock(m_display, &err);
    const HotKeyList &hotKeys = i->second;
    for (const auto &[keyCode, keyMask] : hotKeys) {
      XUngrabKey(m_display, keyCode, keyMask, m_root);
      m_hotKeyToIDMap.erase(HotKeyItem(keyCode, keyMask));
    }
  }
  if (err) {
    LOG_WARN("failed to unregister hotkey id=%d", id);
  } else {
    LOG_DEBUG("unregistered hotkey id=%d", id);
  }

  // discard hot key from map and record old id for reuse
  m_hotKeys.erase(i);
  m_oldHotKeyIDs.push_back(id);
}

void XWindowsScreen::fakeInputBegin()
{
  // FIXME -- not implemented
}

void XWindowsScreen::fakeInputEnd()
{
  // FIXME -- not implemented
}

int32_t XWindowsScreen::getJumpZoneSize() const
{
  return 1;
}

bool XWindowsScreen::isAnyMouseButtonDown(uint32_t &) const
{
  // query the pointer to get the button state
  Window root;
  Window window;
  int xRoot;
  int yRoot;
  int xWindow;
  int yWindow;
  if (unsigned int state;
      XQueryPointer(m_display, m_root, &root, &window, &xRoot, &yRoot, &xWindow, &yWindow, &state)) {
    return ((state & (Button1Mask | Button2Mask | Button3Mask | Button4Mask | Button5Mask)) != 0);
  }

  return false;
}

void XWindowsScreen::getCursorCenter(int32_t &x, int32_t &y) const
{
  x = m_xCenter;
  y = m_yCenter;
}

void XWindowsScreen::fakeKeyDown(KeyID id, KeyModifierMask mask, KeyButton button, const std::string &lang)
{
  PlatformScreen::fakeKeyDown(id, mask, button, lang);
  maybeShowMouseLocatorForKey(id, mask);
}

void XWindowsScreen::fakeMouseButton(ButtonID button, bool press)
{
  const unsigned int xButton = mapButtonToX(button);
  if (xButton > 0 && xButton < 11) {
    XTestFakeButtonEvent(m_display, xButton, press ? True : False, CurrentTime);
    XFlush(m_display);
  }
  if (press) {
    maybeShowMouseLocator(button, 0);
  }
}

void XWindowsScreen::fakeMouseMove(int32_t x, int32_t y)
{
  if (m_xinerama && m_xtestIsXineramaUnaware) {
    XWarpPointer(m_display, None, m_root, 0, 0, 0, 0, x, y);
  } else {
    XTestFakeMotionEvent(m_display, DefaultScreen(m_display), x, y, CurrentTime);
  }
  XFlush(m_display);
}

void XWindowsScreen::fakeMouseRelativeMove(int32_t dx, int32_t dy) const
{
  // FIXME -- ignore xinerama for now
  XTestFakeRelativeMotionEvent(m_display, dx, dy, CurrentTime);
  XFlush(m_display);
}

void XWindowsScreen::fakeMouseWheel(ScrollDelta delta) const
{
  if (delta.y == 0 && delta.x == 0) {
    return;
  }
  delta = applyScrollModifier(delta);
  bool isYScroll = delta.y != 0;
  int32_t axisDelta = delta.y == 0 ? delta.x : delta.y;

  ButtonID btn = kButtonNone;
  if (isYScroll) {
    btn = axisDelta >= 0 ? kX11ScrollWheelUp : kX11ScrollWheelDown;
  } else {
    btn = axisDelta >= 0 ? kX11ScrollWheelLeft : kX11ScrollWheelRight;
  }
  const unsigned int button = mapButtonToX(btn);

  // If the XServer does not support the Y scroll send PageUp/PageDown keystrokes instead.
  if (const KeyCode keycode = XKeysymToKeycode(m_display, delta.y >= 0 ? XK_Page_Up : XK_Page_Down);
      button == 0 && isYScroll && keycode != 0) {
    XTestFakeKeyEvent(m_display, keycode, True, CurrentTime);
    XTestFakeKeyEvent(m_display, keycode, False, CurrentTime);
    return;
  }

  // now use absolute value of delta
  if (axisDelta < 0) {
    axisDelta = -axisDelta;
  }

  // send as many clicks as necessary
  while (axisDelta > 0) {
    XTestFakeButtonEvent(m_display, button, True, CurrentTime);
    XTestFakeButtonEvent(m_display, button, False, CurrentTime);
    axisDelta -= s_scrollDelta;
  }
  XFlush(m_display);
}

Display *XWindowsScreen::openDisplay(const char *displayName)
{
  // get the DISPLAY
  if (displayName == nullptr) {
    displayName = std::getenv("DISPLAY");
    if (displayName == nullptr) {
      displayName = ":0.0";
    }
  }

  // open the display
  LOG_VERBOSE("calling XOpenDisplay(\"%s\")", displayName);
  Display *display = XOpenDisplay(displayName);
  if (display == nullptr) {
    throw ScreenUnavailableException();
  }

  const auto *session = std::getenv("XDG_SESSION_TYPE");
  LOG_INFO("X11 clipboard backend: display=%s session=%s role=%s", DisplayString(display),
           session ? session : "unset", m_isPrimary ? "server" : "client");

  // verify the availability of the XTest extension
  if (!m_isPrimary) {
    int majorOpcode;
    int firstEvent;
    int firstError;
    if (!XQueryExtension(display, XTestExtensionName, &majorOpcode, &firstEvent, &firstError)) {
      LOG_ERR("the XTest extension is not available");
      XCloseDisplay(display);
      throw ScreenOpenFailureException();
    }
  }

#if HAVE_XKB_EXTENSION
  {
    m_xkb = false;
    int major = XkbMajorVersion;
    int minor = XkbMinorVersion;
    if (XkbLibraryVersion(&major, &minor)) {
      int opcode;
      int firstError;
      if (XkbQueryExtension(display, &opcode, &m_xkbEventBase, &firstError, &major, &minor)) {
        m_xkb = true;
        XkbSelectEvents(display, XkbUseCoreKbd, XkbMapNotifyMask, XkbMapNotifyMask);
        XkbSelectEventDetails(display, XkbUseCoreKbd, XkbStateNotifyMask, XkbGroupStateMask, XkbGroupStateMask);
      }
    }
  }
#endif

#if HAVE_X11_EXTENSIONS_XRANDR_H
  // query for XRandR extension
  int dummyError;
  m_xrandr = XRRQueryExtension(display, &m_xrandrEventBase, &dummyError);
  if (m_xrandr) {
    // enable XRRScreenChangeNotifyEvent
    XRRSelectInput(display, DefaultRootWindow(display), RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask);
  }
#endif

  return display;
}

void XWindowsScreen::saveShape()
{
  // get shape of default screen
  setShape(WidthOfScreen(DefaultScreenOfDisplay(m_display)), HeightOfScreen(DefaultScreenOfDisplay(m_display)));
}

void XWindowsScreen::setShape(int32_t width, int32_t height)
{
  // set shape
  m_x = 0;
  m_y = 0;

  m_w = width;
  m_h = height;

  // get center of screen
  m_xCenter = m_x + (m_w >> 1);
  m_yCenter = m_y + (m_h >> 1);
  if (m_isOnScreen || (m_parkX == 0 && m_parkY == 0)) {
    m_parkX = m_xCenter;
    m_parkY = m_yCenter;
  }

  // check if xinerama is enabled and there is more than one screen.
  // get center of first Xinerama screen.  Xinerama appears to have
  // a bug when XWarpPointer() is used in combination with
  // XGrabPointer().  in that case, the warp is successful but the
  // next pointer motion warps the pointer again, apparently to
  // constrain it to some unknown region, possibly the region from
  // 0,0 to Wm,Hm where Wm (Hm) is the minimum width (height) over
  // all physical screens.  this warp only seems to happen if the
  // pointer wasn't in that region before the XWarpPointer().  the
  // second (unexpected) warp causes deskflow to think the pointer
  // has been moved when it hasn't.  to work around the problem,
  // we warp the pointer to the center of the first physical
  // screen instead of the logical screen.
  m_xinerama = false;
#if HAVE_X11_EXTENSIONS_XINERAMA_H
  int eventBase;
  int errorBase;
  if ((XineramaQueryExtension(m_display, &eventBase, &errorBase) != 0) && (XineramaIsActive(m_display) != 0)) {
    int numScreens;
    XineramaScreenInfo *screens;
    screens = XineramaQueryScreens(m_display, &numScreens);
    if (screens != nullptr) {
      if (numScreens > 1) {
        m_xinerama = true;
        for (int n = 0; n < numScreens; n++) {
          LOG_DEBUG(
              "xinerama screen: %d origin: %d,%d size: %dx%d", n, screens[n].x_org, screens[n].y_org, screens[n].width,
              screens[n].height
          );
          m_xCenter = std::max(m_xCenter, (screens[n].x_org + screens[n].width) >> 1);
          m_yCenter = std::max(m_yCenter, (screens[n].y_org + screens[n].height) >> 1);
        }
      }
      XFree(screens);
    }
  }
#endif

  LOG_DEBUG("center: %d,%d", m_xCenter, m_yCenter);
}

Window XWindowsScreen::openWindow() const
{
  // default window attributes.  we don't want the window manager
  // messing with our window and we don't want the cursor to be
  // visible inside the window.
  XSetWindowAttributes attr;
  attr.do_not_propagate_mask = 0;
  attr.override_redirect = True;
  attr.cursor = createBlankCursor();

  // adjust attributes and get size and shape
  int32_t x;
  int32_t y;
  int32_t w;
  int32_t h;
  if (m_isPrimary) {
    // grab window attributes.  this window is used to capture user
    // input when the user is focused on another client.  it covers
    // the whole screen.
    attr.event_mask = PointerMotionMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask |
                      KeymapStateMask | PropertyChangeMask;
    x = m_x;
    y = m_y;
    w = m_w;
    h = m_h;
  } else {
    // cursor hider window attributes.  this window is used to hide the
    // cursor when it's not on the screen.  the window is hidden as soon
    // as the cursor enters the screen or the display's real mouse is
    // moved.  we'll reposition the window as necessary so its
    // position here doesn't matter.  it only needs to be 1x1 because
    // it only needs to contain the cursor's hotspot.
    attr.event_mask = LeaveWindowMask;
    x = 0;
    y = 0;
    w = 1;
    h = 1;
  }

  // create and return the window
  Window window = XCreateWindow(
      m_display, m_root, x, y, w, h, 0, 0, InputOnly, CopyFromParent,
      CWDontPropagate | CWEventMask | CWOverrideRedirect | CWCursor, &attr
  );
  if (window == None) {
    throw ScreenOpenFailureException();
  }
  return window;
}

void XWindowsScreen::openIM()
{
  // open the input methods
  XIM im = XOpenIM(m_display, nullptr, nullptr, nullptr);
  if (im == nullptr) {
    LOG_INFO("no support for IM");
    return;
  }

  // find the appropriate style.  deskflow supports XIMPreeditNothing
  // only at the moment.
  XIMStyles *styles;
  if (XGetIMValues(im, XNQueryInputStyle, &styles, nullptr) != nullptr || styles == nullptr) {
    LOG_WARN("cannot get IM styles");
    XCloseIM(im);
    return;
  }
  XIMStyle style = 0;
  for (unsigned short i = 0; i < styles->count_styles; ++i) {
    style = styles->supported_styles[i];
    if (((style & XIMPreeditNothing) != 0) && ((style & (XIMStatusNothing | XIMStatusNone)) != 0)) {
      break;
    }
  }
  XFree(styles);
  if (style == 0) {
    LOG_INFO("no supported IM styles");
    XCloseIM(im);
    return;
  }

  // create an input context for the style and tell it about our window
  XIC ic = XCreateIC(im, XNInputStyle, style, XNClientWindow, m_window, nullptr);
  if (ic == nullptr) {
    LOG_WARN("cannot create IC");
    XCloseIM(im);
    return;
  }

  // find out the events we must select for and do so
  unsigned long mask;
  if (XGetICValues(ic, XNFilterEvents, &mask, nullptr) != nullptr) {
    LOG_WARN("cannot get IC filter events");
    XDestroyIC(ic);
    XCloseIM(im);
    return;
  }

  // we have IM
  m_im = im;
  m_ic = ic;
  m_lastKeycode = 0;

  // select events on our window that IM requires
  XWindowAttributes attr;
  XGetWindowAttributes(m_display, m_window, &attr);
  XSelectInput(m_display, m_window, attr.your_event_mask | mask);

  // listen for screen-resize messages
  XSelectInput(m_display, m_root, StructureNotifyMask);
}

void XWindowsScreen::sendEvent(EventTypes type, void *data)
{
  m_events->addEvent(Event(type, getEventTarget(), data));
}

void XWindowsScreen::sendClipboardEvent(EventTypes type, ClipboardID id)
{
  auto *info = (ClipboardInfo *)malloc(sizeof(ClipboardInfo));
  info->m_id = id;
  info->m_sequenceNumber = m_sequenceNumber;
  sendEvent(type, info);
}

IKeyState *XWindowsScreen::getKeyState() const
{
  return m_keyState;
}

Bool XWindowsScreen::findKeyEvent(Display *, XEvent *xevent, XPointer arg)
{
  const auto *filter = reinterpret_cast<KeyEventFilter *>(arg);
  return (xevent->type == filter->m_event && xevent->xkey.window == filter->m_window &&
          xevent->xkey.time == filter->m_time && xevent->xkey.keycode == filter->m_keycode)
             ? True
             : False;
}

void XWindowsScreen::handleSystemEvent(const Event &event)
{
  auto *xevent = static_cast<XEvent *>(event.getData());
  assert(xevent != nullptr);

  // update key state
  bool isRepeat = false;
  if (m_isPrimary) {
    if (xevent->type == KeyRelease) {
      // check if this is a key repeat by getting the next
      // KeyPress event that has the same key and time as
      // this release event, if any.  first prepare the
      // filter info.
      KeyEventFilter filter;
      filter.m_event = KeyPress;
      filter.m_window = xevent->xkey.window;
      filter.m_time = xevent->xkey.time;
      filter.m_keycode = xevent->xkey.keycode;
      XEvent xevent2;
      isRepeat = (XCheckIfEvent(m_display, &xevent2, &XWindowsScreen::findKeyEvent, (XPointer)&filter) == True);
    }

    if (xevent->type == KeyPress || xevent->type == KeyRelease) {
      if (xevent->xkey.window == m_root) {
        // this is a hot key
        onHotKey(xevent->xkey, isRepeat);
        return;
      } else if (!m_isOnScreen && onHotKey(xevent->xkey, isRepeat)) {
        return;
      }

      bool down = (isRepeat || xevent->type == KeyPress);
      KeyModifierMask state = m_keyState->mapModifiersFromX(xevent->xkey.state);
      m_keyState->onKey(xevent->xkey.keycode, down, state);
    }
  }

  // let input methods try to handle event first
  if (m_ic != nullptr) {
    // XFilterEvent() may eat the event and generate a new KeyPress
    // event with a keycode of 0 because there isn't an actual key
    // associated with the keysym.  but the KeyRelease may pass
    // through XFilterEvent() and keep its keycode.  this means
    // there's a mismatch between KeyPress and KeyRelease keycodes.
    // since we use the keycode on the client to detect when a key
    // is released this won't do.  so we remember the keycode on
    // the most recent KeyPress (and clear it on a matching
    // KeyRelease) so we have a keycode for a synthesized KeyPress.
    if (xevent->type == KeyPress && xevent->xkey.keycode != 0) {
      m_lastKeycode = xevent->xkey.keycode;
    } else if (xevent->type == KeyRelease && xevent->xkey.keycode == m_lastKeycode) {
      m_lastKeycode = 0;
    }

    // now filter the event
    if (XFilterEvent(xevent, DefaultRootWindow(m_display))) {
      if (xevent->type == KeyPress) {
        // add filtered presses to the filtered list
        m_filtered.insert(m_lastKeycode);
      }
      return;
    }

    // discard matching key releases for key presses that were
    // filtered and remove them from our filtered list.
    else if (xevent->type == KeyRelease && m_filtered.contains(xevent->xkey.keycode)) {
      m_filtered.erase(xevent->xkey.keycode);
      return;
    }
  }

  // let screen saver have a go
  if (m_screensaver->handleXEvent(xevent)) {
    // screen saver handled it
    return;
  }

#if HAVE_XFIXES
  if (m_xfixes && xevent->type == m_xfixesEventBase + XFixesSelectionNotify) {
    const auto *sev = reinterpret_cast<XFixesSelectionNotifyEvent *>(xevent);
    if (m_clipboard[kClipboardClipboard] != nullptr &&
        sev->selection == m_clipboard[kClipboardClipboard]->getSelection()) {
      onClipboardOwnershipChanged(kClipboardClipboard);
    }
    return;
  }
#endif

#ifdef HAVE_XI2
  if (m_xi2detected) {
    // Process RawMotion / RawButtonPress (global middle-click for mouse locator)
    auto *cookie = &xevent->xcookie;
    if (XGetEventData(m_display, cookie) && cookie->type == GenericEvent && cookie->extension == xi_opcode) {
      if (cookie->evtype == XI_RawMotion) {
        // While controlling a secondary screen, querying the X pointer for
        // every raw event causes one synchronous X server round trip per mouse
        // sample. Use XI2's relative deltas instead; this also avoids the
        // query/warp feedback loop around the parked cursor.
        if (m_isPrimary && !m_isOnScreen && cookie->data != nullptr) {
          ++m_captureMotionCount;
          const auto *raw = static_cast<const XIRawEvent *>(cookie->data);
          const double *values = raw->valuators.values;
          double dx = 0.0;
          double dy = 0.0;
          if (values != nullptr && raw->valuators.mask_len > 0 && XIMaskIsSet(raw->valuators.mask, 0))
            dx = *values++;
          if (values != nullptr && raw->valuators.mask_len > 0 && XIMaskIsSet(raw->valuators.mask, 1))
            dy = *values;
          if (!std::isfinite(dx) || !std::isfinite(dy)) {
            LOG_WARN("ignoring non-finite XInput2 motion");
            XFreeEventData(m_display, cookie);
            return;
          }
          m_rawMotionRemainderX += std::clamp(dx, -16384.0, 16384.0);
          m_rawMotionRemainderY += std::clamp(dy, -16384.0, 16384.0);
          const auto pixelDx = static_cast<int32_t>(m_rawMotionRemainderX);
          const auto pixelDy = static_cast<int32_t>(m_rawMotionRemainderY);
          m_rawMotionRemainderX -= pixelDx;
          m_rawMotionRemainderY -= pixelDy;
          if (pixelDx != 0 || pixelDy != 0)
            sendEvent(EventTypes::PrimaryScreenMotionOnSecondary, MotionInfo::alloc(pixelDx, pixelDy));
          XFreeEventData(m_display, cookie);
          return;
        }
        // Get current pointer's position
        XMotionEvent xmotion;
        xmotion.type = MotionNotify;
        xmotion.send_event = False; // Raw motion
        xmotion.display = m_display;
        xmotion.window = m_window;
        /* xmotion's time, state and is_hint are not used */
        unsigned int msk;
        xmotion.same_screen = XQueryPointer(
            m_display, m_root, &xmotion.root, &xmotion.subwindow, &xmotion.x_root, &xmotion.y_root, &xmotion.x,
            &xmotion.y, &msk
        );
        onMouseMove(xmotion);
        XFreeEventData(m_display, cookie);
        return;
      }
      if (cookie->evtype == XI_RawButtonPress) {
        // Raw button events are delivered even when the cursor is over other apps
        // (Windows LL hook equivalent). Only show locator while on this screen.
        const auto *raw = static_cast<const XIRawEvent *>(cookie->data);
        if (raw != nullptr) {
          ButtonID button = kButtonNone;
          switch (raw->detail) {
          case 1:
            button = kButtonLeft;
            break;
          case 2:
            button = kButtonMiddle;
            break;
          case 3:
            button = kButtonRight;
            break;
          case 8:
            button = kButtonExtra0;
            break;
          case 9:
            button = kButtonExtra1;
            break;
          default:
            break;
          }
          if (button != kButtonNone) {
            const KeyModifierMask mask = m_keyState != nullptr ? m_keyState->getActiveModifiers() : 0;
            maybeShowMouseLocator(button, mask);
          }
        }
        XFreeEventData(m_display, cookie);
        return;
      }
      XFreeEventData(m_display, cookie);
    }
  }
#endif

  // handle the event ourself
  switch (xevent->type) {
  case CreateNotify:
    if (m_isPrimary && !m_xi2detected) {
      // select events on new window
      selectEvents(xevent->xcreatewindow.window);
    }
    break;

  case MappingNotify:
    refreshKeyboard(xevent);
    break;

  case LeaveNotify:
    if (!m_isPrimary) {
      // mouse moved out of hider window somehow.  hide the window.
      XUnmapWindow(m_display, m_window);
    }
    break;

  case SelectionClear: {
    // we just lost the selection.  that means someone else
    // grabbed the selection so this screen is now the
    // selection owner.  report that to the receiver.
    ClipboardID id = getClipboardID(xevent->xselectionclear.selection);
    if (id != kClipboardEnd) {
      // An old SelectionClear may still be queued after a newer peer update
      // reclaimed the selection. Do not invalidate that new local cache.
      if (XGetSelectionOwner(m_display, m_clipboard[id]->getSelection()) == m_window)
        return;
      m_clipboard[id]->lost(xevent->xselectionclear.time);
      onClipboardOwnershipChanged(id);
      return;
    }
  } break;

  case SelectionNotify:
    // notification of selection transferred.  we shouldn't
    // get this here because we handle them in the selection
    // retrieval methods.  we'll just delete the property
    // with the data (satisfying the usual ICCCM protocol).
    if (xevent->xselection.property != None) {
      XDeleteProperty(m_display, xevent->xselection.requestor, xevent->xselection.property);
    }
    break;

  case SelectionRequest: {
    const auto request = xevent->xselectionrequest;
    // somebody is asking for clipboard data
    ClipboardID id = getClipboardID(xevent->xselectionrequest.selection);
    if (id != kClipboardEnd) {
      // URI requests are metadata probes as well as pastes. The FUSE read
      // callback alone may request remote content; never do that here.
      m_clipboard[id]->addRequest(
          request.owner, request.requestor, request.target, request.time, request.property
      );
      return;
    }
  } break;

  case PropertyNotify:
    // property delete may be part of a selection conversion
    if (xevent->xproperty.state == PropertyDelete) {
      processClipboardRequest(xevent->xproperty.window, xevent->xproperty.time, xevent->xproperty.atom);
    }
    break;

  case DestroyNotify:
    // looks like one of the windows that requested a clipboard
    // transfer has gone bye-bye.
    destroyClipboardRequest(xevent->xdestroywindow.window);
    break;

  case KeyPress:
    if (m_isPrimary) {
      onKeyPress(xevent->xkey);
    }
    return;

  case KeyRelease:
    if (m_isPrimary) {
      onKeyRelease(xevent->xkey, isRepeat);
    }
    return;

  case ButtonPress:
    if (m_isPrimary) {
      onMousePress(xevent->xbutton);
    }
    return;

  case ButtonRelease:
    if (m_isPrimary) {
      onMouseRelease(xevent->xbutton);
    }
    return;

  case MotionNotify:
    if (m_isPrimary) {
      onMouseMove(xevent->xmotion);
    }
    return;

  case ConfigureNotify:
    if (!m_isPrimary && xevent->xconfigure.window == m_root) {
      setShape(xevent->xconfigure.width, xevent->xconfigure.height);
      sendEvent(EventTypes::ScreenShapeChanged);
    }
    return;

  default:
#if HAVE_XKB_EXTENSION
    if (m_xkb && xevent->type == m_xkbEventBase) {
      const auto *xkbEvent = reinterpret_cast<XkbEvent *>(xevent);
      switch (xkbEvent->any.xkb_type) {
      case XkbMapNotify:
        refreshKeyboard(xevent);
        return;

      case XkbStateNotify:
        LOG_INFO("group change: %d", xkbEvent->state.group);
        m_keyState->setActiveGroup(xkbEvent->state.group);
        return;

      default:
        return;
      }
    }
#endif

#if HAVE_X11_EXTENSIONS_XRANDR_H
    if (m_xrandr) {
      if (xevent->type == m_xrandrEventBase + RRScreenChangeNotify ||
          xevent->type == m_xrandrEventBase + RRNotify &&
              reinterpret_cast<XRRNotifyEvent *>(xevent)->subtype == RRNotify_CrtcChange) {
        LOG_INFO("either XRRScreenChangeNotifyEvent or RRNotify_CrtcChange received");

        // we're required to call back into XLib so XLib can update its internal
        // state
        XRRUpdateConfiguration(xevent);

        // requery/recalculate the screen shape
        saveShape();

        // we need to resize m_window, otherwise we'll get a weird problem where
        // moving off the server onto the client causes the pointer to warp to
        // the center of the server (so you can't move the pointer off the
        // server)
        if (m_isPrimary) {
          XMoveWindow(m_display, m_window, m_x, m_y);
          XResizeWindow(m_display, m_window, m_w, m_h);
        }

        sendEvent(EventTypes::ScreenShapeChanged);
      }
    }
#endif

    break;
  }
}

void XWindowsScreen::onKeyPress(XKeyEvent &xkey)
{
  if (m_isPrimary && !m_isOnScreen)
    ++m_captureKeyCount;
  LOG_VERBOSE("event: KeyPress code=%d, state=0x%04x", xkey.keycode, xkey.state);
  const KeyModifierMask mask = m_keyState->mapModifiersFromX(xkey.state);
  KeyID key = mapKeyFromX(&xkey);
  if (key != kKeyNone) {
    // check for ctrl+alt+del emulation
    if ((key == kKeyPause || key == kKeyBreak) &&
        (mask & (KeyModifierControl | KeyModifierAlt)) == (KeyModifierControl | KeyModifierAlt)) {
      // pretend it's ctrl+alt+del
      LOG_DEBUG("emulate ctrl+alt+del");
      key = kKeyDelete;
    }

    // get which button.  see call to XFilterEvent() in onEvent()
    // for more info.
    bool isFake = false;
    auto keycode = static_cast<KeyButton>(xkey.keycode);
    if (keycode == 0) {
      isFake = true;
      keycode = static_cast<KeyButton>(m_lastKeycode);
      if (keycode == 0) {
        // no keycode
        LOG_VERBOSE("event: KeyPress no keycode");
        return;
      }
    }

    // handle key
    maybeShowMouseLocatorForKey(key, mask);
    m_keyState->sendKeyEvent(getEventTarget(), true, false, key, mask, 1, keycode);

    // do fake release if this is a fake press
    if (isFake) {
      m_keyState->sendKeyEvent(getEventTarget(), false, false, key, mask, 1, keycode);
    }
  } else {
    LOG_VERBOSE("can't map keycode to key id");
  }
}

void XWindowsScreen::onKeyRelease(XKeyEvent &xkey, bool isRepeat)
{
  if (m_isPrimary && !m_isOnScreen)
    ++m_captureKeyCount;
  const KeyModifierMask mask = m_keyState->mapModifiersFromX(xkey.state);
  KeyID key = mapKeyFromX(&xkey);
  if (key != kKeyNone) {
    // check for ctrl+alt+del emulation
    if ((key == kKeyPause || key == kKeyBreak) &&
        (mask & (KeyModifierControl | KeyModifierAlt)) == (KeyModifierControl | KeyModifierAlt)) {
      // pretend it's ctrl+alt+del and ignore autorepeat
      LOG_DEBUG("emulate ctrl+alt+del");
      key = kKeyDelete;
      isRepeat = false;
    }

    auto keycode = static_cast<KeyButton>(xkey.keycode);
    if (!isRepeat) {
      // no press event follows so it's a plain release
      LOG_VERBOSE("event: KeyRelease code=%d, state=0x%04x", keycode, xkey.state);
      m_keyState->sendKeyEvent(getEventTarget(), false, false, key, mask, 1, keycode);
    } else {
      // found a press event following so it's a repeat.
      // we could attempt to count the already queued
      // repeats but we'll just send a repeat of 1.
      // note that we discard the press event.
      LOG_VERBOSE("event: repeat code=%d, state=0x%04x", keycode, xkey.state);
      m_keyState->sendKeyEvent(getEventTarget(), false, true, key, mask, 1, keycode);
    }
  }
}

bool XWindowsScreen::onHotKey(const XKeyEvent &xkey, bool isRepeat)
{
  // find the hot key id
  HotKeyToIDMap::const_iterator i = m_hotKeyToIDMap.find(HotKeyItem(xkey.keycode, xkey.state));
  if (i == m_hotKeyToIDMap.end()) {
    return false;
  }

  // find what kind of event
  EventTypes type;
  if (xkey.type == KeyPress) {
    type = EventTypes::PrimaryScreenHotkeyDown;
  } else if (xkey.type == KeyRelease) {
    type = EventTypes::PrimaryScreenHotkeyUp;
  } else {
    return false;
  }

  // generate event (ignore key repeats)
  if (!isRepeat) {
    m_events->addEvent(Event(type, getEventTarget(), HotKeyInfo::alloc(i->second)));
  }
  return true;
}

void XWindowsScreen::onMousePress(const XButtonEvent &xbutton)
{
  if (m_isPrimary && !m_isOnScreen)
    ++m_captureButtonCount;
  LOG_VERBOSE("event: ButtonPress button=%d", xbutton.button);
  ButtonID button = mapButtonFromX(&xbutton);
  KeyModifierMask mask = m_keyState->mapModifiersFromX(xbutton.state);
  if (button != kButtonNone) {
    maybeShowMouseLocator(button, mask);
    sendEvent(EventTypes::PrimaryScreenButtonDown, ButtonInfo::alloc(button, mask));
  }
}

void XWindowsScreen::maybeShowMouseLocator(ButtonID button, KeyModifierMask mask)
{
  if (m_isPrimary && !m_isOnScreen) {
    LOG_DEBUG("mouse locator: skip (primary cursor is on another screen)");
    return;
  }
  if (!Settings::value(Settings::Core::MouseLocator).toBool()) {
    LOG_DEBUG("mouse locator: skip (disabled in settings)");
    return;
  }
  if (!MouseLocatorTrigger::matchesButton(button, mask)) {
    return;
  }

  int32_t x = 0;
  int32_t y = 0;
  getCursorPos(x, y);
  m_mouseLocator.show(m_display, m_root, x, y, m_events);
}

void XWindowsScreen::maybeShowMouseLocatorForKey(KeyID key, KeyModifierMask mask)
{
  if (m_isPrimary && !m_isOnScreen) {
    return;
  }
  if (!Settings::value(Settings::Core::MouseLocator).toBool()) {
    return;
  }
  if (!MouseLocatorTrigger::matchesKey(key, mask)) {
    return;
  }

  int32_t x = 0;
  int32_t y = 0;
  getCursorPos(x, y);
  m_mouseLocator.show(m_display, m_root, x, y, m_events);
}

void XWindowsScreen::onMouseRelease(const XButtonEvent &xbutton)
{
  if (m_isPrimary && !m_isOnScreen)
    ++m_captureButtonCount;
  using enum EventTypes;
  LOG_VERBOSE("event: ButtonRelease button=%d", xbutton.button);
  ButtonID button = mapButtonFromX(&xbutton);
  KeyModifierMask mask = m_keyState->mapModifiersFromX(xbutton.state);
  if (button != kButtonNone) {
    sendEvent(PrimaryScreenButtonUp, ButtonInfo::alloc(button, mask));
  } else if (xbutton.button == 4) {
    // wheel forward (away from user)
    sendEvent(PrimaryScreenWheel, WheelInfo::alloc(0, s_scrollDelta));
  } else if (xbutton.button == 5) {
    // wheel backward (toward user)
    sendEvent(PrimaryScreenWheel, WheelInfo::alloc(0, -s_scrollDelta));
  } else if (xbutton.button == 6) {
    // wheel tilt left
    sendEvent(PrimaryScreenWheel, WheelInfo::alloc(-s_scrollDelta, 0));
  } else if (xbutton.button == 7) {
    // wheel tilt right
    sendEvent(PrimaryScreenWheel, WheelInfo::alloc(s_scrollDelta, 0));
  }
}

void XWindowsScreen::onMouseMove(const XMotionEvent &xmotion)
{
#ifdef HAVE_XI2
  // XI_RawMotion already supplied this movement while the primary is off
  // screen. Core MotionNotify would forward it a second time.
  if (m_isPrimary && m_xi2detected && !m_isOnScreen)
    return;
#endif
  if (m_isPrimary && !m_isOnScreen && !xmotion.send_event)
    ++m_captureMotionCount;
  LOG_VERBOSE("event: MotionNotify %d,%d", xmotion.x_root, xmotion.y_root);

  // compute motion delta (relative to the last known
  // mouse position)
  int32_t x = xmotion.x_root - m_xCursor;
  int32_t y = xmotion.y_root - m_yCursor;

  // save position to compute delta of next motion
  m_xCursor = xmotion.x_root;
  m_yCursor = xmotion.y_root;

  if (xmotion.send_event) {
    // we warped the mouse.  discard events until we find the matching
    // sent event (see warpCursorNoFlush).  Do not use blocking XMaskEvent —
    // that can freeze all input — but wait briefly so we still drain the
    // warp bracket; returning immediately left markers/motions in the queue
    // and broke switching / secondary cursor movement.
    XEvent xevent;
    int discarded = 0;
    Stopwatch timer;
    for (;;) {
      if (XCheckMaskEvent(m_display, PointerMotionMask, &xevent) != 0) {
        ++discarded;
        if (xevent.xany.send_event || discarded >= 64) {
          break;
        }
        continue;
      }
      if (discarded >= 64 || timer.getTime() >= 0.05) {
        break;
      }
      Arch::sleep(0.001);
    }
    if (discarded >= 64) {
      LOG_WARN("too many discarded warp motion events (%d)", discarded);
    }
  } else if (m_isOnScreen) {
    // motion on primary screen
    sendEvent(EventTypes::PrimaryScreenMotionOnPrimary, MotionInfo::alloc(m_xCursor, m_yCursor));
  } else {
    // Controlling another screen: warp back to the leave-edge park point.
    static const int32_t s_size = 32;
    if (xmotion.x_root - m_parkX < -s_size || xmotion.x_root - m_parkX > s_size ||
        xmotion.y_root - m_parkY < -s_size || xmotion.y_root - m_parkY > s_size) {
      warpCursorNoFlush(m_parkX, m_parkY);
    }

    // send event if mouse moved.  do this after warping
    // back to park in case the motion takes us onto
    // the primary screen.  if we sent the event first
    // in that case then the warp would happen after
    // warping to the primary screen's enter position,
    // effectively overriding it.
    if (x != 0 || y != 0) {
      sendEvent(EventTypes::PrimaryScreenMotionOnSecondary, MotionInfo::alloc(x, y));
    }
  }
}

Cursor XWindowsScreen::createBlankCursor() const
{
  // this seems just a bit more complicated than really necessary

  // get the closet cursor size to 1x1
  unsigned int w = 0;
  unsigned int h = 0;
  XQueryBestCursor(m_display, m_root, 1, 1, &w, &h);
  w = std::max(1u, w);
  h = std::max(1u, h);

  // make bitmap data for cursor of closet size.  since the cursor
  // is blank we can use the same bitmap for shape and mask:  all
  // zeros.
  const int size = ((w + 7) >> 3) * h;
  auto *data = new char[size];
  memset(data, 0, size);

  // make bitmap
  Pixmap bitmap = XCreateBitmapFromData(m_display, m_root, data, w, h);

  // need an arbitrary color for the cursor
  XColor color;
  color.pixel = 0;
  color.red = color.green = color.blue = 0;
  color.flags = DoRed | DoGreen | DoBlue;

  // make cursor from bitmap
  Cursor cursor = XCreatePixmapCursor(m_display, bitmap, bitmap, &color, &color, 0, 0);

  // don't need bitmap or the data anymore
  delete[] data;
  XFreePixmap(m_display, bitmap);

  return cursor;
}

ClipboardID XWindowsScreen::getClipboardID(Atom selection) const
{
  for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
    if (m_clipboard[id] != nullptr && m_clipboard[id]->getSelection() == selection) {
      return id;
    }
  }
  return kClipboardEnd;
}

void XWindowsScreen::processClipboardRequest(Window requestor, Time time, Atom property) const
{
  // check every clipboard until one returns success
  for (const auto &clipboard : m_clipboard) {
    if (clipboard != nullptr && clipboard->processRequest(requestor, time, property)) {
      break;
    }
  }
}

void XWindowsScreen::destroyClipboardRequest(Window requestor) const
{
  // check every clipboard until one returns success
  for (const auto &clipboard : m_clipboard) {
    if (clipboard != nullptr && clipboard->destroyRequest(requestor)) {
      break;
    }
  }
}

void XWindowsScreen::onError()
{
  // prevent further access to the X display
  m_events->adoptBuffer(nullptr);
  m_screensaver->destroy();
  m_screensaver = nullptr;
  m_display = nullptr;

  // notify of failure
  sendEvent(EventTypes::ScreenError, nullptr);

  // FIXME -- should ensure that we ignore operations that involve
  // m_display from now on.  however, Xlib will simply exit the
  // application in response to the X I/O error so there's no
  // point in trying to really handle the error.  if we did want
  // to handle the error, it'd probably be easiest to delegate to
  // one of two objects.  one object would take the implementation
  // from this class.  the other object would be stub methods that
  // don't use X11.  on error, we'd switch to the latter.
}

int XWindowsScreen::ioErrorHandler(Display *)
{
  // the display has disconnected, probably because X is shutting
  // down.  X forces us to exit at this point which is annoying.
  // we'll pretend as if we won't exit so we try to make sure we
  // don't access the display anymore.
  LOG_CRIT("x display has unexpectedly disconnected");
  s_screen->onError();
  return 0;
}

void XWindowsScreen::selectEvents(Window w) const
{
  // ignore errors while we adjust event masks.  windows could be
  // destroyed at any time after the XQueryTree() in doSelectEvents()
  // so we must ignore BadWindow errors.
  XWindowsUtil::ErrorLock lock(m_display);

  // adjust event masks
  doSelectEvents(w);
}

void XWindowsScreen::doSelectEvents(Window w) const
{
  // we want to track the mouse everywhere on the display.  to achieve
  // that we select PointerMotionMask on every window.  we also select
  // SubstructureNotifyMask in order to get CreateNotify events so we
  // select events on new windows too.

  // we don't want to adjust our grab window
  if (w == m_window) {
    return;
  }

  // X11 has a design flaw. If *no* client selected PointerMotionMask for
  // a window, motion events will be delivered to that window's parent.
  // If *any* client, not necessarily the owner, selects PointerMotionMask
  // on such a window, X will stop propagating motion events to its
  // parent. This breaks applications that rely on event propagation
  // behavior.
  //
  // Avoid selecting PointerMotionMask unless some other client selected
  // it already.
  long mask = SubstructureNotifyMask;
  XWindowAttributes attr;
  XGetWindowAttributes(m_display, w, &attr);
  if ((attr.all_event_masks & PointerMotionMask) == PointerMotionMask) {
    mask |= PointerMotionMask;
  }

  // select events of interest.  do this before querying the tree so
  // we'll get notifications of children created after the XQueryTree()
  // so we won't miss them.
  XSelectInput(m_display, w, mask);

  // recurse on child windows
  Window rw;
  Window pw;
  Window *cw;
  unsigned int nc;
  if (XQueryTree(m_display, w, &rw, &pw, &cw, &nc)) {
    for (unsigned int i = 0; i < nc; ++i) {
      doSelectEvents(cw[i]);
    }
    XFree(cw);
  }
}

KeyID XWindowsScreen::mapKeyFromX(XKeyEvent *event) const
{
  // convert to a keysym
  KeySym keysym;
  if (event->type == KeyPress && m_ic != nullptr) {
    // do multibyte lookup.  can only call XmbLookupString with a
    // key press event and a valid XIC so we checked those above.
    char scratch[32];
    auto n = static_cast<int>(std::size(scratch));
    char *buffer = scratch;
    int status;
    n = XmbLookupString(m_ic, event, buffer, n, &keysym, &status);
    if (status == XBufferOverflow) {
      // not enough space.  grow buffer and try again.
      buffer = new char[n];
      n = XmbLookupString(m_ic, event, buffer, n, &keysym, &status);
      delete[] buffer;
    }

    // see what we got.  since we don't care about the string
    // we'll just look for a keysym.
    switch (status) {
    default:
    case XLookupNone:
    case XLookupChars:
      keysym = 0;
      break;

    case XLookupKeySym:
    case XLookupBoth:
      break;
    }
  } else {
    // plain old lookup
    char dummy[1];
    XLookupString(event, dummy, 0, &keysym, nullptr);
  }

  LOG_VERBOSE("mapped code=%d to keysym=0x%04x", event->keycode, keysym);

  // convert key
  KeyID result = XDGKeyUtil::mapKeySymToKeyID(keysym);
  LOG_VERBOSE("mapped keysym=0x%04x to keyID=%d", keysym, result);
  return result;
}

ButtonID XWindowsScreen::mapButtonFromX(const XButtonEvent *event) const
{
  switch (unsigned int button = event->button; button) {
  case 1:
  case 2:
  case 3:
  case 6:
  case 7:
    return static_cast<ButtonID>(button); // Handle Left, Middle and Right buttons
  case 8:
    return kButtonExtra0; // Mouse 4
  case 9:
    return kButtonExtra1; // Mouse 5
  default:
    return kButtonNone;
  }
}

unsigned int XWindowsScreen::mapButtonToX(ButtonID id) const
{
  switch (id) {
  case kButtonLeft:
  case kButtonRight:
  case kButtonMiddle:
    return static_cast<uint>(id);
  case kX11ScrollWheelUp:
    return 4;
  case kX11ScrollWheelDown:
    return 5;
  case kX11ScrollWheelLeft:
    return 6;
  case kX11ScrollWheelRight:
    return 7;
  case kButtonExtra0:
    return 8;
  case kButtonExtra1:
    return 9;
  default:
    return 0;
  }
}

void XWindowsScreen::warpCursorNoFlush(int32_t x, int32_t y)
{
  assert(m_window != None);

  // send an event that we can recognize before the mouse warp
  XEvent eventBefore;
  eventBefore.type = MotionNotify;
  eventBefore.xmotion.display = m_display;
  eventBefore.xmotion.window = m_window;
  eventBefore.xmotion.root = m_root;
  eventBefore.xmotion.subwindow = m_window;
  eventBefore.xmotion.time = CurrentTime;
  eventBefore.xmotion.x = x;
  eventBefore.xmotion.y = y;
  eventBefore.xmotion.x_root = x;
  eventBefore.xmotion.y_root = y;
  eventBefore.xmotion.state = 0;
  eventBefore.xmotion.is_hint = NotifyNormal;
  eventBefore.xmotion.same_screen = True;
  XEvent eventAfter = eventBefore;
  XSendEvent(m_display, m_window, False, 0, &eventBefore);

  // warp mouse
  XWarpPointer(m_display, None, m_root, 0, 0, 0, 0, x, y);

  // send an event that we can recognize after the mouse warp
  XSendEvent(m_display, m_window, False, 0, &eventAfter);
  XSync(m_display, False);

  LOG_VERBOSE("warped to %d,%d", x, y);
}

void XWindowsScreen::updateButtons()
{
  // query the button mapping
  uint32_t numButtons = XGetPointerMapping(m_display, nullptr, 0);
  auto *tmpButtons = new unsigned char[numButtons];
  XGetPointerMapping(m_display, tmpButtons, numButtons);

  // find the largest logical button id
  unsigned char maxButton = 0;
  for (uint32_t i = 0; i < numButtons; ++i) {
    if (tmpButtons[i] > maxButton) {
      maxButton = tmpButtons[i];
    }
  }

  // allocate button array
  m_buttons.resize(std::max<size_t>(maxButton, numButtons));

  // fill in button array values.  m_buttons[i] is the physical
  // button number for logical button i+1.
  for (uint32_t i = 0; i < numButtons; ++i) {
    m_buttons[i] = 0;
  }
  for (uint32_t i = 0; i < numButtons; ++i) {
    if (tmpButtons[i] > 0) {
      m_buttons[tmpButtons[i] - 1] = i + 1;
    }
  }

  // clean up
  delete[] tmpButtons;
}

bool XWindowsScreen::grabMouseAndKeyboard()
{
  unsigned int event_mask = ButtonPressMask | ButtonReleaseMask | EnterWindowMask | LeaveWindowMask | PointerMotionMask;

  // grab the mouse and keyboard.  keep trying until we get them.
  // if we can't grab one after grabbing the other then ungrab
  // and wait before retrying.  give up after s_timeout seconds.
  static const double s_timeout = 1.0;
  int result;
  Stopwatch timer;
  do {
    // keyboard first
    do {
      result = XGrabKeyboard(m_display, m_window, True, GrabModeAsync, GrabModeAsync, CurrentTime);
      assert(result != GrabNotViewable);
      if (result != GrabSuccess) {
        LOG_VERBOSE("waiting to grab keyboard");
        Arch::sleep(0.05);
        if (timer.getTime() >= s_timeout) {
          LOG_VERBOSE("grab keyboard timed out");
          m_inputGrabbed = false;
          return false;
        }
      }
    } while (result != GrabSuccess);
    LOG_VERBOSE("grabbed keyboard");

    // now the mouse --- use event_mask to get EnterNotify, LeaveNotify events
    result =
        XGrabPointer(m_display, m_window, False, event_mask, GrabModeAsync, GrabModeAsync, m_window, None, CurrentTime);
    assert(result != GrabNotViewable);
    if (result != GrabSuccess) {
      // back off to avoid grab deadlock
      XUngrabKeyboard(m_display, CurrentTime);
      XFlush(m_display);
      LOG_VERBOSE("ungrabbed keyboard, waiting to grab pointer");
      Arch::sleep(0.05);
      if (timer.getTime() >= s_timeout) {
        LOG_VERBOSE("grab pointer timed out");
        m_inputGrabbed = false;
        return false;
      }
    }
  } while (result != GrabSuccess);

  LOG_VERBOSE("grabbed pointer and keyboard");
  m_inputGrabbed = true;
  return true;
}

void XWindowsScreen::releaseInputGrab()
{
  if (m_display == nullptr) {
    m_inputGrabbed = false;
    return;
  }
  // Always call ungrab — X allows it even if we are not the grabber.
  XUngrabPointer(m_display, CurrentTime);
  XUngrabKeyboard(m_display, CurrentTime);
  XUnmapWindow(m_display, m_window);
  XFlush(m_display);
  m_inputGrabbed = false;
  if (m_watchdog)
    m_watchdog->disarm();
}

void XWindowsScreen::refreshKeyboard(XEvent *event)
{
  if (XPending(m_display) > 0) {
    XEvent tmpEvent;
    XPeekEvent(m_display, &tmpEvent);
    if (tmpEvent.type == MappingNotify) {
      // discard this event since another follows.
      // we tend to get a bunch of these in a row.
      return;
    }
  }

  // a later key up after the refresh doesn't properly release modifiers
  if (!m_isPrimary) {
    m_keyState->fakeAllKeysUp();
  }

  // keyboard mapping changed
#if HAVE_XKB_EXTENSION
  if (m_xkb && event->type == m_xkbEventBase) {
    XkbRefreshKeyboardMapping((XkbMapNotifyEvent *)event);
  } else
#else
  {
    XRefreshKeyboardMapping(&event->xmapping);
  }
#endif
    m_keyState->updateKeyMap();
  m_keyState->updateKeyState();
}

//
// XWindowsScreen::HotKeyItem
//

XWindowsScreen::HotKeyItem::HotKeyItem(int keycode, unsigned int mask) : m_keycode(keycode), m_mask(mask)
{
  // do nothing
}

bool XWindowsScreen::HotKeyItem::operator<(const HotKeyItem &x) const
{
  return (m_keycode < x.m_keycode || (m_keycode == x.m_keycode && m_mask < x.m_mask));
}

bool XWindowsScreen::detectXI2()
{
  int event;
  int error;
  return XQueryExtension(m_display, "XInputExtension", &xi_opcode, &event, &error);
}

#ifdef HAVE_XI2
void XWindowsScreen::selectXIRawMotion()
{
  XIEventMask mask;

  // XI_RawButtonPress may require a longer mask than XI_RawMotion alone.
  mask.mask_len = XIMaskLen(XI_RawButtonPress);
  if (mask.mask_len < XIMaskLen(XI_RawMotion)) {
    mask.mask_len = XIMaskLen(XI_RawMotion);
  }
  if (mask.mask_len < XIMaskLen(XI_RawKeyRelease)) {
    mask.mask_len = XIMaskLen(XI_RawKeyRelease);
  }
  mask.mask = (unsigned char *)calloc(mask.mask_len, sizeof(char));
  mask.deviceid = XIAllMasterDevices;
  memset(mask.mask, 0, mask.mask_len);
  XISetMask(mask.mask, XI_RawKeyRelease);
  XISetMask(mask.mask, XI_RawMotion);
  XISetMask(mask.mask, XI_RawButtonPress);
  XISelectEvents(m_display, DefaultRootWindow(m_display), &mask, 1);
  free(mask.mask);
}
#endif
