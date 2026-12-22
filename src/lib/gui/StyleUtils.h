/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2026 DeskConnect Contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileInfoList>
#include <QFontDatabase>
#include <QIcon>
#include <QPalette>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleHints>
#include <QWidget>

#if defined(Q_OS_WIN)
#include <dwmapi.h>
#include <windows.h>
#endif

#include "common/Constants.h"
#include "common/Settings.h"

namespace deskflow::gui {

inline QString themeId()
{
  const auto theme = Settings::value(Settings::Gui::Theme).toString().toLower();
  if (theme == QStringLiteral("light") || theme == QStringLiteral("neon"))
    return theme;
  // Preserve the appearance of installations using the legacy cyber value.
  if (theme == QLatin1String("dark") || theme == QLatin1String("cyber")) {
    return QStringLiteral("dark");
  }
  return Settings::defaultValue(Settings::Gui::Theme).toString();
}

inline void setThemeChoices(QComboBox *combo)
{
  const QSignalBlocker block(combo);
  const QString selected = combo->count() ? combo->currentData().toString() : themeId();
  combo->clear();
  combo->addItem(QCoreApplication::translate("SettingsDialog", "Light"), QStringLiteral("light"));
  combo->addItem(QCoreApplication::translate("SettingsDialog", "Dark"), QStringLiteral("dark"));
  combo->addItem(QCoreApplication::translate("SettingsDialog", "Neon"), QStringLiteral("neon"));
  const int index = combo->findData(selected);
  combo->setCurrentIndex(index >= 0 ? index : combo->findData(themeId()));
}

inline bool isDarkMode()
{
  return themeId() != QLatin1String("light");
}

inline QString iconMode()
{
  return isDarkMode() ? QStringLiteral("dark") : QStringLiteral("light");
}

inline void updateIconTheme()
{
  const auto themeName = QStringLiteral("%1-%2").arg(kAppId, iconMode());
  if (QIcon::themeName().isEmpty() || QIcon::themeName().startsWith(kAppId))
    QIcon::setThemeName(themeName);
  else
    QIcon::setFallbackThemeName(themeName);
  QIcon::setFallbackSearchPaths({QStringLiteral(":/icons/%1").arg(themeName)});
}

inline QPalette lightPalette()
{
  QPalette p;
  p.setColor(QPalette::Window, QColor(245, 245, 245));
  p.setColor(QPalette::WindowText, QColor(30, 30, 30));
  p.setColor(QPalette::Base, QColor(255, 255, 255));
  p.setColor(QPalette::AlternateBase, QColor(235, 235, 235));
  p.setColor(QPalette::Text, QColor(30, 30, 30));
  p.setColor(QPalette::Button, QColor(240, 240, 240));
  p.setColor(QPalette::ButtonText, QColor(30, 30, 30));
  p.setColor(QPalette::Highlight, QColor(0, 120, 215));
  p.setColor(QPalette::HighlightedText, Qt::white);
  p.setColor(QPalette::ToolTipBase, QColor(255, 255, 220));
  p.setColor(QPalette::ToolTipText, Qt::black);
  p.setColor(QPalette::Link, QColor(0, 100, 200));
  p.setColor(QPalette::PlaceholderText, QColor(120, 120, 120));
  return p;
}

inline QPalette darkPalette()
{
  QPalette p;
  p.setColor(QPalette::Window, QColor(45, 45, 45));
  p.setColor(QPalette::WindowText, QColor(220, 220, 220));
  p.setColor(QPalette::Base, QColor(35, 35, 35));
  p.setColor(QPalette::AlternateBase, QColor(55, 55, 55));
  p.setColor(QPalette::Text, QColor(220, 220, 220));
  p.setColor(QPalette::Button, QColor(55, 55, 55));
  p.setColor(QPalette::ButtonText, QColor(220, 220, 220));
  p.setColor(QPalette::Highlight, QColor(42, 130, 218));
  p.setColor(QPalette::HighlightedText, Qt::white);
  p.setColor(QPalette::ToolTipBase, QColor(60, 60, 60));
  p.setColor(QPalette::ToolTipText, QColor(220, 220, 220));
  p.setColor(QPalette::Link, QColor(90, 170, 255));
  p.setColor(QPalette::PlaceholderText, QColor(140, 140, 140));
  p.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 120, 120));
  p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 120, 120));
  return p;
}

inline QPalette neonPalette()
{
  auto p = darkPalette();
  p.setColor(QPalette::Window, QColor("#0d0e12"));
  p.setColor(QPalette::WindowText, QColor("#edf0f7"));
  p.setColor(QPalette::Base, QColor("#0f1015"));
  p.setColor(QPalette::AlternateBase, QColor("#191b22"));
  p.setColor(QPalette::Text, QColor("#edf0f7"));
  p.setColor(QPalette::Button, QColor("#22252e"));
  p.setColor(QPalette::ButtonText, QColor("#edf0f7"));
  p.setColor(QPalette::Highlight, QColor("#81caff"));
  p.setColor(QPalette::HighlightedText, QColor("#0d0e12"));
  p.setColor(QPalette::Link, QColor("#81caff"));
  p.setColor(QPalette::LinkVisited, QColor("#c9baff"));
  p.setColor(QPalette::ToolTipBase, QColor("#252832"));
  p.setColor(QPalette::ToolTipText, QColor("#edf0f7"));
  return p;
}

// The layout stays identical across themes. Only small accents indicate focus.
inline QString consoleStyle(const QString &id)
{
  const QString sheet = QStringLiteral(
      "QWidget#terminalPage { background:%1; }"
      "QFrame#terminalPanel { background:%2; color:%5; border:1px solid %5; }"
      "#terminalPage QLabel { color:%3; }"
      "#terminalPage QLabel#sectionTitle { font-size:17px; font-weight:bold; padding-left:7px; border-left:3px solid %6; }"
      "#terminalPage QLabel#consoleTitle { font-size:25px; font-weight:bold; }"
      "#terminalPage QLabel#sectionField { color:%6; font-size:11px; padding-bottom:5px; border-bottom:1px solid %5; }"
      "#terminalPage QLabel#consoleOverview { color:%6; font-weight:bold; }"
      "#terminalPage QLabel[consoleCard=true] { background:%4; color:%3; border:1px solid %5; padding:7px; }"
      "#terminalPage QLabel[consoleOffline=true] { background:%2; border-style:dashed; }"
      "#terminalPage QLabel[consoleFocus=true] { background:%7; color:%3; border:2px solid %8; }"
      "#terminalPage QPushButton, #terminalPage QComboBox { background:%4; color:%3; padding:5px 8px; border:1px solid %5; }"
      "#terminalPage QPushButton:hover, #terminalPage QComboBox:hover { border-color:%6; }"
      "#terminalPage QPushButton#consoleSendFiles:enabled { color:%6; border-color:%6; font-weight:bold; }"
      "#terminalPage QPushButton:disabled, #terminalPage QComboBox:disabled { color:palette(placeholder-text); border-style:dashed; }"
      "#terminalPage QLabel#transferWarning, QLabel[validationWarning=true] { color:palette(link-visited); }"
      "QComboBox:focus, QPushButton:focus { outline:2px solid %6; outline-offset:-2px; }"
  );
  if (id == QStringLiteral("neon"))
    return sheet.arg("#0d0e12", "#17191f", "#edf0f7", "#22252e", "#464c5c", "#81caff", "#24243a", "#ae9aff") +
           QStringLiteral(
               "QCheckBox::indicator:unchecked, QRadioButton::indicator:unchecked {"
               " width:12px; height:12px; background:#101116; border:1px solid #818b9f; }"
               "QCheckBox::indicator:unchecked { border-radius:3px; }"
               "QRadioButton::indicator:unchecked { border-radius:7px; }"
               "QCheckBox::indicator:unchecked:hover, QRadioButton::indicator:unchecked:hover { border-color:#81caff; }"
               "QTabWidget#mainTabs::pane { background:#14151a; border:1px solid #30333d; }"
               "QTabWidget#mainTabs QTabBar::tab { background:#101116; color:#a9afbd; padding:6px 14px;"
               " border-bottom:2px solid transparent; }"
               "QTabWidget#mainTabs QTabBar::tab:hover { background:#1c1e26; color:#edf0f7; }"
               "QTabWidget#mainTabs QTabBar::tab:selected { background:#191b22; color:#90d2ff;"
               " border-bottom-color:#75c6ff; }"
           );
  if (id == QStringLiteral("dark"))
    return sheet.arg("#272a30", "#30343b", "#e4e9ef", "#3b424b", "#74818e", "#a9c9dd", "#384553", "#b4cce0");
  return sheet.arg("#f3f7f8", "#ffffff", "#19323c", "#edf4f6", "#829ca5", "#176278", "#e0eef3", "#366c89");
}

inline void applyAppTheme(const QString &id = themeId())
{
  auto *app = qobject_cast<QApplication *>(QCoreApplication::instance());
  if (app == nullptr) {
    return;
  }

#if !defined(Q_OS_MACOS)
  if (app->style()->objectName().compare(QStringLiteral("fusion"), Qt::CaseInsensitive) != 0 &&
      app->styleSheet().isEmpty())
    app->setStyle(QStringLiteral("Fusion"));
#endif

  const bool dark = id != QStringLiteral("light");

  // Native title bar (min/max/close row) follows the app theme, not Windows.
  if (auto *hints = app->styleHints()) {
    hints->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
  }

  auto palette = id == QStringLiteral("neon") ? neonPalette() : dark ? darkPalette() : lightPalette();
  if (dark && id != QStringLiteral("neon")) {
    palette.setColor(QPalette::Highlight, QColor("#396998"));
    palette.setColor(QPalette::LinkVisited, QColor("#ffc5a7"));
  } else if (!dark) {
    palette.setColor(QPalette::LinkVisited, QColor("#914622"));
  }
  const QColor muted(dark ? "#a1aab7" : "#5d6871");
  palette.setColor(QPalette::PlaceholderText, muted);
  for (auto role : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText})
    palette.setColor(QPalette::Disabled, role, muted);
  app->setPalette(palette);
  app->setStyleSheet(consoleStyle(id));

#if defined(Q_OS_WIN)
  // Reinforce DWM immersive dark mode on already-created top-level windows.
  for (QWidget *widget : app->topLevelWidgets()) {
    if (!widget->isWindow()) {
      continue;
    }
    const WId wid = widget->winId();
    if (wid == 0) {
      continue;
    }
    HWND hwnd = reinterpret_cast<HWND>(wid);
    const BOOL useDark = dark ? TRUE : FALSE;
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
    constexpr DWORD DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
#endif
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    // Attribute 19 was used on older Windows 10 builds.
    DwmSetWindowAttribute(hwnd, 19, &useDark, sizeof(useDark));
  }
#endif

  updateIconTheme();
}

} // namespace deskflow::gui

inline QFont fixedFont()
{
#if defined(Q_OS_WIN)
  QFont f({"Hack", "Liberation Mono", "Monospace", "Andale Mono"});
  f.setStyleHint(QFont::Monospace);
#else
  QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#endif

#if defined(Q_OS_MACOS)
  f.setPointSize(12);
#endif
  return f;
}
