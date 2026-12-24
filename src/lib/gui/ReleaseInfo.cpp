// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "VersionChecker.h"
#include "common/UrlConstants.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QVersionNumber>

ReleaseInfo::Package ReleaseInfo::localPackage()
{
  if (QSysInfo::buildCpuArchitecture() != "x86_64")
    return Package::Unsupported;
#if defined(Q_OS_WIN)
  return Package::WindowsMsi;
#elif defined(Q_OS_LINUX)
  return !qEnvironmentVariableIsEmpty("APPIMAGE") || !QFileInfo::exists("/etc/debian_version")
             ? Package::AppImage : Package::Debian;
#else
  return Package::Unsupported;
#endif
}

ReleaseInfo ReleaseInfo::forTag(const QString &tag, Package package)
{
  static const QRegularExpression stable(R"(^v([0-9]{1,9}\.[0-9]{1,9}\.[0-9]{1,9})\z)");
  const auto match = stable.match(tag);
  if (!match.hasMatch())
    return {};

  ReleaseInfo result;
  result.version = match.captured(1);
  switch (package) {
  case Package::WindowsMsi:
    result.fileName = QStringLiteral("DeskConnect-%1.0-win-x64.msi").arg(result.version);
    break;
  case Package::Debian:
    result.fileName = QStringLiteral("deskconnect_%1_amd64.deb").arg(result.version);
    break;
  case Package::AppImage:
    result.fileName = QStringLiteral("DeskConnect-%1-linux-x86_64.AppImage").arg(result.version);
    break;
  case Package::Unsupported:
    break;
  }
  return result;
}

bool ReleaseInfo::newerThan(const QString &installed) const
{
  if (version.isEmpty())
    return false;
  qsizetype suffix = 0;
  const auto local = QVersionNumber::fromString(installed, &suffix);
  if (local.segmentCount() < 3)
    return false;
  const auto remote = QVersionNumber::fromString(version).normalized();
  return remote > local.normalized() || (remote == local.normalized() && installed.mid(suffix).startsWith('-'));
}

QUrl ReleaseInfo::downloadUrl() const
{
  return QUrl(QStringLiteral("%1/download/v%2/%3").arg(kUrlDownload, version, fileName));
}

ReleaseInfo ReleaseInfo::fromGitHub(const QByteArray &json, Package package)
{
  const auto obj = QJsonDocument::fromJson(json).object();
  if (obj.value("draft").toBool(true) || obj.value("prerelease").toBool(true))
    return {};
  auto result = forTag(obj.value("tag_name").toString(), package);
  if (result.version.isEmpty())
    return {};
  static const QRegularExpression comments(R"(<!--[\s\S]*?-->)");
  static const QRegularExpression compare(R"(\*\*Full Changelog\*\*: https://github\.com/\S+)");
  result.notes = obj.value("body").toString().remove(comments).remove(compare).trimmed().left(16000);
  static const QRegularExpression digest(R"(^sha256:([0-9a-fA-F]{64})\z)");
  for (const auto &value : obj.value("assets").toArray()) {
    const auto asset = value.toObject();
    if (result.fileName.isEmpty() || asset.value("name").toString() != result.fileName ||
        asset.value("browser_download_url").toString() != result.downloadUrl().toString())
      continue;
    const auto match = digest.match(asset.value("digest").toString());
    if (match.hasMatch() && asset.value("size").toInteger() > 0) {
      result.sha256 = QByteArray::fromHex(match.captured(1).toLatin1());
      result.size = asset.value("size").toInteger();
      break;
    }
  }
  return result;
}

// GitHub redirects latest/download to the tagged asset before redirecting to its CDN.
// A shared public IP can exhaust the anonymous REST quota even on the first check.
ReleaseInfo ReleaseInfo::fromChecksums(const QUrl &redirect, const QByteArray &data, Package package)
{
  const auto tag = redirect.path().section('/', -2, -2);
  auto result = forTag(tag, package);
  if (result.version.isEmpty() || redirect.toString() != kUrlDownload + "/download/" + tag + "/SHA256SUMS.txt")
    return {};

  static const QRegularExpression line(R"(^([0-9A-Fa-f]{64})  (\S+)$)");
  bool valid = false;
  for (const auto &entry : data.split('\n')) {
    const auto match = line.match(QString::fromLatin1(entry.trimmed()));
    if (!match.hasMatch())
      continue;
    valid = true;
    if (match.captured(2) == result.fileName) {
      result.sha256 = QByteArray::fromHex(match.captured(1).toLatin1());
      break;
    }
  }
  return valid ? result : ReleaseInfo{};
}
