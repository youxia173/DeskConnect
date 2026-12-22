/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LogWidget.h"

#include <gui/Logger.h>
#include <gui/StyleUtils.h>

#include <QFontDatabase>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QVBoxLayout>

LogWidget::LogWidget(QWidget *parent) : QWidget{parent}, m_textLog{new QPlainTextEdit(this)}
{
  m_textLog->setReadOnly(true);
  m_textLog->setMaximumBlockCount(10000);
  m_textLog->setLineWrapMode(QPlainTextEdit::NoWrap);
  auto font = fixedFont();
#ifdef Q_OS_WIN
  // Avoid the Qt 6.8 HarfBuzz shaping path for ordinary log text.
  font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  font.setStyleStrategy(QFont::PreferNoShaping);
#endif
  m_textLog->setFont(font);

  auto layout = new QVBoxLayout;
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_textLog);

  setLayout(layout);

  m_flushTimer.setSingleShot(true);
  m_flushTimer.setInterval(75);
  connect(&m_flushTimer, &QTimer::timeout, this, &LogWidget::flushPending);
  connect(deskflow::gui::Logger::instance(), &deskflow::gui::Logger::newLine, this, &LogWidget::appendLine,
          Qt::QueuedConnection);
}

void LogWidget::appendLine(const QString &msg)
{
  // Keep the disk log intact. Never lay out text for a hidden dock.
  constexpr int maxLine = 4096;
  QString line = msg.left(maxLine);
  if (msg.size() > maxLine) {
    if (line.back().isHighSurrogate())
      line.chop(1);
    line += QStringLiteral("…");
  }
  line.replace(QChar::Null, QChar::ReplacementCharacter);
  m_pending.append(line);
  if (m_pending.size() > 10000)
    m_pending.removeFirst();
  if (isVisible() && !m_flushTimer.isActive())
    m_flushTimer.start();
}

QString LogWidget::snapshot() const
{
  auto text = m_textLog->toPlainText();
  if (!text.isEmpty() && !m_pending.isEmpty())
    text += QLatin1Char('\n');
  return text + m_pending.join(QLatin1Char('\n'));
}

void LogWidget::showEvent(QShowEvent *event)
{
  QWidget::showEvent(event);
  if (!m_pending.isEmpty())
    m_flushTimer.start();
}

void LogWidget::flushPending()
{
  if (!isVisible() || m_pending.isEmpty())
    return;
  const auto count = qMin<qsizetype>(128, m_pending.size());
  const auto text = m_pending.mid(0, count).join(QLatin1Char('\n'));
  m_pending.remove(0, count);
  if (!m_pending.isEmpty())
    m_flushTimer.start();
  m_textLog->appendPlainText(text);
  if (m_scrollPending) {
    m_scrollPending = false;
    scrollToBottom();
  }
}

void LogWidget::findNext(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text)) {
    m_textLog->moveCursor(QTextCursor::Start);
    m_textLog->find(text);
  }
}

void LogWidget::findPrevious(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text, QTextDocument::FindBackward)) {
    m_textLog->moveCursor(QTextCursor::End);
    m_textLog->find(text, QTextDocument::FindBackward);
  }
}

void LogWidget::scrollToBottom() const
{
  if (!m_pending.isEmpty()) {
    m_scrollPending = true;
    return;
  }
  auto sb = m_textLog->verticalScrollBar();
  sb->setValue(sb->maximum());
}
