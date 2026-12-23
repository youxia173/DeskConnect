// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QLockFile>
#include <QString>
#include <memory>

namespace deskflow {

// A lease is created only by the receiver, never from remote file names.
// Ownership passes from the receive session to the native paste consumer.
class ClipboardCache final
{
public:
  static QString root();
  static std::shared_ptr<ClipboardCache> acquire(const QString &directory);
  static void sweepOnce();
  ~ClipboardCache();

private:
  explicit ClipboardCache(const QString &directory);
  QString m_directory;
  std::shared_ptr<QLockFile> m_lock;
};
} // namespace deskflow
