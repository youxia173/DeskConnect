// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QImage>
#include <memory>

class DesktopDuplication final
{
public:
  DesktopDuplication();
  ~DesktopDuplication();
  QImage grab();
private:
  struct State;
  bool attempted = false;
  std::unique_ptr<State> d;
};
