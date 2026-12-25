/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/KeyMap.h"
#include "deskflow/PlatformScreen.h"
#include "platform/XDGPowerManager.h"
#include "platform/XWindowsConfig.h"
#include "platform/XWindowsMouseLocator.h"

#include <functional>
#include <memory>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include <QElapsedTimer>
#include <QString>

#include <X11/Xlib.h>

class XClipboardReader;
class XInputWatchdog;
class XWindowsClipboard;
class XWindowsClipboardFiles;
class XWindowsKeyState;
class XWindowsScreenSaver;
class EventQueueTimer;

//! Implementation of IPlatformScreen for X11
class XWindowsScreen : public PlatformScreen
{
public:
  //! Initialize the display and monitor capture on the primary screen.
  //! @param[in] displayName X display, or null for the default.
  //! @param[in] isPrimary Whether this computer supplies physical input.
  //! @param[in] events Input event loop, which must outlive this screen.
  XWindowsScreen(const char *displayName, bool isPrimary, IEventQueue *events);
  //! Release any remaining grab before tearing down X11 and the monitor.
  ~XWindowsScreen() override;

  //! @name manipulators
  //@{

  //@}

  // IScreen overrides
  void *getEventTarget() const final;
  //! Copy our own clipboard or a completed external snapshot without waiting for its owner.
  //! @param[in] id Clipboard or primary selection.
  //! @param[out] clipboard Destination for the available formats.
  //! @return False while the external selection is pending or invalid.
  bool getClipboard(ClipboardID id, IClipboard *clipboard) const override;
  void getShape(int32_t &x, int32_t &y, int32_t &width, int32_t &height) const override;
  void getCursorPos(int32_t &x, int32_t &y) const override;

  // IPrimaryScreen overrides
  void reconfigure(uint32_t activeSides) override;
  uint32_t activeSides() override;
  //! Move the cursor with bounded removal of stale motion events.
  //! @param[in] x Root window X coordinate in pixels.
  //! @param[in] y Root window Y coordinate in pixels.
  void warpCursor(int32_t x, int32_t y) override;
  uint32_t registerHotKey(KeyID key, KeyModifierMask mask) override;
  void unregisterHotKey(uint32_t id) override;
  void fakeInputBegin() override;
  void fakeInputEnd() override;
  int32_t getJumpZoneSize() const override;
  bool isAnyMouseButtonDown(uint32_t &buttonID) const override;
  void getCursorCenter(int32_t &x, int32_t &y) const override;

  // ISecondaryScreen overrides
  void fakeKeyDown(KeyID id, KeyModifierMask mask, KeyButton button, const std::string &lang) override;
  void fakeMouseButton(ButtonID id, bool press) override;
  void fakeMouseMove(int32_t x, int32_t y) override;
  void fakeMouseRelativeMove(int32_t dx, int32_t dy) const override;
  void fakeMouseWheel(ScrollDelta delta) const override;

  // IPlatformScreen overrides
  void enable() override;
  //! Release local grabs before resetting the input method.
  void disable() override;
  //! Restore local input and disarm the watchdog before synchronous queries.
  void enter() override;
  //! @return True when capture is ready. Failure restores local input.
  bool canLeave() override;
  //! Park the cursor and focus the capture window under watchdog protection.
  void leave() override;
  //! Invalidate pending reads before publishing a remote copy.
  //! @param[in] id Selection to own.
  //! @param[in] clipboard Data, or null to request ownership without data.
  //! @return True on success, including a preserved delayed file offer.
  bool setClipboard(ClipboardID id, const IClipboard *clipboard) override;
  void prepareDelayedFilePaste(deskflow::PastePull pullFiles,
      std::function<std::vector<deskflow::FileOffer>()> listFiles) override;
  void clearDelayedFilePaste() override;
  bool hasClipboardBitmap(bool ownedOnly) const override;
  void checkClipboards() override;
  //! Schedule an external read without delaying input dispatch.
  void pollExternalClipboard();
  //! Deliver completed snapshots and advance pending reads on the event thread.
  void serviceClipboardReads();
  //! Start the selection monitor and the nonblocking completion timer.
  void startClipboardMonitor();
  //! Stop timers and join any outstanding selection reads.
  void stopClipboardMonitor();
  //! Invalidate old snapshots on a new ownership event.
  //! @param[in] id Changed selection.
  void onClipboardOwnershipChanged(ClipboardID id);
  void openScreensaver(bool notify) override;
  void closeScreensaver() override;
  void screensaver(bool activate) override;
  void resetOptions() override;
  void setOptions(const OptionsList &options) override;
  void setSequenceNumber(uint32_t) override;
  bool isPrimary() const override;
  std::string getSecureInputApp() const override;

protected:
  // IPlatformScreen overrides
  void handleSystemEvent(const Event &event) override;
  void updateButtons() override;
  IKeyState *getKeyState() const override;

private:
  // event sending
  void sendEvent(EventTypes, void * = nullptr);
  void sendClipboardEvent(EventTypes, ClipboardID);

  // create the transparent cursor
  Cursor createBlankCursor() const;

  // determine the clipboard from the X selection.  returns
  // kClipboardEnd if no such clipboard.
  ClipboardID getClipboardID(Atom selection) const;

  // continue processing a selection request
  void processClipboardRequest(Window window, Time time, Atom property) const;

  // materialize remote file paths into the local clipboard (X11 delayed paste)

  // terminate a selection request
  void destroyClipboardRequest(Window window) const;

  // X I/O error handler
  void onError();
  static int ioErrorHandler(Display *);

  class KeyEventFilter
  {
  public:
    int m_event;
    Window m_window;
    Time m_time;
    KeyCode m_keycode;
  };

  Display *openDisplay(const char *displayName);
  void saveShape();
  void setShape(int32_t width, int32_t height);
  Window openWindow() const;
  void openIM();

  bool grabMouseAndKeyboard();
  //! Release both grabs and hide the input window before stopping the watchdog.
  void releaseInputGrab();
  void onKeyPress(XKeyEvent &);
  void onKeyRelease(XKeyEvent &, bool isRepeat);
  bool onHotKey(const XKeyEvent &, bool isRepeat);
  void onMousePress(const XButtonEvent &);
  void onMouseRelease(const XButtonEvent &);
  void onMouseMove(const XMotionEvent &);
  void maybeShowMouseLocator(ButtonID button, KeyModifierMask mask);
  void maybeShowMouseLocatorForKey(KeyID key, KeyModifierMask mask);

  bool detectXI2();
#ifdef HAVE_XI2
  void selectXIRawMotion();
#endif
  void selectEvents(Window) const;
  void doSelectEvents(Window) const;

  KeyID mapKeyFromX(XKeyEvent *) const;
  ButtonID mapButtonFromX(const XButtonEvent *) const;
  unsigned int mapButtonToX(ButtonID id) const;

  void warpCursorNoFlush(int32_t x, int32_t y);

  void refreshKeyboard(XEvent *);

  static Bool findKeyEvent(Display *, XEvent *xevent, XPointer arg);

private:
  struct HotKeyItem
  {
  public:
    HotKeyItem(int, unsigned int);

    bool operator<(const HotKeyItem &) const;

  private:
    int m_keycode;
    unsigned int m_mask;
  };
  using FilteredKeycodes = std::set<bool>;
  using HotKeyList = std::vector<std::pair<int, unsigned int>>;
  using HotKeyMap = std::map<uint32_t, HotKeyList>;
  using HotKeyIDList = std::vector<uint32_t>;
  using HotKeyToIDMap = std::map<HotKeyItem, uint32_t>;

  // true if screen is being used as a primary screen, false otherwise
  bool m_isPrimary;

  Display *m_display = nullptr;
  Window m_root = None;
  Window m_window = None;

  // true if mouse has entered the screen
  bool m_isOnScreen;

  // true while XGrabPointer/XGrabKeyboard are held (primary off-screen)
  bool m_inputGrabbed = false;
  std::unique_ptr<XInputWatchdog> m_watchdog;
  EventQueueTimer *m_watchdogTimer = nullptr;
  QElapsedTimer m_captureLogTimer;

  uint32_t m_activeSides = 0;
  // screen shape stuff
  int32_t m_x = 0;
  int32_t m_y = 0;
  int32_t m_w = 0;
  int32_t m_h = 0;
  int32_t m_xCenter = 0;
  int32_t m_yCenter = 0;
  //! Cursor park while this primary controls another screen (leave-edge, not center).
  int32_t m_parkX = 0;
  int32_t m_parkY = 0;

  // last mouse position
  int32_t m_xCursor = 0;
  int32_t m_yCursor = 0;
  double m_rawMotionRemainderX = 0.0;
  double m_rawMotionRemainderY = 0.0;
  uint32_t m_captureMotionCount = 0;
  uint32_t m_captureButtonCount = 0;
  uint32_t m_captureKeyCount = 0;

  // keyboard stuff
  XWindowsKeyState *m_keyState = nullptr;

  // hot key stuff
  HotKeyMap m_hotKeys;
  HotKeyIDList m_oldHotKeyIDs;
  HotKeyToIDMap m_hotKeyToIDMap;

  // input focus stuff
  Window m_lastFocus = None;
  int m_lastFocusRevert = RevertToNone;

  // input method stuff
  XIM m_im = nullptr;
  XIC m_ic = nullptr;
  KeyCode m_lastKeycode = 0;
  FilteredKeycodes m_filtered;

  // clipboards
  XWindowsClipboard *m_clipboard[kClipboardEnd];
  uint32_t m_sequenceNumber = 0;
  bool m_hasDelayedFilePaste = false;
  std::string m_lastClipboardFiles;
  std::string m_receivedFileClipboardFiles;
  std::unique_ptr<XWindowsClipboardFiles> m_virtualClipboardFiles;

  // screen saver stuff
  XWindowsScreenSaver *m_screensaver = nullptr;
  bool m_screensaverNotify = false;

  // logical to physical button mapping.  m_buttons[i] gives the
  // physical button for logical button i+1.
  std::vector<unsigned char> m_buttons;

  // true if global auto-repeat was enabled before we turned it off
  bool m_autoRepeat;

  // stuff to workaround xtest being xinerama unaware.  attempting
  // to fake a mouse motion under xinerama may behave strangely,
  // especially if screen 0 is not at 0,0 or if faking a motion on
  // a screen other than screen 0.
  bool m_xtestIsXineramaUnaware = true;
  bool m_xinerama;

  // stuff to work around lost focus issues on certain systems
  // (ie: a MythTV front-end).
  bool m_preserveFocus = false;

  // XKB extension stuff
  bool m_xkb = false;
  int m_xkbEventBase;

  bool m_xi2detected = false;

  // XRandR extension stuff
  bool m_xrandr = false;
  int m_xrandrEventBase;

#if HAVE_XFIXES
  bool m_xfixes = false;
  int m_xfixesEventBase = 0;
#endif

  // Detect Linux clipboard changes even when we never owned CLIPBOARD
  // (SelectionClear alone is insufficient under clipboard managers).
  EventQueueTimer *m_clipboardPollTimer = nullptr;
  std::string m_lastClipboardMarshall[kClipboardEnd];
  std::unique_ptr<XClipboardReader> m_readers[kClipboardEnd];
  EventQueueTimer *m_clipboardServiceTimer = nullptr;
  QElapsedTimer m_clipboardDiagnosticTimer;

  IEventQueue *m_events = nullptr;
  deskflow::KeyMap m_keyMap;
  XWindowsMouseLocator m_mouseLocator;

  // pointer to (singleton) screen.  this is only needed by
  // ioErrorHandler().
  static XWindowsScreen *s_screen;
  [[no_unique_address]] XDGPowerManager m_powerManager;
};
