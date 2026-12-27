#include "desktop/widgets/cef/CefOsrRenderHandler.h"
#include <QGuiApplication>
#include <QScreen>
#include <QDebug>
#include <cstring>

namespace LinCef {

#ifdef LINDESK_HAS_CEF

CefOsrRenderHandler::CefOsrRenderHandler(QString widgetId, int width, int height, QObject* parent)
    : QObject(parent)
    , m_widgetId(std::move(widgetId))
    , m_width(qMax(1, width))
    , m_height(qMax(1, height))
{
}

void CefOsrRenderHandler::resize(int width, int height)
{
    m_width = qMax(1, width);
    m_height = qMax(1, height);
}

bool CefOsrRenderHandler::GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& screen_info)
{
    Q_UNUSED(browser);
    float dpr = 1.0f;
    if (QScreen* screen = QGuiApplication::primaryScreen()) {
        dpr = static_cast<float>(screen->devicePixelRatio());
    }
    screen_info.device_scale_factor = dpr;
    screen_info.rect.x = 0;
    screen_info.rect.y = 0;
    screen_info.rect.width = m_width;
    screen_info.rect.height = m_height;
    screen_info.available_rect = screen_info.rect;
    return true;
}

void CefOsrRenderHandler::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect)
{
    Q_UNUSED(browser);
    rect.Set(0, 0, m_width, m_height);
}

void CefOsrRenderHandler::OnPaint(CefRefPtr<CefBrowser> browser,
                                  PaintElementType type,
                                  const RectList& dirtyRects,
                                  const void* buffer,
                                  int width,
                                  int height)
{
    Q_UNUSED(browser);
    if (type != PET_VIEW || !buffer || width <= 0 || height <= 0) {
        return;
    }

    float dpr = 1.0f;
    if (QScreen* screen = QGuiApplication::primaryScreen()) {
        dpr = static_cast<float>(screen->devicePixelRatio());
    }

    const int stride = width * 4;
    const auto* srcBytes = static_cast<const uchar*>(buffer);

    const bool needFullRealloc =
        m_backingStore.isNull() ||
        m_backingStore.width() != width ||
        m_backingStore.height() != height ||
        m_backingStore.format() != QImage::Format_ARGB32_Premultiplied;

    QVector<QRect> qtDirtyRects;
    qtDirtyRects.reserve(static_cast<int>(dirtyRects.size()));

    if (needFullRealloc) {
        m_backingStore = QImage(width, height, QImage::Format_ARGB32_Premultiplied);
        if (dpr > 0.0f) {
            m_backingStore.setDevicePixelRatio(dpr);
        }
        std::memcpy(m_backingStore.bits(), srcBytes, static_cast<size_t>(stride) * static_cast<size_t>(height));
        for (const auto& r : dirtyRects) {
            qtDirtyRects.append(QRect(r.x, r.y, r.width, r.height));
        }
    } else {
        if (dpr > 0.0f && !qFuzzyCompare(static_cast<float>(m_backingStore.devicePixelRatio()), dpr)) {
            m_backingStore.setDevicePixelRatio(dpr);
        }

        // Direct in-place update on the UI thread avoids QImage::detach() full-frame reallocation/copy.
        uchar* dstBytes = const_cast<uchar*>(m_backingStore.constBits());
        const qint64 totalPixels = static_cast<qint64>(width) * static_cast<qint64>(height);
        qint64 dirtyPixels = 0;

        for (const auto& r : dirtyRects) {
            const int x0 = qBound(0, r.x, width);
            const int y0 = qBound(0, r.y, height);
            const int x1 = qBound(x0, r.x + r.width, width);
            const int y1 = qBound(y0, r.y + r.height, height);
            if (x1 > x0 && y1 > y0) {
                qtDirtyRects.append(QRect(x0, y0, x1 - x0, y1 - y0));
                dirtyPixels += static_cast<qint64>(x1 - x0) * static_cast<qint64>(y1 - y0);
            }
        }

        if (qtDirtyRects.isEmpty() || dirtyPixels * 4 >= totalPixels * 3) {
            std::memcpy(dstBytes, srcBytes, static_cast<size_t>(stride) * static_cast<size_t>(height));
        } else {
            for (const QRect& r : qtDirtyRects) {
                const size_t rowBytes = static_cast<size_t>(r.width()) * 4;
                const size_t xOffsetBytes = static_cast<size_t>(r.x()) * 4;
                for (int y = r.y(); y < r.y() + r.height(); ++y) {
                    const size_t rowOffset = static_cast<size_t>(y) * static_cast<size_t>(stride) + xOffsetBytes;
                    std::memcpy(dstBytes + rowOffset, srcBytes + rowOffset, rowBytes);
                }
            }
        }
    }

    emit frameReady(m_widgetId, m_backingStore, qtDirtyRects);
}

void CefOsrRenderHandler::OnImeCompositionRangeChanged(CefRefPtr<CefBrowser> browser,
                                                      const CefRange& selected_range,
                                                      const RectList& character_bounds)
{
    Q_UNUSED(browser);
    Q_UNUSED(selected_range);
    if (character_bounds.empty()) {
        return;
    }

    const auto& lastBound = character_bounds.back();
    const QRect cursorRect(lastBound.x, lastBound.y, qMax(lastBound.width, 1), qMax(lastBound.height, 20));
    emit imeCompositionRangeChanged(m_widgetId, cursorRect);
}

#endif

} // namespace LinCef
