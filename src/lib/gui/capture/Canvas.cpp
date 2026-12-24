// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "Canvas.h"
#include "ToolIcons.h"

#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QStandardPaths>
#include <QTimer>
#include <QWheelEvent>
#include <QWidgetAction>
#include <QWindow>
#include <array>
#include <cmath>

namespace capture {
void copyImage(const QImage &image)
{
  if (!image.isNull())
    QApplication::clipboard()->setImage(image);
}

static bool saveImage(QWidget *parent, const QImage &image)
{
  const auto path = QFileDialog::getSaveFileName(
      parent, "保存截图",
      QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) +
          QDateTime::currentDateTime().toString("/'DeskConnect-'yyyyMMdd-HHmmss'.png'"),
      "PNG (*.png)"
  );
  if (path.isEmpty())
    return false;
  if (image.save(path.endsWith(".png", Qt::CaseInsensitive) ? path : path + ".png", "PNG"))
    return true;
  QMessageBox::warning(parent, "DeskConnect", "无法保存图片，请检查目录写入权限。");
  return false;
}

class Pin final : public QWidget
{
  QImage image;
  QPoint offset;
  QSize original;
  QSize zoomBase;
  qreal scale = 1, targetScale = 1;
  QPointF anchor, fraction;
  bool anchored = false;
  QTimer zoomTimer;
  QElapsedTimer frameTime;

  void stopZoom()
  {
    zoomTimer.stop();
    targetScale = scale;
    anchored = false;
  }

  void advanceZoom()
  {
    // Coalesce wheel bursts without restarting an animation on every event.
    const auto elapsed = frameTime.restart();
    scale += (targetScale - scale) * (1.0 - std::exp(-elapsed / 32.0));
    if (std::abs(targetScale - scale) * qMax(zoomBase.width(), zoomBase.height()) < 0.4) {
      scale = targetScale;
      zoomTimer.stop();
    }
    // Use the original size and a fixed image point. Never feed rounded window
    // coordinates back into the next frame or move and resize separately.
    const QSize next = (zoomBase * scale).expandedTo(QSize(1, 1));
    const QPointF pivot(fraction.x() * next.width(), fraction.y() * next.height());
    const QRect bounds((anchor - pivot).toPoint(), next);
    if (bounds != geometry())
      setGeometry(bounds);
  }

public:
  Pin(QImage img, QPoint pos)
      : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
        image(std::move(img))
  {
    setAttribute(Qt::WA_DeleteOnClose);
    setAttribute(Qt::WA_QuitOnClose, false);
    setAttribute(Qt::WA_OpaquePaintEvent);
    auto *s = QGuiApplication::screenAt(pos);
    if (!s)
      s = QGuiApplication::primaryScreen();
    const auto area = s->availableGeometry();
    original = (image.size() / s->devicePixelRatio()).expandedTo(QSize(1, 1));
    auto size = original;
    if (size.width() > area.width() || size.height() > area.height())
      size.scale(area.size(), Qt::KeepAspectRatio);
    zoomBase = size.expandedTo(QSize(1, 1));
    resize(zoomBase);
    zoomTimer.setTimerType(Qt::PreciseTimer);
    zoomTimer.setInterval(qBound(8, qRound(1000.0 / qMax(60.0, s->refreshRate())), 16));
    connect(&zoomTimer, &QTimer::timeout, this, &Pin::advanceZoom);
    move(
        qBound(area.left(), pos.x(), area.right() - width() + 1),
        qBound(area.top(), pos.y(), area.bottom() - height() + 1)
    );
    setCursor(Qt::OpenHandCursor);
    setToolTip("拖动移动 · 滚轮缩放 · 右键菜单 · 双击关闭");
  }
  void paintEvent(QPaintEvent *) override
  {
    QPainter p(this);
    if (image.hasAlphaChannel())
      p.fillRect(rect(), palette().window());
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(rect(), image);
    p.setPen(QColor("#20c3ac"));
    p.drawRect(rect().adjusted(0, 0, -1, -1));
  }
  void wheelEvent(QWheelEvent *e) override
  {
    const qreal steps = e->pixelDelta().isNull() ? e->angleDelta().y() / 120.0 : e->pixelDelta().y() / 100.0;
    if (steps == 0 || e->buttons().testFlag(Qt::LeftButton)) {
      e->ignore();
      return;
    }
    e->accept();
    const qreal extent = qMax(zoomBase.width(), zoomBase.height());
    targetScale = qBound(qMin(1.0, 32.0 / extent), targetScale * std::pow(1.15, steps), 16384.0 / extent);
    if (!anchored || anchor != e->globalPosition()) {
      anchor = e->globalPosition();
      const auto local = anchor - geometry().topLeft();
      fraction = QPointF(local.x() / width(), local.y() / height());
      anchored = true;
    }
    if (!zoomTimer.isActive() && scale != targetScale) {
      frameTime.start();
      zoomTimer.start();
    }
  }
  void mousePressEvent(QMouseEvent *e) override
  {
    stopZoom();
    if (e->button() == Qt::LeftButton) {
      offset = e->globalPosition().toPoint() - pos();
      if (windowHandle() && QGuiApplication::platformName().startsWith("wayland"))
        windowHandle()->startSystemMove();
    } else if (e->button() == Qt::RightButton) {
      QMenu menu;
      menu.addAction("复制", [this] { copyImage(image); });
      menu.addAction("保存 PNG…", [this] { saveImage(this, image); });
      menu.addAction("恢复大小", [this] {
        zoomBase = original;
        scale = targetScale = 1;
        resize(original);
      });
      menu.addAction("关闭贴图", this, &QWidget::close);
      menu.exec(e->globalPosition().toPoint());
    }
  }
  void mouseMoveEvent(QMouseEvent *e) override
  {
    if ((e->buttons() & Qt::LeftButton) && !QGuiApplication::platformName().startsWith("wayland"))
      move(e->globalPosition().toPoint() - offset);
  }
  void mouseDoubleClickEvent(QMouseEvent *) override
  {
    close();
  }
  void keyPressEvent(QKeyEvent *e) override
  {
    if (e->matches(QKeySequence::Copy))
      copyImage(image);
    else if (e->matches(QKeySequence::Save))
      saveImage(this, image);
    else if (e->key() == Qt::Key_Escape)
      close();
  }
};

QWidget *pin(const QImage &image, QPoint position)
{
  if (image.isNull())
    return nullptr;
  auto *window = new Pin(image, position);
  window->show();
  return window;
}

Canvas::Canvas(QImage screen, QRect geometry)
    : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool),
      m_source(std::move(screen)),
      m_bar(new QWidget(this)),
      m_toolHint(new QLabel(this)),
      m_tools(new QButtonGroup(this)),
      m_sx(qreal(m_source.width()) / geometry.width()),
      m_sy(qreal(m_source.height()) / geometry.height())
{
  setAttribute(Qt::WA_DeleteOnClose);
  setAttribute(Qt::WA_QuitOnClose, false);
  setMouseTracking(true);
  m_source.setDevicePixelRatio(1);
  setGeometry(geometry);
  setCursor(Qt::CrossCursor);
  setFocusPolicy(Qt::StrongFocus);
  m_toolHint->setObjectName("snipToolHint");
  m_toolHint->setTextFormat(Qt::PlainText);
  m_toolHint->setAttribute(Qt::WA_TransparentForMouseEvents);
  m_toolHint->setStyleSheet("background:#171b23;color:#f4f7fc;border:1px solid #526073;"
                            "border-radius:5px;padding:4px 9px;font-size:13px;");
  m_toolHint->hide();
  m_bar->setObjectName("snipTools");
  m_bar->setCursor(Qt::ArrowCursor);
  m_bar->setStyleSheet("QWidget#snipTools{background:#202630;border:1px solid #495363;border-radius:10px;}"
                       "QPushButton{background:transparent;border:0;padding:0;border-radius:6px;}"
                       "QPushButton:hover{background:#384350;}"
                       "QPushButton:checked{background:#164d46;}"
                       "QPushButton:pressed{background:#485766;}"
                       "QPushButton#copy{background:#53e1b2;}"
                       "QPushButton#copy:hover{background:#86f6ce;}"
                       "QPushButton#cancel:hover{background:#562f39;}");
  auto *grid = new QGridLayout(m_bar);
  grid->setContentsMargins(6, 6, 6, 6);
  grid->setSpacing(2);
  const bool compact = geometry.width() < 625;
  const int side = compact ? qBound(22, (geometry.width() - 36) / 8, 34) : 34;
  int row = 0, col = 0;
  auto divider = [&] {
    auto *v = new QWidget(m_bar);
    v->setFixedSize(1, 18);
    v->setStyleSheet("background:#53606e;");
    grid->setColumnMinimumWidth(col, 11);
    grid->addWidget(v, row, col++, Qt::AlignCenter);
  };
  auto button = [&](Glyph glyph, QString label, QString shortcut = QString()) {
    auto *b = new QPushButton(m_bar);
    b->setFixedSize(side, side);
    b->setFocusPolicy(Qt::NoFocus);
    b->setCursor(Qt::PointingHandCursor);
    b->setIconSize(QSize(qMin(side - 4, 22), qMin(side - 4, 22)));
    b->setIcon(toolIcon(glyph));
    b->setAccessibleName(label);
    b->setToolTip(shortcut.isEmpty() ? label : label + "   " + shortcut);
    b->installEventFilter(this);
    grid->addWidget(b, row, col++, Qt::AlignCenter);
    return b;
  };
  auto tool = [&](Tool id, Glyph glyph, const QString &label) {
    auto *b = button(glyph, label);
    b->setCheckable(id != Select);
    m_tools->addButton(b, id);
  };
  tool(Select, Glyph::Reselect, "重新框选");
  tool(Box, Glyph::Rectangle, "矩形");
  tool(Oval, Glyph::Ellipse, "椭圆");
  tool(Arrow, Glyph::Arrow, "箭头");
  tool(Line, Glyph::Line, "直线");
  tool(Pen, Glyph::Pencil, "画笔");
  tool(Mosaic, Glyph::Mosaic, "马赛克");
  tool(Text, Glyph::Text, "文字");
  connect(m_tools, &QButtonGroup::idClicked, this, [this](int id) {
    if (id == Select)
      reset();
    else
      choose(Tool(id));
  });
  if (compact) {
    row = 1;
    col = 0;
  } else
    divider();
  auto *color = button(Glyph::Color, "标注颜色");
  color->setIcon(toolIcon(Glyph::Color, m_color));
  connect(color, &QPushButton::clicked, this, [this, color] {
    const auto c = QColorDialog::getColor(m_color, this, "标注颜色");
    if (c.isValid()) {
      m_color = c;
      color->setIcon(toolIcon(Glyph::Color, c));
    }
  });
  auto *stroke = button(Glyph::Stroke, "线宽、文字和马赛克大小");
  connect(stroke, &QPushButton::clicked, this, [this, stroke] {
    QMenu menu(this);
    auto *action = new QWidgetAction(&menu);
    auto *panel = new QWidget;
    auto *layout = new QHBoxLayout(panel);
    auto *slider = new QSlider(Qt::Horizontal, panel);
    slider->setRange(1, 14);
    slider->setValue(m_width);
    slider->setMinimumWidth(136);
    auto *value = new QLabel(QString::number(m_width) + " px", panel);
    value->setMinimumWidth(44);
    layout->addWidget(slider);
    layout->addWidget(value);
    connect(slider, &QSlider::valueChanged, panel, [this, value](int n) {
      m_width = n;
      value->setText(QString::number(n) + " px");
    });
    action->setDefaultWidget(panel);
    menu.addAction(action);
    menu.exec(stroke->mapToGlobal(QPoint(0, stroke->height() + 6)));
  });
  if (!compact)
    divider();
  m_undo = button(Glyph::Undo, "撤销", "Ctrl+Z");
  m_redoButton = button(Glyph::Redo, "重做", QKeySequence(QKeySequence::Redo).toString(QKeySequence::NativeText));
  connect(m_undo, &QPushButton::clicked, this, [this] { undo(); });
  connect(m_redoButton, &QPushButton::clicked, this, [this] { undo(true); });
  if (!compact)
    divider();
  connect(button(Glyph::Pin, "贴到屏幕", "P"), &QPushButton::clicked, this, [this] { finish(true); });
  connect(button(Glyph::Save, "保存 PNG", "Ctrl+S"), &QPushButton::clicked, this, [this] {
    if (saveImage(this, result()))
      close();
  });
  if (!compact)
    divider();
  auto *cancel = button(Glyph::Cancel, "取消", "Esc");
  cancel->setObjectName("cancel");
  connect(cancel, &QPushButton::clicked, this, &QWidget::close);
  auto *copy = button(Glyph::Copy, "完成并复制", "Enter");
  copy->setObjectName("copy");
  connect(copy, &QPushButton::clicked, this, [this] { finish(false); });
  m_bar->setToolTip("Ctrl+Z 撤销 · 空格隐藏或显示工具栏 · Enter 复制 · P 贴图 · Esc 退出");
  m_bar->adjustSize();
  m_bar->hide();
}

bool Canvas::eventFilter(QObject *watched, QEvent *event)
{
  // Only toolbar buttons install this filter. Keep the hint inside the frozen
  // canvas so it also works on displays with different scaling factors.
  switch (event->type()) {
  case QEvent::Enter: {
    auto *button = qobject_cast<QPushButton *>(watched);
    if (!button || !button->isVisible())
      break;
    m_toolHint->setText(button->toolTip());
    m_toolHint->adjustSize();
    const int x = button->mapTo(this, button->rect().center()).x() - m_toolHint->width() / 2;
    int y = m_bar->geometry().bottom() + 7;
    if (y + m_toolHint->height() > height())
      y = m_bar->y() - m_toolHint->height() - 6;
    m_toolHint->move(qBound(0, x, qMax(0, width() - m_toolHint->width())), qMax(0, y));
    m_toolHint->raise();
    m_toolHint->show();
    break;
  }
  case QEvent::Hide:
  case QEvent::Leave:
  case QEvent::MouseButtonPress:
    m_toolHint->hide();
    break;
  case QEvent::ToolTip:
    // Suppress Qt's delayed second tooltip.
    return true;
  default:
    break;
  }
  return QWidget::eventFilter(watched, event);
}

namespace {
struct Grip
{
  QPoint center;
  Qt::Edges edges;
};

std::array<Grip, 8> grips(QRect r, QRect screen)
{
  // Keep the circles visible even for a full-screen selection.
  const int l = qMax(r.left(), 5), t = qMax(r.top(), 5);
  const int h = qMin(r.right(), screen.right() - 5), b = qMin(r.bottom(), screen.bottom() - 5);
  const auto c = r.center();
  return {{
      {{l, t}, Qt::LeftEdge | Qt::TopEdge},
      {{h, t}, Qt::RightEdge | Qt::TopEdge},
      {{h, b}, Qt::RightEdge | Qt::BottomEdge},
      {{l, b}, Qt::LeftEdge | Qt::BottomEdge},
      {{l, c.y()}, Qt::LeftEdge},
      {{h, c.y()}, Qt::RightEdge},
      {{c.x(), t}, Qt::TopEdge},
      {{c.x(), b}, Qt::BottomEdge},
  }};
}
} // namespace

Qt::Edges Canvas::handleAt(QPoint pos) const
{
  if (m_image.isNull())
    return {};
  Qt::Edges hit;
  int best = 9 * 9 + 1;
  for (const auto &grip : grips(m_selection, rect())) {
    const auto delta = pos - grip.center;
    const int distance = QPoint::dotProduct(delta, delta);
    if (distance < best) {
      best = distance;
      hit = grip.edges;
    }
  }
  return hit;
}

void Canvas::updateCursor(QPoint pos)
{
  const auto edges = handleAt(pos);
  auto shape = m_tool == Text ? Qt::IBeamCursor : Qt::CrossCursor;
  if (edges == Qt::LeftEdge || edges == Qt::RightEdge)
    shape = Qt::SizeHorCursor;
  else if (edges == Qt::TopEdge || edges == Qt::BottomEdge)
    shape = Qt::SizeVerCursor;
  else if (edges)
    shape = edges.testFlag(Qt::LeftEdge) == edges.testFlag(Qt::TopEdge) ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor;
  if (cursor().shape() != shape)
    setCursor(shape);
}

QRect Canvas::pixelRect(QRect area) const
{
  return QTransform::fromScale(m_sx, m_sy).mapRect(QRectF(area)).toAlignedRect().intersected(m_source.rect());
}

void Canvas::choose(Tool tool)
{
  m_tool = tool;
  m_tools->button(int(tool))->setChecked(true);
  setCursor(tool == Text ? Qt::IBeamCursor : Qt::CrossCursor);
}
void Canvas::showTools()
{
  updateHistoryButtons();
  m_bar->adjustSize();
  const int below = m_selection.bottom() + 10;
  int top = below + m_bar->height() <= height() ? below : m_selection.top() - m_bar->height() - 8;
  if (top < 0)
    top = height() - m_bar->height() - 8;
  m_bar->move(qBound(0, m_selection.right() - m_bar->width() + 1, qMax(0, width() - m_bar->width())), qMax(0, top));
  m_bar->show();
}
void Canvas::setWindowTargets(QList<QRect> targets, QPoint cursor)
{
  m_targets = std::move(targets);
  m_hover = targetAt(cursor);
  update();
}

QRect Canvas::targetAt(QPoint pos) const
{
  // Front to back. Only snap outside an edge when the pointer is over empty desktop.
  QRect nearby;
  for (const auto &target : m_targets) {
    if (target.contains(pos))
      return target.intersected(rect());
    if (nearby.isEmpty() && target.adjusted(-5, -5, 5, 5).contains(pos))
      nearby = target.intersected(rect());
  }
  return nearby;
}

void Canvas::reset()
{
  m_marks.clear();
  m_redo.clear();
  m_image = {};
  m_pixels = {};
  m_selection = {};
  m_hover = targetAt(mapFromGlobal(QCursor::pos()));
  m_dragging = false;
  m_bar->hide();
  choose(Select);
  update();
}
QPoint Canvas::bounded(QPoint pos) const
{
  auto r = m_tool == Select ? rect() : m_selection;
  return {qBound(r.left(), pos.x(), r.right()), qBound(r.top(), pos.y(), r.bottom())};
}
void Canvas::mousePressEvent(QMouseEvent *e)
{
  if (e->button() == Qt::RightButton) {
    if (m_resizeEdges) {
      m_resizeEdges = {};
      m_dragging = false;
      if (m_restoreBar)
        showTools();
      updateCursor(e->pos());
      update();
      return;
    }
    if (m_selection.isEmpty())
      close();
    else
      reset();
    return;
  }
  if (e->button() != Qt::LeftButton || m_dragging)
    return;
  m_resizeEdges = handleAt(e->pos());
  if (m_resizeEdges) {
    m_start = e->pos();
    m_resizeArea = m_selection;
    m_restoreBar = m_bar->isVisible();
    m_bar->hide();
    m_dragging = true;
    updateCursor(m_start);
    return;
  }
  if (m_tool != Select && !m_selection.contains(e->pos()))
    return;
  m_start = bounded(e->pos());
  if (m_tool == Select) {
    m_hover = targetAt(m_start);
    m_selection = m_hover.isEmpty() ? QRect(m_start, m_start) : m_hover;
  } else {
    m_preview = {m_tool, {QPointF(m_start), QPointF(m_start)}, m_color, m_width, {}};
    if (m_tool == Text) {
      m_preview.points.last() = m_selection.bottomRight() + QPoint(1, 1);
      m_preview.text = QInputDialog::getMultiLineText(this, "标注文字", "输入文字");
      if (!m_preview.text.isEmpty()) {
        apply(m_preview);
        m_marks.append(m_preview);
        m_redo.clear();
        updateHistoryButtons();
        update();
      }
      return;
    }
  }
  m_dragging = true;
  m_bar->hide();
  update();
}
void Canvas::mouseMoveEvent(QMouseEvent *e)
{
  if (!m_dragging) {
    updateCursor(e->pos());
    if (m_tool == Select) {
      const auto next = targetAt(e->pos());
      if (next != m_hover) {
        m_hover = next;
        update();
      }
    }
    return;
  }
  if (m_resizeEdges) {
    const auto d = e->pos() - m_start;
    auto &r = m_resizeArea;
    if (m_resizeEdges & Qt::LeftEdge)
      r.setLeft(qBound(0, m_selection.left() + d.x(), r.right() - 1));
    if (m_resizeEdges & Qt::RightEdge)
      r.setRight(qBound(r.left() + 1, m_selection.right() + d.x(), width() - 1));
    if (m_resizeEdges & Qt::TopEdge)
      r.setTop(qBound(0, m_selection.top() + d.y(), r.bottom() - 1));
    if (m_resizeEdges & Qt::BottomEdge)
      r.setBottom(qBound(r.top() + 1, m_selection.bottom() + d.y(), height() - 1));
    update();
    return;
  }
  const auto end = bounded(e->pos());
  if (m_tool == Select) {
    if (!m_hover.isEmpty() && (m_start - end).manhattanLength() < QApplication::startDragDistance())
      return;
    m_hover = {};
    m_selection = QRect(m_start, end).normalized();
  } else if (m_tool == Pen)
    m_preview.points.append(end);
  else
    m_preview.points.last() = end;
  update();
}
void Canvas::mouseReleaseEvent(QMouseEvent *e)
{
  if (!m_dragging || e->button() != Qt::LeftButton)
    return;
  mouseMoveEvent(e);
  m_dragging = false;
  if (m_resizeEdges) {
    m_resizeEdges = {};
    if (m_selection != m_resizeArea) {
      m_selection = m_resizeArea;
      m_pixels = pixelRect(m_selection);
      rebuild();
    }
    if (m_restoreBar)
      showTools();
    updateCursor(e->pos());
    update();
    return;
  }
  if (m_tool == Select) {
    if (m_selection.width() < 2 || m_selection.height() < 2) {
      reset();
      return;
    }
    m_hover = {};
    m_pixels = pixelRect(m_selection);
    rebuild();
    choose(Arrow);
  } else {
    apply(m_preview);
    m_marks.append(m_preview);
    m_redo.clear();
  }
  showTools();
  update();
}
void Canvas::mouseDoubleClickEvent(QMouseEvent *e)
{
  if (handleAt(e->pos())) {
    mousePressEvent(e);
    return;
  }
  if (e->button() == Qt::LeftButton && m_selection.contains(e->pos()) && !m_image.isNull()) {
    m_dragging = false;
    finish(false);
  }
}

void Canvas::draw(QPainter &p, const Mark &mark) const
{
  const auto &points = mark.points;
  const auto a = points.first(), b = points.last();
  const QRectF r = QRectF(a, b).normalized();
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(mark.color, mark.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  switch (mark.tool) {
  case Pen:
    p.drawPolyline(points);
    break;
  case Line:
    p.drawLine(a, b);
    break;
  case Box:
    p.drawRect(r);
    break;
  case Oval:
    p.drawEllipse(r);
    break;
  case Arrow: {
    const auto d = b - a;
    const auto len = std::hypot(d.x(), d.y());
    if (len < 1)
      break;
    const auto v = d / len * qMin(len, 10. + mark.width * 2.5);
    const QPointF n(-v.y() * .42, v.x() * .42);
    p.drawLine(a, b - v * .7);
    p.setBrush(mark.color);
    p.setPen(Qt::NoPen);
    p.drawPolygon(QPolygonF{b, b - v + n, b - v - n});
    break;
  }
  case Text: {
    auto f = p.font();
    f.setPixelSize(13 + mark.width * 3);
    f.setBold(true);
    p.setFont(f);
    p.drawText(r, Qt::TextWrapAnywhere, mark.text);
    break;
  }
  case Mosaic:
    p.fillRect(r, QColor(55, 75, 95, 170));
    p.drawRect(r);
    break;
  default:
    break;
  }
}
void Canvas::apply(const Mark &mark)
{
  if (mark.tool == Mosaic) {
    auto region = QRectF(mark.points.first(), mark.points.last()).normalized().translated(-m_selection.topLeft());
    auto px = QTransform::fromScale(m_sx, m_sy).mapRect(region).toAlignedRect().intersected(m_image.rect());
    if (px.isEmpty())
      return;
    int cell = qMax(2, qRound((6 + mark.width * 3) * m_sx));
    auto small = m_image.copy(px).scaled(
        qMax(1, px.width() / cell), qMax(1, px.height() / cell), Qt::IgnoreAspectRatio, Qt::SmoothTransformation
    );
    QPainter p(&m_image);
    p.drawImage(px, small);
  } else {
    QPainter p(&m_image);
    p.scale(m_sx, m_sy);
    p.translate(-m_selection.topLeft());
    draw(p, mark);
  }
}
void Canvas::rebuild()
{
  m_image = m_source.copy(m_pixels).convertToFormat(QImage::Format_ARGB32_Premultiplied);
  for (const auto &m : std::as_const(m_marks))
    apply(m);
}
void Canvas::updateHistoryButtons()
{
  m_undo->setEnabled(!m_marks.isEmpty());
  m_redoButton->setEnabled(!m_redo.isEmpty());
}
void Canvas::undo(bool redo)
{
  if (m_dragging)
    return;
  auto &from = redo ? m_redo : m_marks;
  auto &to = redo ? m_marks : m_redo;
  if (!from.isEmpty()) {
    to.append(from.takeLast());
    rebuild();
    updateHistoryButtons();
    update();
  }
}
QImage Canvas::result() const
{
  return m_image;
}
void Canvas::finish(bool asPin)
{
  if (m_dragging || m_image.isNull())
    return;
  if (asPin)
    pin(result(), mapToGlobal(m_selection.topLeft()));
  else
    copyImage(result());
  close();
}
void Canvas::keyPressEvent(QKeyEvent *e)
{
  if (e->key() == Qt::Key_Escape) {
    close();
    return;
  }
  if (m_dragging)
    return;
  if (e->matches(QKeySequence::SelectAll)) {
    reset();
    m_selection = rect();
    m_pixels = m_source.rect();
    rebuild();
    choose(Arrow);
    showTools();
    update();
    return;
  }
  if (m_image.isNull())
    return;
  if (e->matches(QKeySequence::Undo))
    undo();
  else if (e->matches(QKeySequence::Redo))
    undo(true);
  else if (e->matches(QKeySequence::Save)) {
    if (saveImage(this, result()))
      close();
  } else if (e->matches(QKeySequence::Copy) || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)
    finish(false);
  else if (e->key() == Qt::Key_P)
    finish(true);
  else if (e->key() == Qt::Key_Space)
    m_bar->setVisible(!m_bar->isVisible());
}
void Canvas::paintEvent(QPaintEvent *)
{
  QPainter p(this);
  p.drawImage(rect(), m_source);
  p.fillRect(rect(), QColor(4, 12, 22, 125));
  const bool preview = m_selection.isEmpty();
  const auto area = m_resizeEdges ? m_resizeArea : (preview ? m_hover : m_selection);
  if (area.isEmpty()) {
    const QRect hint((width() - 414) / 2, 32, 414, 40);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#182635"));
    p.drawRoundedRect(hint, 10, 10);
    p.setPen(Qt::white);
    p.drawText(hint, Qt::AlignCenter, "拖动框选   ·   Ctrl+A 全屏   ·   Esc 取消");
    return;
  }
  p.save();
  p.setClipRect(area);
  if (m_image.isNull() || m_resizeEdges)
    p.drawImage(rect(), m_source);
  if (!m_image.isNull())
    p.drawImage(m_selection, m_image);
  if (m_dragging && !m_resizeEdges && m_tool != Select)
    draw(p, m_preview);
  p.restore();
  p.setPen(QPen(QColor("#30e7c8"), 2, preview ? Qt::DashLine : Qt::SolidLine));
  p.drawRect(area.adjusted(1, 1, -1, -1));
  if (preview) {
    const QRect tip((width() - 320) / 2, 32, 320, 32);
    p.fillRect(tip, QColor("#182635"));
    p.setPen(Qt::white);
    p.drawText(tip, Qt::AlignCenter, "单击选中窗口   ·   拖动截取局部");
  }
  const auto size = pixelRect(area).size();
  const QRect badge(qBound(0, area.left(), qMax(0, width() - 126)), qMax(0, area.top() - 29), 126, 25);
  p.fillRect(badge, QColor("#182635"));
  p.setPen(Qt::white);
  p.drawText(badge, Qt::AlignCenter, QString("%1 × %2").arg(size.width()).arg(size.height()));
  if (!m_image.isNull()) {
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor("#086d65"), 1.5));
    for (const auto &grip : grips(area, rect())) {
      p.setBrush(grip.edges == m_resizeEdges ? QColor("#30e7c8") : QColor("#ffffff"));
      p.drawEllipse(grip.center, 4, 4);
    }
  }
}
} // namespace capture
