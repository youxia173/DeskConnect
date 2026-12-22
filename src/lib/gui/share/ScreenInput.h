// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QRect>
#include <QSet>

class PortalScreen;
class ScreenInput
{
public:
  bool open(PortalScreen *portal = nullptr);
  void apply(char type, int a, int b, const QRect &geometry);
  void release();
  void close();
  ~ScreenInput()
  {
    close();
  }

private:
  QSet<int> m_keys, m_buttons;
  PortalScreen *m_portal = nullptr;
  void *m_display = nullptr;
  bool m_open = false;
};
