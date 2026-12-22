/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QDockWidget>

class LogWidget;
class QLabel;
class QPushButton;
class SearchWidget;

class LogDock : public QDockWidget
{
  Q_OBJECT
public:
  explicit LogDock(QWidget *parent = nullptr);
  void appendLine(const QString &msg);
  void setFloating(bool floating);
  QAction *folderAction() const { return m_folderAction; }
  QAction *saveAction() const { return m_saveAction; }
  void saveLogAs(QWidget *parent, const QString &logFile, bool useFile);
  static QString exportLog(const QString &source, const QString &target, bool useFile, const QByteArray &panel);
  static void openLogFolder(QWidget *parent, const QString &logFile);

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void changeEvent(QEvent *e) override;

private:
  LogWidget *m_textLog = nullptr;
  QAction *m_folderAction = nullptr;
  QAction *m_saveAction = nullptr;
  QPushButton *m_btnClose = nullptr;
  QPushButton *m_btnFloat = nullptr;
  QLabel *m_lblTitle = nullptr;
  SearchWidget *m_searchWidget = nullptr;
};
