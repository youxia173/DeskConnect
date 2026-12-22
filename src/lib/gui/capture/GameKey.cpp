// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
// Standalone Win32 helper. It only notifies the GUI about its capture shortcut.
// No screenshot, clipboard, networking or file handling runs at elevated integrity.
#include "GameKey.h"
#include <cstdlib>

namespace {
HWND receiver = nullptr;
HANDLE sessionId = nullptr;
unsigned held = 0;

unsigned modifiers()
{
  unsigned mods = 0;
  if (GetAsyncKeyState(VK_CONTROL) & 0x8000)
    mods |= MOD_CONTROL;
  if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
    mods |= MOD_SHIFT;
  if (GetAsyncKeyState(VK_MENU) & 0x8000)
    mods |= MOD_ALT;
  if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000)
    mods |= MOD_WIN;
  return mods;
}
LRESULT CALLBACK captureKey(int code, WPARAM event, LPARAM data)
{
  if (code == HC_ACTION) {
    const auto &key = *reinterpret_cast<const KBDLLHOOKSTRUCT *>(data);
    if (!(key.flags & LLKHF_INJECTED)) {
      if (held && key.vkCode == held) {
        if (event == WM_KEYUP || event == WM_SYSKEYUP)
          held = 0;
        return 1;
      }
      if ((event == WM_KEYDOWN || event == WM_SYSKEYDOWN) && GetPropW(receiver, gameKey::session) == sessionId) {
        const auto chord = reinterpret_cast<ULONG_PTR>(GetPropW(receiver, gameKey::binding));
        if (key.vkCode == LOWORD(chord) && gameKey::valid(key.vkCode, HIWORD(chord)) && modifiers() == HIWORD(chord)) {
          if (PostMessageW(receiver, gameKey::pressed, reinterpret_cast<WPARAM>(sessionId), 0)) {
            held = key.vkCode;
            return 1;
          }
        }
      }
    }
  }
  return CallNextHookEx(nullptr, code, event, data);
}
} // namespace
int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR args, int)
{
  char *next = nullptr;
  receiver = reinterpret_cast<HWND>(std::strtoull(args, &next, 10));
  sessionId = reinterpret_cast<HANDLE>(std::strtoull(next, nullptr, 10));
  if (!receiver || !sessionId || GetPropW(receiver, gameKey::session) != sessionId)
    return 1;
  const auto hook = SetWindowsHookExW(WH_KEYBOARD_LL, captureKey, instance, 0);
  if (!hook)
    return 2;
  const auto timer = SetTimer(nullptr, 0, 250, nullptr);
  if (!timer || !PostMessageW(receiver, gameKey::ready, reinterpret_cast<WPARAM>(sessionId), 0)) {
    UnhookWindowsHookEx(hook);
    return 3;
  }
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_TIMER && GetPropW(receiver, gameKey::session) != sessionId)
      break;
    DispatchMessageW(&msg);
  }
  KillTimer(nullptr, timer);
  UnhookWindowsHookEx(hook);
  return 0;
}
