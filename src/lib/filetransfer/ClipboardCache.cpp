// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "filetransfer/ClipboardCache.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThreadPool>
#include <QDebug>

namespace deskflow {
namespace {
bool link(const QFileInfo &info)
{
  return info.isSymbolicLink() || info.isJunction();
}

bool ownedDirectory(const QString &path)
{
  static const QRegularExpression pattern(QStringLiteral("^DeskConnect-[A-Za-z0-9]{6}$"));
  const QFileInfo info(path);
  const auto root = ClipboardCache::root();
  return !root.isEmpty() && info.absolutePath() == root && info.isDir() && !link(info) &&
         pattern.match(info.fileName()).hasMatch();
}

void removeCache(const QString &path)
{
  if (!ownedDirectory(path)) return;
  // Never follow a replaced subdirectory or a Windows directory junction.
  QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    it.next();
    if (link(it.fileInfo())) return;
  }
  if (!QDir(path).removeRecursively())
    qWarning("clipboard files: cache still busy, deferred cleanup");
}
} // namespace

QString ClipboardCache::root()
{
  const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (base.isEmpty()) return {};
  const auto parent = QDir(base).absoluteFilePath("clipboard-files");
  const auto root = QDir(parent).absoluteFilePath("staging-v1");
  if (link(QFileInfo(parent)) || link(QFileInfo(root))) return {};
  return root;
}

ClipboardCache::ClipboardCache(const QString &directory)
    : m_directory(directory), m_lock(std::make_shared<QLockFile>(directory + ".lock"))
{
  // A long copy in another core instance must never time out its lock.
  m_lock->setStaleLockTime(0);
}

std::shared_ptr<ClipboardCache> ClipboardCache::acquire(const QString &directory)
{
  if (!ownedDirectory(directory)) return {};
  auto cache = std::shared_ptr<ClipboardCache>(new ClipboardCache(directory));
  if (!cache->m_lock->tryLock(0)) return {};
  return cache;
}

ClipboardCache::~ClipboardCache()
{
  if (!m_lock->isLocked()) return;
  // Avoid blocking the input/event thread on a large tree. Keep the lock
  // through deletion so an orphan sweep cannot race this task.
  QThreadPool::globalInstance()->start([path = m_directory, lock = std::move(m_lock)] {
    removeCache(path);
    lock->unlock();
  });
}

void ClipboardCache::sweepOnce()
{
  // Only this versioned private area is managed. Never infer ownership from
  // a Downloads folder, a pasted destination or a caller-supplied path.
  static const bool scheduled = [] {
    const auto base = root();
    if (base.isEmpty()) return false;
    QThreadPool::globalInstance()->start([base] {
      const auto cutoff = QDateTime::currentDateTimeUtc().addSecs(-24 * 3600);
      const auto dirs = QDir(base).entryInfoList({"DeskConnect-??????"}, QDir::Dirs | QDir::NoSymLinks);
      for (const auto &dir : dirs) {
        if (dir.lastModified() >= cutoff || !ownedDirectory(dir.absoluteFilePath())) continue;
        QLockFile lock(dir.absoluteFilePath() + ".lock");
        lock.setStaleLockTime(0);
        if (lock.tryLock(0) && QFileInfo(dir.absoluteFilePath()).lastModified() < cutoff)
          removeCache(dir.absoluteFilePath());
      }
    });
    return true;
  }();
  Q_UNUSED(scheduled);
}
} // namespace deskflow
