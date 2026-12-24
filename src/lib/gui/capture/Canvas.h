// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QButtonGroup>
#include <QImage>
#include <QLabel>
#include <QPolygonF>
#include <QWidget>

namespace capture {
QWidget *pin(const QImage &image, QPoint position);
void copyImage(const QImage &image);

class Canvas final : public QWidget
{
public:
  Canvas(QImage screen, QRect geometry);
  void setWindowTargets(QList<QRect> targets, QPoint cursor);
  QImage result() const;

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void paintEvent(QPaintEvent *) override;
  void mousePressEvent(QMouseEvent *) override;
  void mouseMoveEvent(QMouseEvent *) override;
  void mouseReleaseEvent(QMouseEvent *) override;
  void mouseDoubleClickEvent(QMouseEvent *) override;
  void keyPressEvent(QKeyEvent *) override;

private:
  enum Tool
  {
    Select,
    Pen,
    Line,
    Box,
    Oval,
    Arrow,
    Text,
    Mosaic
  };
  struct Mark
  {
    Tool tool;
    QPolygonF points;
    QColor color;
    int width;
    QString text;
  };
  void draw(QPainter &p, const Mark &mark) const;
  void apply(const Mark &mark);
  void rebuild();
  void showTools();
  void finish(bool asPin);
  void undo(bool redo = false);
  void updateHistoryButtons();
  void reset();
  void choose(Tool tool);
  Qt::Edges handleAt(QPoint pos) const;
  void updateCursor(QPoint pos);
  QRect pixelRect(QRect area) const;
  Qt::Edges m_resizeEdges;
  QRect m_resizeArea;
  bool m_restoreBar = false;
  QPoint bounded(QPoint pos) const;
  QImage m_source, m_image;
  QRect targetAt(QPoint pos) const;
  QList<QRect> m_targets;
  QRect m_hover;
  QRect m_selection, m_pixels;
  QWidget *m_bar;
  QLabel *m_toolHint;
  QButtonGroup *m_tools;
  QAbstractButton *m_undo = nullptr;
  QAbstractButton *m_redoButton = nullptr;
  QPoint m_start;
  QColor m_color{QStringLiteral("#ff4646")};
  int m_width = 3;
  Tool m_tool = Select;
  Mark m_preview{};
  QList<Mark> m_marks, m_redo;
  bool m_dragging = false;
  qreal m_sx, m_sy;
};
} // namespace capture
