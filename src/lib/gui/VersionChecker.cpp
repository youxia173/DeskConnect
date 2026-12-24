/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "VersionChecker.h"

#include "common/UrlConstants.h"
#include "common/VersionInfo.h"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QVBoxLayout>

namespace {
constexpr qint64 maxMetadata = 2 * 1024 * 1024;
constexpr qint64 maxPackage = 512 * 1024 * 1024;

QNetworkRequest githubRequest(const QUrl &url, int timeout)
{
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("DeskConnect/%1").arg(kVersion));
  request.setTransferTimeout(timeout);
  request.setMaximumRedirectsAllowed(5);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  return request;
}

class ReleaseDialog : public QDialog
{
  Q_OBJECT
public:
  explicit ReleaseDialog(QWidget *parent) : QDialog(parent)
  {
    setWindowTitle(tr("DeskConnect 更新"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowModality(Qt::WindowModal);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(tr("当前版本  %1").arg(kVersion)));
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    notes->setReadOnly(true);
    notes->hide();
    layout->addWidget(notes);
    progress->hide();
    layout->addWidget(progress);
    auto *buttons = new QDialogButtonBox;
    buttons->addButton(page, QDialogButtonBox::ActionRole);
    buttons->addButton(download, QDialogButtonBox::ActionRole);
    closeButton = buttons->addButton(tr("关闭"), QDialogButtonBox::RejectRole);
    layout->addWidget(buttons);
    download->hide();
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(page, &QPushButton::clicked, this, [this] {
      const QString path = release.version.isEmpty() ? "/latest" : "/tag/v" + release.version;
      QDesktopServices::openUrl(QUrl(kUrlDownload + path));
    });
    connect(download, &QPushButton::clicked, this, [this] {
      if (saved)
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
      else
        startDownload();
    });
    setMinimumWidth(460);
  }

  void display(const ReleaseInfo &info, const QString &error)
  {
    release = info;
    if (!error.isEmpty()) {
      status->setText(error);
      return;
    }

    const bool newer = release.newerThan(kVersion);
    status->setText((newer ? tr("发现新正式版  v%1") : tr("无需更新。GitHub 最新正式版为 v%1")).arg(release.version));
    if (release.notes.isEmpty()) {
      // The checksums fallback has no body. Fetch only the selected stable tag's
      // published notes, and only when the user opens the details.
      notes->setPlainText(tr("正在读取更新说明…"));
      const QUrl source(QStringLiteral("https://raw.githubusercontent.com/youxia173/DeskConnect/v%1/docs/releases/v%1.md")
                            .arg(release.version));
      auto *reply = network.get(githubRequest(source, 10000));
      connect(reply, &QIODevice::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > maxMetadata)
          reply->abort();
      });
      connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute) == 200)
          release.notes = QString::fromUtf8(reply->readAll()).trimmed().left(16000);
        notes->setPlainText(release.notes.isEmpty() ? tr("此版本暂无详细说明，可在 GitHub 发布页查看变更记录。")
                                                    : release.notes);
      });
    } else {
      notes->setPlainText(tr("更新说明\n\n") + release.notes);
    }
    notes->show();
    if (newer && release.sha256.size() == 32 && release.size <= maxPackage) {
      download->setText(tr("下载 %1").arg(QFileInfo(release.fileName).suffix()));
      download->setToolTip(release.fileName);
      download->show();
    } else if (newer) {
      status->setText(status->text() + tr("\n未找到可校验的本机安装包，请查看发布页。"));
    }
    adjustSize();
  }

private:
  void startDownload()
  {
    folder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (folder.isEmpty() || !QDir().mkpath(folder)) {
      status->setText(tr("无法访问下载文件夹。"));
      return;
    }
    auto *file = new QTemporaryFile(QDir(folder).filePath(".deskconnect-XXXXXX"), this);
    if (!file->open()) {
      status->setText(tr("无法写入下载文件夹。"));
      file->deleteLater();
      return;
    }

    download->setEnabled(false);
    closeButton->setText(tr("取消下载"));
    status->setText(tr("正在下载 %1").arg(release.fileName));
    progress->setRange(0, 0);
    progress->show();
    hash.reset();
    auto *reply = network.get(githubRequest(release.downloadUrl(), 30000));
    reply->setReadBufferSize(512 * 1024);
    connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
      if (total > 0 && total <= maxPackage) {
        progress->setRange(0, total);
        progress->setValue(received);
      }
    });
    connect(reply, &QIODevice::readyRead, this, [this, reply, file] {
      const auto chunk = reply->readAll();
      const auto limit = release.size ? release.size : maxPackage;
      if (file->size() + chunk.size() > limit || file->write(chunk) != chunk.size()) {
        reply->abort();
        return;
      }
      hash.addData(chunk);
    });
    connect(reply, &QNetworkReply::finished, this, [this, file, reply] {
      disconnect(this, &QDialog::finished, reply, &QNetworkReply::abort);
      reply->deleteLater();
      file->deleteLater();
      closeButton->setText(tr("关闭"));
      progress->hide();
      download->setEnabled(true);
      if (reply->error() != QNetworkReply::NoError || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute) != 200) {
        status->setText(tr("下载失败，请检查网络和磁盘空间后重试。"));
        return;
      }
      if (!file->flush() || (release.size && file->size() != release.size) || hash.result() != release.sha256) {
        status->setText(tr("安装包校验失败，已丢弃下载文件。"));
        return;
      }

      file->close();
      // Never replace a user's previous download. Keep incomplete files private.
      const QFileInfo name(release.fileName);
      QString path = QDir(folder).filePath(release.fileName);
      for (int i = 1; i <= 100 && QFileInfo::exists(path); ++i)
        path = QDir(folder).filePath(QStringLiteral("%1 (%2).%3").arg(name.completeBaseName()).arg(i).arg(name.suffix()));
      if (!file->rename(path)) {
        status->setText(tr("无法保存已下载的文件。"));
        return;
      }
      file->setAutoRemove(false);
      saved = true;
      status->setText(tr("SHA-256 校验通过，请手动安装。\n%1").arg(QDir::toNativeSeparators(path)));
      download->setText(tr("打开下载文件夹"));
    });
  }

  ReleaseInfo release;
  QLabel *status = new QLabel(tr("正在检查 GitHub 最新正式版…"));
  QPlainTextEdit *notes = new QPlainTextEdit;
  QProgressBar *progress = new QProgressBar;
  QPushButton *page = new QPushButton(tr("GitHub 发布页"));
  QPushButton *download = new QPushButton;
  QPushButton *closeButton;
  QNetworkAccessManager network;
  QCryptographicHash hash{QCryptographicHash::Sha256};
  QString folder;
  bool saved = false;
};
} // namespace

VersionChecker::VersionChecker(QObject *parent) : QObject(parent), m_network(new QNetworkAccessManager(this))
{
}

void VersionChecker::showRelease(QWidget *parent)
{
  auto *dialog = new ReleaseDialog(parent);
  if (m_checking) {
    connect(this, &VersionChecker::checkFinished, dialog, [this, dialog] {
      dialog->display(m_release, m_error);
    }, Qt::SingleShotConnection);
  } else {
    dialog->display(m_release, m_release.version.isEmpty() ? m_error : QString());
  }
  dialog->open();
}

void VersionChecker::checkLatest(QWidget *parent)
{
  if (!m_checking) {
    m_checking = true;
    requestRelease(false);
  }
  if (parent)
    showRelease(parent);
}

void VersionChecker::requestRelease(bool checksums)
{
  const QUrl url(checksums ? kUrlDownload + "/latest/download/SHA256SUMS.txt" : kUrlUpdateCheck);
  auto request = githubRequest(url, 15000);
  if (!checksums)
    request.setRawHeader("Accept", "application/vnd.github+json");
  auto *reply = m_network->get(request);
  connect(reply, &QNetworkReply::redirected, reply, [reply](const QUrl &target) {
    if (!reply->property("taggedAsset").isValid())
      reply->setProperty("taggedAsset", target);
  });
  connect(reply, &QIODevice::readyRead, reply, [reply] {
    if (reply->bytesAvailable() > maxMetadata)
      reply->abort();
  });
  connect(reply, &QNetworkReply::finished, this, [this, reply, checksums] {
    reply->deleteLater();
    const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (!checksums && (http == 403 || http == 429 || http >= 500 || http == 0)) {
      requestRelease(true);
      return;
    }
    m_checking = false;
    m_error.clear();
    ReleaseInfo result;
    if (reply->error() == QNetworkReply::NoError && http == 200 && reply->bytesAvailable() <= maxMetadata) {
      const auto data = reply->readAll();
      const auto package = ReleaseInfo::localPackage();
      result = checksums ? ReleaseInfo::fromChecksums(reply->property("taggedAsset").toUrl(), data, package)
                         : ReleaseInfo::fromGitHub(data, package);
    }
    if (result.version.isEmpty()) {
      m_error = tr("无法获取 GitHub 正式版信息，请稍后重试或打开发布页。");
      qWarning() << "GitHub release check failed" << http << reply->error();
    } else {
      m_release = result;
      Q_EMIT updateFound(m_release.newerThan(kVersion) ? m_release.version : QString());
    }
    Q_EMIT checkFinished();
  });
}

#include "VersionChecker.moc"
