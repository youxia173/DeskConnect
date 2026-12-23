/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025-2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "IpcClient.h"

#include <QObject>

namespace deskflow::gui::ipc {

class CoreIpcClient : public IpcClient
{
  Q_OBJECT

public:
  void gameMouseMode(int mode) { sendMessage(QStringLiteral("gameMouseMode=%1").arg(mode)); }
  void gameMouseKey(const QString &key) { sendMessage("gameMouseKey=" + key); }
  void announceScreen(bool active) { sendMessage(active ? QStringLiteral("screenOffer=1") : QStringLiteral("screenOffer=0")); }
  void peerPort(int port)
  {
    sendMessage(QStringLiteral("peerPort=%1").arg(port));
  }
  explicit CoreIpcClient(QObject *parent = nullptr);

  void sendStop();
  void sendFiles(const QString &manifestPath);
  void cancelFileTransfer();
  void fileTransferFullSpeed();

Q_SIGNALS:
  void commandReceived(const QString &command, const QString &args);

protected:
  void processCommand(const QString &command, const QStringList &parts) override;
};

} // namespace deskflow::gui::ipc
