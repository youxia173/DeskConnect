// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QNetworkInterface>

namespace deskflow {

inline bool screenSubnetContains(const QNetworkAddressEntry &entry, const QHostAddress &local, const QHostAddress &peer)
{
  const int prefix = entry.prefixLength();
  if (entry.ip() != local || prefix <= 0 || prefix >= 32 || !peer.isInSubnet(local, prefix))
    return false;
  if (prefix == 31)
    return true; // Both endpoints are usable on a /31.
  const quint32 mask = 0xffffffffu >> prefix;
  const quint32 host = peer.toIPv4Address() & mask;
  return host != 0 && host != mask;
}

// Only for screen sessions pinned to an authenticated keyboard/mouse connection.
inline bool screenRouteAllowed(const QHostAddress &local, const QHostAddress &peer)
{
  const auto unicast = [](const QHostAddress &ip) {
    const auto first = ip.toIPv4Address() >> 24;
    return ip.protocol() == QAbstractSocket::IPv4Protocol && first > 0 && first < 224 && !ip.isLoopback();
  };
  if (!unicast(local) || !unicast(peer))
    return false;
  if (local.isPrivateUse() || peer.isPrivateUse())
    return local.isPrivateUse() && peer.isPrivateUse();
  if (local.isLinkLocal() || peer.isLinkLocal())
    return local.isLinkLocal() && peer.isLinkLocal();

  // Some LANs use non-RFC1918 space. Only trust the prefix on the actual local
  // endpoint, never a default route or a prefix belonging to a different NIC.
  for (const auto &nic : QNetworkInterface::allInterfaces()) {
    const auto flags = nic.flags();
    if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
        flags.testFlag(QNetworkInterface::IsLoopBack) || flags.testFlag(QNetworkInterface::IsPointToPoint))
      continue;
    for (const auto &entry : nic.addressEntries())
      if (screenSubnetContains(entry, local, peer))
        return true;
  }
  return false;
}

} // namespace deskflow
