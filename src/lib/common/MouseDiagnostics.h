// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <atomic>

// Aggregate movement only. Input dispatch and the Windows desktop run on
// different threads. Never retain coordinates, window titles or key data here.
namespace mouseDiagnostics {
inline std::atomic_uint relativeReceived{0}, relativeAccepted{0};
inline std::atomic_llong relativeX{0}, relativeY{0};
inline std::atomic_uint received{0};
inline std::atomic_uint ignored{0};
inline std::atomic_uint dispatched{0};
inline std::atomic_uint accepted{0};
inline std::atomic_uint rejected{0};
inline std::atomic_uint localMoves{0}, edgeHits{0}, remoteMoves{0}, dropped{0}, sent{0};
inline std::atomic<const char *> direction{"none"}, decision{"none"};
} // namespace mouseDiagnostics
