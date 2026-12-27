#include "desktop/widgets/cef/LinWidgetCanvasWidget.h"
#include "desktop/widgets/linwidget/WidgetManager.h"

#include <QPainter>
#include <QPaintEvent>
#include <QPointer>
#include <QDebug>

namespace LinCef {

static QPointer<QWidget> s_hostWidget;

void LinWidgetCanvasWidget::setHostWidget(QWidget* hostWidget)
{
    s_hostWidget = hostWidget;
}

QWidget* LinWidgetCanvasWidget::hostWidget()
{
    return s_hostWidget.data();
}

LinWidgetCanvasWidget::LinWidgetCanvasWidget(QWidget* parent)
    : QWidget(parent)
{
    // 不启用 NativeWindow 和 TranslucentBackground，避免在 Windows 桌面(WorkerW)下冲突导致 UpdateLayeredWindowIndirect 报错
    setFocusPolicy(Qt::NoFocus);
}

LinWidgetCanvasWidget::~LinWidgetCanvasWidget() = default;

void LinWidgetCanvasWidget::updateWidgetFrame(const QString& widgetId,
                                              const QRect& widgetGeometry,
                                              const QImage& image,
                                              const QVector<QRect>& dirtyRects)
{
    WidgetRenderBuffer& buffer = m_widgetBuffers[widgetId];
    buffer.geometry = widgetGeometry;
    buffer.imageBuffer = image;
    buffer.visible = true;

    // 直接通知 hostWidget 进行图层合成局部重绘
    if (dirtyRects.isEmpty()) {
        if (s_hostWidget) {
            s_hostWidget->update(widgetGeometry);
        } else {
            update(widgetGeometry);
        }
    } else if (dirtyRects.size() > 4 || widgetId.startsWith(QStringLiteral("wallpaper:"))) {
        QRect unionRect;
        for (const QRect& dirty : dirtyRects) {
            unionRect = unionRect.united(dirty);
        }
        const QRect translated = unionRect.translated(widgetGeometry.topLeft());
        if (s_hostWidget) {
            s_hostWidget->update(translated);
        } else {
            update(translated);
        }
    } else {
        for (const QRect& dirty : dirtyRects) {
            const QRect translatedDirty = dirty.translated(widgetGeometry.topLeft());
            if (s_hostWidget) {
                s_hostWidget->update(translatedDirty);
            } else {
                update(translatedDirty);
            }
        }
    }
}

void LinWidgetCanvasWidget::updateWidgetGeometry(const QString& widgetId, const QRect& widgetGeometry)
{
    auto it = m_widgetBuffers.find(widgetId);
    if (it == m_widgetBuffers.end()) {
        WidgetRenderBuffer& buffer = m_widgetBuffers[widgetId];
        buffer.geometry = widgetGeometry;
        buffer.visible = true;
        if (s_hostWidget) {
            s_hostWidget->update(widgetGeometry);
        } else {
            update(widgetGeometry);
        }
        return;
    }

    const QRect oldRect = it.value().geometry;
    if (oldRect == widgetGeometry) {
        return;
    }
    it.value().geometry = widgetGeometry;
    const QRect dirtyUnion = oldRect.isValid() ? oldRect.united(widgetGeometry) : widgetGeometry;
    if (s_hostWidget) {
        s_hostWidget->update(dirtyUnion);
    } else {
        update(dirtyUnion);
    }
}

QRect LinWidgetCanvasWidget::widgetGeometry(const QString& widgetId) const
{
    auto it = m_widgetBuffers.constFind(widgetId);
    if (it != m_widgetBuffers.constEnd()) {
        return it.value().geometry;
    }
    return QRect();
}

void LinWidgetCanvasWidget::removeWidgetFrame(const QString& widgetId)
{
    if (widgetId.isEmpty()) {
        return;
    }
    const QString target = widgetId.trimmed().toLower();
    QStringList keysToRemove;
    for (auto it = m_widgetBuffers.begin(); it != m_widgetBuffers.end(); ++it) {
        const QString key = it.key().trimmed().toLower();
        if (key == target ||
            key.startsWith(target + QLatin1Char(':')) ||
            (!target.isEmpty() && (key.endsWith(QLatin1Char(':') + target) || key.contains(QLatin1Char(':') + target + QLatin1Char(':'))))) {
            keysToRemove.append(it.key());
        }
    }
    if (keysToRemove.isEmpty() && m_widgetBuffers.contains(widgetId)) {
        keysToRemove.append(widgetId);
    }

    for (const QString& key : keysToRemove) {
        auto it = m_widgetBuffers.find(key);
        if (it != m_widgetBuffers.end()) {
            const QRect rectToClear = it.value().geometry;
            m_widgetBuffers.erase(it);
            if (s_hostWidget) {
                s_hostWidget->update(rectToClear.isValid() ? rectToClear : QRect(0, 0, 4000, 4000));
            } else {
                update(rectToClear.isValid() ? rectToClear : rect());
            }
        }
    }
}

void LinWidgetCanvasWidget::setWidgetVisible(const QString& widgetId, bool visible)
{
    auto it = m_widgetBuffers.find(widgetId);
    if (it != m_widgetBuffers.end() && it.value().visible != visible) {
        it.value().visible = visible;
        if (s_hostWidget) {
            s_hostWidget->update(it.value().geometry);
        } else {
            update(it.value().geometry);
        }
    }
}

void LinWidgetCanvasWidget::clearAllFrames()
{
    m_widgetBuffers.clear();
    if (s_hostWidget) {
        s_hostWidget->update();
    } else {
        update();
    }
}

bool LinWidgetCanvasWidget::hasWidgetAt(const QPoint& pos) const
{
    return !widgetAt(pos).isEmpty();
}

QString LinWidgetCanvasWidget::widgetAt(const QPoint& pos) const
{
    for (auto it = m_widgetBuffers.constBegin(); it != m_widgetBuffers.constEnd(); ++it) {
        const WidgetRenderBuffer& buf = it.value();
        if (!buf.visible || !buf.geometry.contains(pos)) {
            continue;
        }

        // 壁纸属于底层全屏画布，不作为普通局部小组件返回，由专属壁纸输入管道处理
        if (it.key().startsWith(QStringLiteral("wallpaper:"))) {
            continue;
        }

        // 针对普通小组件，如果点击位置的像素 Alpha 接近 0，则允许事件穿透给底层图标
        if (!buf.imageBuffer.isNull()) {
            const QPoint localPos = pos - buf.geometry.topLeft();
            const qreal dpr = buf.imageBuffer.devicePixelRatio();
            const int px = static_cast<int>(localPos.x() * (dpr > 0.0 ? dpr : 1.0));
            const int py = static_cast<int>(localPos.y() * (dpr > 0.0 ? dpr : 1.0));
            if (px >= 0 && px < buf.imageBuffer.width() &&
                py >= 0 && py < buf.imageBuffer.height()) {
                if (qAlpha(buf.imageBuffer.pixel(px, py)) < 10) {
                    continue; // 透明像素穿透
                }
            }
        }

        return it.key();
    }
    return QString();
}

void LinWidgetCanvasWidget::setShowBounds(bool show)
{
    if (m_showBounds != show) {
        m_showBounds = show;
        if (s_hostWidget) {
            s_hostWidget->update();
        } else {
            update();
        }
    }
}

void LinWidgetCanvasWidget::renderCanvas(QPainter& painter, const QRegion& clipRegion)
{
    if (m_widgetBuffers.isEmpty()) {
        return;
    }

    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QRect clipBoundingRect = clipRegion.boundingRect();

    auto drawClippedBuffer = [&](const WidgetRenderBuffer& buffer) {
        if (clipBoundingRect.isNull()) {
            painter.drawImage(buffer.geometry, buffer.imageBuffer);
            return;
        }
        const QRect targetRect = buffer.geometry.intersected(clipBoundingRect);
        if (targetRect.isEmpty()) {
            return;
        }
        if (targetRect == buffer.geometry) {
            painter.drawImage(buffer.geometry, buffer.imageBuffer);
            return;
        }
        const qreal scaleX = static_cast<qreal>(buffer.imageBuffer.width()) / qMax(1, buffer.geometry.width());
        const qreal scaleY = static_cast<qreal>(buffer.imageBuffer.height()) / qMax(1, buffer.geometry.height());
        const QRectF srcRect(
            (targetRect.left() - buffer.geometry.left()) * scaleX,
            (targetRect.top() - buffer.geometry.top()) * scaleY,
            targetRect.width() * scaleX,
            targetRect.height() * scaleY);
        painter.drawImage(QRectF(targetRect), buffer.imageBuffer, srcRect);
    };

    // 1. 最优先绘制壁纸图层（位于最底层，系统壁纸之上、普通组件之下）
    for (auto it = m_widgetBuffers.constBegin(); it != m_widgetBuffers.constEnd(); ++it) {
        if (!it.key().startsWith(QStringLiteral("wallpaper:"))) {
            continue;
        }
        const WidgetRenderBuffer& buffer = it.value();
        if (!buffer.visible || buffer.imageBuffer.isNull()) {
            continue;
        }
        if (clipBoundingRect.isNull() || buffer.geometry.intersects(clipBoundingRect)) {
            drawClippedBuffer(buffer);
        }
    }

    // 2. 绘制普通组件与默认页（位于上层）
    for (auto it = m_widgetBuffers.constBegin(); it != m_widgetBuffers.constEnd(); ++it) {
        if (it.key().startsWith(QStringLiteral("wallpaper:"))) {
            continue;
        }
        const WidgetRenderBuffer& buffer = it.value();
        if (!buffer.visible || buffer.imageBuffer.isNull()) {
            continue;
        }

        if (clipBoundingRect.isNull() || buffer.geometry.intersects(clipBoundingRect)) {
            drawClippedBuffer(buffer);

            if (m_showBounds) {
                painter.save();
                QPen pen(QColor(0, 180, 216), 2, Qt::DashLine);
                painter.setPen(pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(buffer.geometry.adjusted(0, 0, -1, -1));

                const QString tag = QStringLiteral("CEF OSR: %1").arg(it.key());
                QFont font = painter.font();
                font.setPixelSize(11);
                font.setBold(true);
                painter.setFont(font);

                QFontMetrics fm(font);
                const QRect tagRect(buffer.geometry.x(), buffer.geometry.y(), fm.horizontalAdvance(tag) + 12, fm.height() + 6);
                painter.fillRect(tagRect, QColor(0, 180, 216, 220));
                painter.setPen(Qt::white);
                painter.drawText(tagRect, Qt::AlignCenter, tag);
                painter.restore();
            }
        }
    }

    painter.restore();
}

void LinWidgetCanvasWidget::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
}

} // namespace LinCef
