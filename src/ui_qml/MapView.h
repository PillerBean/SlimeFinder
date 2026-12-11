#pragma once

#include <QQuickItem>
#include <QQuickImageProvider>
#include <QPointer>
#include <QPointF>
#include <QImage>
#include <QColor>
#include <QHash>
#include <QMutex>

#include "gui/widgets/MapPreviewWidget.h"

// Image provider used by the QML Image that displays the map.  Rendering the
// map into an Image avoids QQuickPaintedItem's transient FBO/texture geometry
// problems (black patches and one-frame offset after re-layout/theme changes).
class MapFrameProvider : public QQuickImageProvider {
public:
    MapFrameProvider();

    QImage requestImage(const QString& id, QSize* size, const QSize& requested) override;
    void setFrame(const QString& id, const QImage& image);

private:
    QHash<QString, QImage> m_frames;
    QStringList m_order;
    mutable QMutex m_mutex;
};

// Migration adapter: hosts the existing MapPreviewWidget's painter in QML.
class MapView : public QQuickItem {
    Q_OBJECT

public:
    explicit MapView(QQuickItem* parent = nullptr);

    static void setFrameProvider(MapFrameProvider* provider);

    void setMapWidget(MapPreviewWidget* widget);
    MapPreviewWidget* mapWidget() const { return m_widget; }

    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY backgroundColorChanged)
    Q_PROPERTY(bool frameReady READ frameReady NOTIFY frameReadyChanged)
    Q_PROPERTY(QString frameUrl READ frameUrl NOTIFY frameUrlChanged)

    bool frameReady() const { return m_frameReady; }
    QString frameUrl() const { return m_frameUrl; }

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor& color);

    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();
    Q_INVOKABLE void resetView();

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
    int m_revision = 0;
    QString m_frameUrl;

    static MapFrameProvider* s_provider;

    void rebuildFrame();
    bool isBlackFrame(const QImage& image) const;

signals:
    void backgroundColorChanged();
    void frameReadyChanged();
    void frameUrlChanged();
};
