// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "deskflow/KeyTypes.h"
#include <QStringList>
#include <atomic>

namespace gameMouse {
// PortableText from Qt GUI. The core runs without QtGui; use Deskflow key IDs.
inline unsigned encode(KeyID id, KeyModifierMask mask)
{
  if (id >= 'a' && id <= 'z')
    id -= 'a' - 'A';
  if (id > 0xffff)
    return 0;
  return id | ((mask & (KeyModifierShift | KeyModifierControl | KeyModifierAlt | KeyModifierMeta |
                         KeyModifierSuper | KeyModifierAltGr)) << 16);
}

inline unsigned parse(const QString &sequence)
{
  auto parts = sequence.split('+');
  const auto key = parts.takeLast();
  unsigned mask = 0;
  for (const auto &part : parts) {
    if (part == "Ctrl")
      mask |= KeyModifierControl;
    else if (part == "Shift")
      mask |= KeyModifierShift;
    else if (part == "Alt")
      mask |= KeyModifierAlt;
    else
      return 0;
  }
  if (key.startsWith('F')) {
    const int number = key.mid(1).toInt();
    if (number >= 1 && number <= 12)
      return encode(kKeyF1 + number - 1, mask);
  }
  if (key.size() == 1 && (mask & (KeyModifierControl | KeyModifierAlt)) &&
      ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9')))
    return encode(key[0].unicode(), mask);
  return 0;
}

// IPC runs on the Qt thread. The server reads only an atomic chord on key-down.
inline std::atomic_uint shortcut{0};
} // namespace gameMouse
