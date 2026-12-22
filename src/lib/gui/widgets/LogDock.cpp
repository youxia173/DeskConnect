/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LogDock.h"
#include "LogWidget.h"
#include "SearchWidget.h"

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <memory>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

LogDock::LogDock(QWidget *parent)
    : QDockWidget(tr("Log"), parent),
      m_textLog{new LogWidget(this)},
      m_btnClose{new QPushButton(this)},
      m_btnFloat{new QPushButton(this)},
      m_lblTitle{new QLabel(tr("Log"), this)},
      m_searchWidget{new SearchWidget(this)}
{
  connect(m_searchWidget, &SearchWidget::findNext, m_textLog, &LogWidget::findNext);
  connect(m_searchWidget, &SearchWidget::findPrevious, m_textLog, &LogWidget::findPrevious);

  const auto iconSize = QSize(fontMetrics().height() - 2, fontMetrics().height() - 2);
  const auto maxBtnSize = QSize(fontMetrics().height() + 2, fontMetrics().height() + 2);

  m_btnFloat->setFixedSize(maxBtnSize);
  m_btnFloat->setCheckable(true);
  m_btnFloat->setFlat(true);
  m_btnFloat->setIcon(QIcon::fromTheme(QStringLiteral("window-minimize-pip")));
  m_btnFloat->setIconSize(iconSize);
  m_btnFloat->setToolTip(tr("Detach from window"));
  connect(m_btnFloat, &QPushButton::toggled, this, &LogDock::setFloating);

  m_btnClose->setFixedSize(maxBtnSize);
  m_btnClose->setFlat(true);
  m_btnClose->setIcon(QIcon::fromTheme(QStringLiteral("view-close")));
  m_btnClose->setIconSize(iconSize);
  m_btnClose->setToolTip(tr("Close Log"));
  connect(m_btnClose, &QPushButton::clicked, this, &QDockWidget::hide);

  auto titleWidget = new QWidget(this);
  titleWidget->installEventFilter(this);

  auto titleLayout = new QHBoxLayout(titleWidget);
  titleLayout->addWidget(m_lblTitle, Qt::AlignLeft | Qt::AlignVCenter);
  m_folderAction = new QAction(tr("Open log folder"), this);
  auto *folderButton = new QToolButton(titleWidget);
  folderButton->setAutoRaise(true);
  folderButton->setDefaultAction(m_folderAction);
  titleLayout->addWidget(folderButton);
  m_saveAction = new QAction(tr("Save log as..."), this);
  auto *saveButton = new QToolButton(titleWidget);
  saveButton->setAutoRaise(true);
  saveButton->setDefaultAction(m_saveAction);
  titleLayout->addWidget(saveButton);
  titleLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Fixed));
  titleLayout->addWidget(m_searchWidget, Qt::AlignRight | Qt::AlignVCenter);
  titleLayout->addWidget(m_btnFloat, Qt::AlignRight | Qt::AlignVCenter);
  titleLayout->addWidget(m_btnClose, Qt::AlignRight | Qt::AlignVCenter);
  setTitleBarWidget(titleWidget);

  auto bodyWidget = new QWidget(this);
  auto bodyLayout = new QVBoxLayout(bodyWidget);
  bodyLayout->addWidget(m_textLog);
  setWidget(bodyWidget);

  setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetFloatable);
  setAllowedAreas(Qt::BottomDockWidgetArea);
}

void LogDock::openLogFolder(QWidget *parent, const QString &logFile)
{
  const auto path = logFile.trimmed();
  if (path.isEmpty()) {
    QMessageBox::information(parent, tr("Log"), tr("Please set the log file path first."));
    return;
  }
  const QFileInfo file(path);
  const auto folder = file.isDir() ? file.absoluteFilePath() : file.absolutePath();
  if (!QDir(folder).exists() || !QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) {
    QMessageBox::warning(parent, tr("Log"), tr("Cannot open log folder: %1").arg(QDir::toNativeSeparators(folder)));
  }
}

QString LogDock::exportLog(const QString &source, const QString &target, bool useFile, const QByteArray &panel)
{
  if (!source.isEmpty() && QFileInfo(source) == QFileInfo(target))
    return tr("Choose a different file to avoid overwriting the active log.");
  QFile input(source);
  if (useFile && !input.open(QIODevice::ReadOnly))
    return input.errorString();
  if (!useFile && panel.isEmpty())
    return tr("There are no log entries to save.");

  QSaveFile output(target);
  if (!output.open(QIODevice::WriteOnly))
    return output.errorString();
  if (useFile) {
    // Bound the snapshot even while the core keeps appending.
    qint64 remaining = input.size();
    while (remaining > 0) {
      const auto block = input.read(qMin<qint64>(remaining, 256 * 1024));
      if (block.isEmpty())
        return tr("Could not read the entire log. Please try again.");
      if (output.write(block) != block.size())
        return output.errorString();
      remaining -= block.size();
    }
  } else if (output.write(panel) != panel.size()) {
    return output.errorString();
  }
  return output.commit() ? QString() : output.errorString();
}

void LogDock::saveLogAs(QWidget *parent, const QString &logFile, bool useFile)
{
  const QFileInfo file(logFile);
  const bool fromDisk = useFile && file.isFile() && file.size() > 0;
  const auto name = QStringLiteral("DeskConnect-%1.log").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
  QFileDialog dialog(parent, fromDisk ? tr("Save log as...") : tr("Save log panel as..."),
                     QDir(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation)).filePath(name),
                     tr("Log files (*.log *.txt)"));
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setDefaultSuffix("log");
  if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty())
    return;

  const auto target = dialog.selectedFiles().first();
  const auto panel = fromDisk ? QByteArray() : m_textLog->snapshot().toUtf8();
  auto error = std::make_shared<QString>();
  auto *worker = QThread::create([logFile, target, fromDisk, panel, error] {
    *error = exportLog(logFile, target, fromDisk, panel);
  });
  worker->setParent(this);
  connect(worker, &QThread::finished, worker, &QObject::deleteLater);
  connect(worker, &QThread::finished, this, [this, error, target] {
    auto *owner = QApplication::activeModalWidget();
    if (!owner)
      owner = window();
    if (!error->isEmpty())
      QMessageBox::warning(owner, tr("Log"), *error);
    else
      QMessageBox::information(owner, tr("Log"), tr("Log saved to %1").arg(QDir::toNativeSeparators(target)));
  });
  worker->start();
}

void LogDock::appendLine(const QString &msg)
{
  m_textLog->appendLine(msg);
  if (auto p = static_cast<QWidget *>(parent()); p->isVisible() && !p->isMinimized() && !m_searchWidget->isExpanded()) {
    m_textLog->scrollToBottom();
  }
}

void LogDock::setFloating(bool floating)
{
  if (floating) {
    m_btnFloat->setToolTip(tr("Attach to window"));
    m_btnFloat->setIcon(QIcon::fromTheme(QStringLiteral("window-restore-pip")));
    setWindowFlags(Qt::Dialog);
  } else {
    m_btnFloat->setToolTip(tr("Detach from window"));
    m_btnFloat->setIcon(QIcon::fromTheme(QStringLiteral("window-minimize-pip")));
    setWindowFlags(Qt::Widget);
  }
  m_lblTitle->setVisible(!floating);
  m_btnClose->setVisible(!floating);
  show();
}

bool LogDock::eventFilter(QObject *watched, QEvent *event)
{
  // Filter out doubleclick on the titlebar, we only want the dock to float if the user users the button on the dock
  if (watched == titleBarWidget() && event->type() == QEvent::MouseButtonDblClick)
    return true;
  return false;
}

void LogDock::changeEvent(QEvent *e)
{
  QDockWidget::changeEvent(e);
  if (e->type() != QEvent::LanguageChange)
    return;

  setWindowTitle(tr("Log"));
  m_lblTitle->setText(tr("Log"));
  m_folderAction->setText(tr("Open log folder"));
  m_saveAction->setText(tr("Save log as..."));
  m_btnFloat->setToolTip(tr("Detach from window"));
  m_btnClose->setToolTip(tr("Close Log"));
  if (isFloating())
    m_btnFloat->setToolTip(tr("Attach to window"));
  else
    m_btnFloat->setToolTip(tr("Detach from window"));
}
