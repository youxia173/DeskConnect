// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QIcon>
#include <QPainter>
#include <QPainterPath>

namespace capture {
enum class Glyph
{
  Reselect,
  Rectangle,
  Ellipse,
  Arrow,
  Line,
  Pencil,
  Mosaic,
  Text,
  Color,
  Stroke,
  Undo,
  Redo,
  Pin,
  Save,
  Cancel,
  Copy
};

// Draw in a 24-unit grid so the same controls work without platform icon themes or symbol fonts.
inline QIcon toolIcon(Glyph glyph, QColor color = {})
{
  QIcon icon;
  for (auto state : {QIcon::Off, QIcon::On}) {
    QPixmap pixmap(72, 72);
    pixmap.setDevicePixelRatio(3);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    QColor ink(state == QIcon::On ? "#5cf3ca" : "#ecf1f7");
    if (glyph == Glyph::Cancel)
      ink = QColor("#ff827e");
    if (glyph == Glyph::Copy)
      ink = QColor("#102e28");
    p.setPen(QPen(ink, 1.85, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    auto line = [&](int x, int y, int x2, int y2) { p.drawLine(QPointF(x, y), QPointF(x2, y2)); };
    QPainterPath path;
    using enum Glyph;
    switch (glyph) {
    case Reselect:
      for (int i = 0; i < 4; i++) {
        line(3, 8, 3, 3);
        line(3, 3, 8, 3);
        p.translate(12, 12);
        p.rotate(90);
        p.translate(-12, -12);
      }
      line(9, 12, 15, 12);
      line(12, 9, 12, 15);
      break;
    case Rectangle:
      p.drawRoundedRect(QRectF(2.5, 4.5, 19, 15), 1.8, 1.8);
      break;
    case Ellipse:
      p.drawEllipse(QRectF(2.5, 4, 19, 16));
      break;
    case Arrow:
      line(4, 20, 20, 4);
      line(10, 4, 20, 4);
      line(20, 4, 20, 14);
      break;
    case Line:
      line(4, 20, 20, 4);
      break;
    case Pencil:
      path.moveTo(3, 21);
      path.lineTo(4.5, 15.5);
      path.lineTo(16.5, 3.5);
      path.quadTo(18, 2, 19.5, 3.5);
      path.lineTo(20.5, 4.5);
      path.quadTo(22, 6, 20.5, 7.5);
      path.lineTo(8.5, 19.5);
      path.closeSubpath();
      p.drawPath(path);
      line(14, 6, 18, 10);
      line(5, 15, 9, 19);
      break;
    case Mosaic:
      p.setPen(Qt::NoPen);
      for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
          p.setOpacity((r + c) % 2 ? .38 : 1.);
          p.fillRect(QRectF(3 + 4.5 * c, 3 + 4.5 * r, 4.5, 4.5), ink);
        }
      break;
    case Text:
      line(4, 7, 4, 4);
      line(4, 4, 20, 4);
      line(20, 4, 20, 7);
      line(12, 4, 12, 20);
      line(8, 20, 16, 20);
      break;
    case Color:
      p.setBrush(color);
      p.setPen(QPen(QColor("#e4eaf2"), 1.4));
      p.drawEllipse(QRectF(3, 3, 18, 18));
      break;
    case Stroke:
      for (int i = 0; i < 3; ++i) {
        p.setPen(QPen(ink, 1 + i * 1.5, Qt::SolidLine, Qt::RoundCap));
        line(4, 5 + i * 6, 20, 5 + i * 6);
      }
      break;
    case Redo:
    case Undo:
      if (glyph == Redo) {
        p.translate(24, 0);
        p.scale(-1, 1);
      }
      path.moveTo(3, 9);
      path.lineTo(14.5, 9);
      path.cubicTo(23, 9, 23, 20, 14.5, 20);
      path.lineTo(10, 20);
      p.drawPath(path);
      line(3, 9, 8, 4);
      line(3, 9, 8, 14);
      break;
    case Pin:
      p.translate(12, 12);
      p.rotate(38);
      p.translate(-12, -12);
      line(7, 3, 17, 3);
      line(12, 15, 12, 22);
      p.drawPolyline(QPolygonF{{8, 3}, {8, 10}, {5, 13}, {5, 15}, {19, 15}, {19, 13}, {16, 10}, {16, 3}});
      break;
    case Save:
      line(12, 2, 12, 15);
      line(6, 9, 12, 15);
      line(18, 9, 12, 15);
      p.drawPolyline(QPolygonF{{3, 15}, {3, 20}, {21, 20}, {21, 15}});
      break;
    case Cancel:
      line(5, 5, 19, 19);
      line(19, 5, 5, 19);
      break;
    case Copy:
      p.setPen(QPen(ink, 2.6, Qt::SolidLine, Qt::RoundCap));
      line(3, 12, 9, 18);
      line(9, 18, 21, 6);
      break;
    }
    p.end();
    icon.addPixmap(pixmap, QIcon::Normal, state);
    icon.addPixmap(pixmap, QIcon::Active, state);
    if (glyph == Glyph::Undo || glyph == Glyph::Redo) {
      QPixmap muted(pixmap.size());
      muted.setDevicePixelRatio(pixmap.devicePixelRatio());
      muted.fill(Qt::transparent);
      QPainter fade(&muted);
      fade.setOpacity(0.32);
      fade.drawPixmap(0, 0, pixmap);
      fade.end();
      icon.addPixmap(muted, QIcon::Disabled, state);
    }
  }
  return icon;
}
} // namespace capture
