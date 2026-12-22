// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QImage>
#include <QObject>
#include <memory>

// The portal owns monitor selection and input consent on Wayland.
class PortalScreen final : public QObject
{
  Q_OBJECT
public:
  explicit PortalScreen(QObject *parent);
  ~PortalScreen() override;
  void start(bool control, bool allowWindow = false);
  QImage frame();
  void input(char type, int a, int b);

Q_SIGNALS:
  void opened();
  void failed();

private:
  struct State;
  std::unique_ptr<State> m;
  bool openStream();
};
