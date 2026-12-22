// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QDir>
#include <QTemporaryDir>
#include <QUuid>

namespace deskflow {

// Delivered files must inherit the selected Windows folder's ACL. QTemporaryDir
// applies a private ACL that can prevent Windows Installer from reading an MSI.
class ReceiveDirectory final
{
public:
  explicit ReceiveDirectory(const QString &base, bool privateCache = false)
  {
    if (base.isEmpty())
      return;
    const QDir parent(base);
#ifdef Q_OS_WIN
    if (!privateCache) {
      const auto name = QStringLiteral("DeskConnect-") + QUuid::createUuid().toString(QUuid::Id128).left(16);
      // mkdir (not mkpath) fails if anything already occupies the name.
      if (parent.mkdir(name))
        m_path = parent.absoluteFilePath(name);
      return;
    }
#else
    Q_UNUSED(privateCache);
#endif
    QTemporaryDir temp(parent.filePath("DeskConnect-XXXXXX"));
    if (temp.isValid()) {
      m_path = QDir(temp.path()).absolutePath();
      temp.setAutoRemove(false);
    }
  }

  ~ReceiveDirectory()
  {
    if (m_autoRemove && isValid())
      QDir(m_path).removeRecursively();
  }

  Q_DISABLE_COPY_MOVE(ReceiveDirectory)
  bool isValid() const { return !m_path.isEmpty(); }
  QString path() const { return m_path; }
  QString filePath(const QString &name) const { return QDir(m_path).filePath(name); }
  void setAutoRemove(bool enable) { m_autoRemove = enable; }

private:
  QString m_path;
  bool m_autoRemove = true;
};
} // namespace deskflow
