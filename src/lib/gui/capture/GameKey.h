// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <windows.h>

namespace gameKey {
inline constexpr wchar_t binding[] = L"DeskConnect.Screenshot.Binding";
inline constexpr wchar_t session[] = L"DeskConnect.Screenshot.Session";
inline constexpr UINT pressed = WM_APP + 0x36a;
inline constexpr UINT ready = WM_APP + 0x36b;

inline bool valid(unsigned key, unsigned mods)
{
  if (mods & ~(MOD_CONTROL | MOD_SHIFT | MOD_ALT | MOD_WIN))
    return false;
  if (key == VK_SNAPSHOT || (key >= VK_F1 && key <= VK_F24))
    return true;
  return (mods & (MOD_CONTROL | MOD_ALT | MOD_WIN)) && ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9'));
}
} // namespace gameKey
