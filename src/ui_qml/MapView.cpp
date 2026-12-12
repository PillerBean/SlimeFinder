#include "MapView.h"

#include "gui/widgets/MapPreviewWidget.h"

#include <QPainter>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QTimer>
#include <QMutexLocker>

MapFrameProvider::MapFrameProvider()
    : QQuickImageProvider(QQuickImageProvider::Image)
{
}

QImage MapFrameProvider::requestImage(const QString& id, QSize* size, const QSize& requested)
{
    QMutexLocker lock(&m_mutex);
    QImage image = m_frames.value(id);
    if (size) *size = image.size();
    if (!image.isNull() && requested.isValid() && !requested.isEmpty())
        image = image.scaled(requested, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return image;
}

void MapFrameProvider::setFrame(const QString& id, const QImage& image)
{
    QMutexLocker lock(&m_mutex);
    m_frames.insert(id, image);
    m_order.append(id);
    // Keep only the last few frames: the QML Image may still reference the
    // previous one while the scene graph is updating.
    constexpr int kKeep = 3;
    while (m_order.size() > kKeep) {
        const QString old = m_order.takeFirst();
        m_frames.remove(old);
    }
}

MapFrameProvider* MapView::s_provider = nullptr;

MapView::MapView(QQuickItem* parent) : QQuickItem(parent)
{
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);

    auto* refresh = new QTimer(this);
    refresh->setInterval(220);
    connect(refresh, &QTimer::timeout, this, [this]() { rebuildFrame(); });
    refresh->start();
}

void MapView::setFrameProvider(MapFrameProvider* provider)
{
    s_provider = provider;
}

void MapView::setMapWidget(MapPreviewWidget* widget)
{
    m_widget = widget;
    if (m_widget) {
        m_widget->setShowMapOverlays(false, false);
        m_widget->resetView();
    }
    m_frameReady = false;
    m_renderCount = 0;
    emit frameReadyChanged();
    rebuildFrame();
}

void MapView::rebuildFrame()
{
    if (!m_widget || !s_provider) return;
    const QSize target = size().toSize();
    if (target.isEmpty()) return;
    if (m_widget->size() != target) m_widget->resize(target);
    // The hidden legacy window re-lays out its map panel while the theme is
    // being applied and can override the resize for a short period.  Rendering
    // in that state produces a frame where only the old top-left area is drawn
    // and the remainder stays unfilled (the "black block" symptom).  Never
    // accept such a frame; wait for the widget to settle at the target size.
    if (m_widget->size() != target) {
        QTimer::singleShot(60, this, [this]() { if (m_widget) rebuildFrame(); });
        return;
    }

    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    image.fill(m_backgroundColor);
    {
        QPainter widgetPainter(&image);
        m_widget->render(&widgetPainter, QPoint(), QRegion(),
                         QWidget::DrawWindowBackground | QWidget::DrawChildren);
    }

    if (m_widget->size() != target) {
        QTimer::singleShot(60, this, [this]() { if (m_widget) rebuildFrame(); });
        return;
    }
    // Reject transient frames with large unfilled/black patches (unloaded map
    // tiles) instead of flashing them through the QML Image.
    if (isBlackFrame(image)) {
        QTimer::singleShot(140, this, [this]() { if (m_widget) rebuildFrame(); });
        return;
    }

    m_frame = image;
    ++m_renderCount;
    const QString id = QStringLiteral("frame-%1").arg(++m_revision);
    s_provider->setFrame(id, image);
    m_frameUrl = QStringLiteral("image://mapframe/") + id;
    emit frameUrlChanged();

    if (!m_frameReady && m_renderCount >= 3) {
        m_frameReady = true;
        emit frameReadyChanged();
    }
    if (m_renderCount == 1 || m_renderCount == 2) {
        QTimer::singleShot(110, this, [this]() { if (m_widget) rebuildFrame(); });
    }
}

bool MapView::isBlackFrame(const QImage& image) const
{
    int samples = 0;
    int black = 0;
    for (int y = 0; y < image.height(); y += 12) {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x += 12) {
            ++samples;
            const QRgb c = line[x];
            if (qRed(c) < 8 && qGreen(c) < 8 && qBlue(c) < 8) ++black;
        }
    }
    return samples > 0 && black > samples / 20;
}

void MapView::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() == oldGeometry.size()) return;
    m_frameReady = false;
    m_renderCount = 0;
    emit frameReadyChanged();
    rebuildFrame();
}

void MapView::setBackgroundColor(const QColor& color)
{
    if (!color.isValid() || color == m_backgroundColor) return;
    m_backgroundColor = color;
    emit backgroundColorChanged();
    rebuildFrame();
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
