// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QRect>
#include <QSet>

#ifdef Q_OS_WIN
struct tagINPUT;
#endif
class PortalScreen;
class ScreenInput
{
public:
  bool open(PortalScreen *portal = nullptr);
  void apply(char type, int a, int b, const QRect &geometry);
  void release();
  struct Stats
  {
    quint64 accepted = 0, rejected = 0;
    unsigned long error = 0;
  };
  Stats stats() const
  {
    return m_stats;
  }
  void close();
  ~ScreenInput()
  {
    close();
  }

private:
#ifdef Q_OS_WIN
  friend class ScreenShareTests;
  static bool submit(tagINPUT &input);
  bool (*m_submit)(tagINPUT &) = submit;
#endif
  Stats m_stats;
  QSet<int> m_keys, m_buttons;
  PortalScreen *m_portal = nullptr;
  void *m_display = nullptr;
  bool m_open = false;
};
