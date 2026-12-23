// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include <QCheckBox>
#include <QImage>
#include <QKeySequence>
#include <QWidget>

class ScreenView final : public QWidget
{
  Q_OBJECT
public:
  explicit ScreenView(QKeySequence releaseKey = QKeySequence(Qt::ALT | Qt::Key_Escape));
  void display(const QImage &image);
  bool hasFrame() const
  {
    return !m_image.isNull();
  }
  void allowControl(bool allowed);
  void releaseControl() { m_control->setChecked(false); }
  static QRect fit(QSize source, QRect target);
  static QPoint normalized(QRect area, QPoint p);

Q_SIGNALS:
  void input(char type, int a, int b);
  void dismissed();

protected:
  bool event(QEvent *event) override;
#ifdef Q_OS_WIN
  bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif
  void paintEvent(QPaintEvent *) override;
  void resizeEvent(QResizeEvent *) override;
  void closeEvent(QCloseEvent *) override;

private:
  void startIfAuthorized();
  bool m_autoPending = true;
  const QKeySequence m_releaseKey;
#ifdef Q_OS_WIN
  void updateReleaseHotkey();
  bool m_registered = false;
#endif
  QString m_title;
  QImage m_image;
  QWidget *m_strip;
  QCheckBox *m_control;
  bool m_drag = false;
  void releaseInput();
};
