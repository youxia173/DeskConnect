// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "common/ClipboardProgress.h"

#include <QTimer>
#include <QWidget>

class QLabel;
class QProgressBar;

//! Passive, click-through indicator for clipboard transfers, including tray mode.
class ClipboardProgressPopup final : public QWidget
{
  Q_OBJECT

public:
  /**
   * Create a hidden tool window.
   * @param[in] parent Main window owning the indicator.
   */
  explicit ClipboardProgressPopup(QWidget *parent);

  /**
   * Follow the newest transfer. Only its own terminal event can dismiss it.
   * @param[in] sample Validated local IPC snapshot with byte counts.
   */
  void updateProgress(const deskflow::ClipboardProgress &sample);

  //! Dismiss stale progress immediately on core shutdown.
  void reset();

private:
  void reveal();
  void finish(bool interrupted);

  QLabel *m_title;
  QLabel *m_percent;
  QLabel *m_detail;
  QProgressBar *m_bar;
  QTimer m_delay;
  QTimer m_timeout;
  quint64 m_token = 0;
  bool m_sending = false;
};
