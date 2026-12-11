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
    setOpaquePainting(false);
    setAntialiasing(true);
    // Image render target avoids driver/FBO artifacts (black tiles) when the map
    // item is recreated or transformed during page transitions.
    setRenderTarget(QQuickPaintedItem::Image);

    auto* refresh = new QTimer(this);
    refresh->setInterval(220);
    connect(refresh, &QTimer::timeout, this, [this]() { rebuildFrame(); });
    refresh->start();
}

void MapView::setMapWidget(MapPreviewWidget* widget)
{
    m_widget = widget;
    if (m_widget) {
        m_widget->setShowMapOverlays(false, false);
        // Re-created QML map pages must start from a deterministic camera; otherwise
        // a stale widget center can make the first frame appear shifted.
        m_widget->resetView();
    }
    rebuildFrame();
}

void MapView::rebuildFrame()
{
    if (!m_widget) return;
    const QSize target = size().toSize();
    if (target.isEmpty()) return;
    if (m_widget->size() != target) m_widget->resize(target);

    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    image.fill(m_backgroundColor);
    {
        QPainter widgetPainter(&image);
        m_widget->render(&widgetPainter, QPoint(), QRegion(),
                         QWidget::DrawWindowBackground | QWidget::DrawChildren);
    }
    // Reject transient frames with large pure-black patches (unloaded tile areas
    // while the hidden map widget is warming up). Keep the previous good frame.
    int samples = 0, black = 0;
    for (int y = 0; y < image.height(); y += 12) {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x += 12) {
            ++samples;
            const QRgb c = line[x];
            if (qRed(c) < 8 && qGreen(c) < 8 && qBlue(c) < 8) ++black;
        }
    }
    if (samples > 0 && black > samples / 20) {
        QTimer::singleShot(140, this, [this]() { if (m_widget) rebuildFrame(); });
        return;
    }
    m_frame = image;
    ++m_renderCount;
    if (!m_frameReady && m_renderCount >= 3) {
        m_frameReady = true;
        emit frameReadyChanged();
    }
    if (m_renderCount == 1 || m_renderCount == 2) {
        // Warm up several frames after a page reload: the map's tile/cache layers
        // can still be incomplete on the first paint, which used to show black
        // patches through the QML item.
        QTimer::singleShot(110, this, [this]() { if (m_widget) rebuildFrame(); });
    }
    update();
}

void MapView::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() == oldGeometry.size()) return;
    // The first frame can be produced while the QML layout is still settling.
    // Invalidate it so a wrong-sized/offset frame is never stretched into view.
    m_frameReady = false;
    m_renderCount = 0;
    rebuildFrame();
}

void MapView::paint(QPainter* painter)
{
    if (m_frame.isNull()) {
        painter->fillRect(QRectF(0, 0, width(), height()), m_backgroundColor);
        return;
    }
    painter->drawImage(QRectF(0, 0, width(), height()), m_frame);
}

void MapView::setBackgroundColor(const QColor& color)
{
    if (!color.isValid() || color == m_backgroundColor) return;
    m_backgroundColor = color;
    emit backgroundColorChanged();
    update();
}

void MapView::zoomIn()
{
    if (!m_widget) return;
    m_widget->zoomAt(1.22, QPoint(static_cast<int>(width() / 2), static_cast<int>(height() / 2)));
    rebuildFrame();
}

void MapView::zoomOut()
{
    if (!m_widget) return;
    m_widget->zoomAt(1.0 / 1.22, QPoint(static_cast<int>(width() / 2), static_cast<int>(height() / 2)));
    rebuildFrame();
}

void MapView::resetView()
{
    if (!m_widget) return;
    m_widget->resetView();
    rebuildFrame();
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
        rebuildFrame();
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
    resetView();
    event->accept();
}

void MapView::wheelEvent(QWheelEvent* event)
{
    if (!m_widget) return;
    const double delta = event->angleDelta().y();
    if (delta == 0.0) return;
    const double factor = delta > 0 ? 1.18 : 1.0 / 1.18;
    m_widget->zoomAt(factor, event->position().toPoint());
    rebuildFrame();
    event->accept();
}
