/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QWidget;

struct ReleaseInfo
{
  QString version;
  QString notes;
  QString fileName;
  QByteArray sha256;
  qint64 size = 0;

  enum class Package { WindowsMsi, Debian, AppImage, Unsupported };
  static Package localPackage();
  static ReleaseInfo fromGitHub(const QByteArray &json, Package package);
  static ReleaseInfo fromChecksums(const QUrl &redirect, const QByteArray &data, Package package);
  bool newerThan(const QString &installed) const;
  QUrl downloadUrl() const;

private:
  static ReleaseInfo forTag(const QString &tag, Package package);
};

class VersionChecker : public QObject
{
  Q_OBJECT
public:
  explicit VersionChecker(QObject *parent = nullptr);
  void checkLatest(QWidget *parent = nullptr);
  void showRelease(QWidget *parent);

Q_SIGNALS:
  void updateFound(const QString &version);
  void checkFinished();

private:
  void requestRelease(bool checksums);
  QNetworkAccessManager *m_network;
  ReleaseInfo m_release;
  QString m_error;
  bool m_checking = false;
};
