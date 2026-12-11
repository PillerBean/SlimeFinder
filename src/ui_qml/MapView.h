#pragma once

#include <QQuickPaintedItem>
#include <QPointer>
#include <QPointF>
#include <QImage>
#include <QColor>

#include "gui/widgets/MapPreviewWidget.h"

// Migration adapter: hosts the existing MapPreviewWidget's painter in QML.
// A later milestone can replace this with a native Qt Quick renderer; the QML
// interaction contract (pan/zoom/reset) is already exposed here.
class MapView : public QQuickPaintedItem {
    Q_OBJECT

public:
    explicit MapView(QQuickItem* parent = nullptr);

    void setMapWidget(MapPreviewWidget* widget);
    MapPreviewWidget* mapWidget() const { return m_widget; }

    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY backgroundColorChanged)
    Q_PROPERTY(bool frameReady READ frameReady NOTIFY frameReadyChanged)

    bool frameReady() const { return m_frameReady; }

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor& color);

    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();
    Q_INVOKABLE void resetView();

    void paint(QPainter* painter) override;
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    QPointer<MapPreviewWidget> m_widget;
    QPointF m_lastPos;
    bool m_dragging = false;
    QImage m_frame;
    QColor m_backgroundColor = QColor(24, 32, 26);
    bool m_frameReady = false;
    int m_renderCount = 0;

private:
    void rebuildFrame();

signals:
    void backgroundColorChanged();
    void frameReadyChanged();
};
