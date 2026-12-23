// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QImage>
#include <memory>

class DesktopDuplication final
{
public:
  explicit DesktopDuplication(const QString &displayName = {});
  ~DesktopDuplication();
  QImage grab();
private:
  struct State;
  QString m_displayName;
  bool attempted = false;
  std::unique_ptr<State> d;
};
