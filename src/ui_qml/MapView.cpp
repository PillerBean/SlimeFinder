#include "MapView.h"

#include "gui/widgets/MapPreviewWidget.h"

#include <QPainter>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QTimer>

MapView::MapView(QQuickItem* parent) : QQuickPaintedItem(parent)
{
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setOpaquePainting(true);
    setAntialiasing(true);

    auto* refresh = new QTimer(this);
    refresh->setInterval(350);
    connect(refresh, &QTimer::timeout, this, [this]() {
        if (m_widget) update();
    });
    refresh->start();
}

void MapView::setMapWidget(MapPreviewWidget* widget)
{
    m_widget = widget;
    update();
}

void MapView::zoomIn()
{
    if (!m_widget) return;
    m_widget->zoomAt(1.22, QPoint(static_cast<int>(width() / 2), static_cast<int>(height() / 2)));
    update();
}

void MapView::zoomOut()
{
    if (!m_widget) return;
    m_widget->zoomAt(1.0 / 1.22, QPoint(static_cast<int>(width() / 2), static_cast<int>(height() / 2)));
    update();
}

void MapView::resetView()
{
    if (!m_widget) return;
    m_widget->resetView();
    update();
}

void MapView::paint(QPainter* painter)
{
    if (!m_widget) {
        painter->fillRect(QRectF(0, 0, width(), height()), Qt::transparent);
        return;
    }
    const QSize target = size().toSize();
    if (target.isEmpty()) return;
    if (m_widget->size() != target) m_widget->resize(target);

    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter widgetPainter(&image);
        m_widget->render(&widgetPainter, QPoint(), QRegion(),
                         QWidget::DrawWindowBackground | QWidget::DrawChildren);
    }
    painter->drawImage(QPoint(0, 0), image);
}

void MapView::mousePressEvent(QMouseEvent* event)
{
    if (!m_widget) return;
    if (event->button() == Qt::LeftButton) {
        m_dragging = true;
        m_lastPos = event->position();
        event->accept();
    }
}

void MapView::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_widget || !m_dragging) return;
    const QPointF delta = event->position() - m_lastPos;
    m_lastPos = event->position();
    const double scale = m_widget->pxPerBlock();
    if (scale > 0.0) {
        const QPointF c = m_widget->centerBlock();
        m_widget->setView(c.x() - delta.x() / scale, c.y() - delta.y() / scale, scale);
        update();
    }
    event->accept();
}

void MapView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        m_dragging = false;
        event->accept();
    }
}

void MapView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (!m_widget) return;
    m_widget->resetView();
    update();
    event->accept();
}

void MapView::wheelEvent(QWheelEvent* event)
{
    if (!m_widget) return;
    const double delta = event->angleDelta().y();
    if (delta == 0.0) return;
    const double factor = delta > 0 ? 1.18 : 1.0 / 1.18;
    m_widget->zoomAt(factor, event->position().toPoint());
    update();
    event->accept();
}
