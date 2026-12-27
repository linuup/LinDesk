#include "ui/SoftDesktopTextRenderer.h"

#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QPaintDevice>
#include <QRgb>
#include <QVector>

namespace {

void blurHorizontalAlpha(const quint8* src, quint8* dst, int w, int h, int radius, QVector<int>& prefix)
{
    if (prefix.size() < w + 1) {
        prefix.resize(w + 1);
    }
    int* p = prefix.data();

    for (int y = 0; y < h; ++y) {
        const quint8* srcRow = src + static_cast<size_t>(y) * w;
        quint8* dstRow = dst + static_cast<size_t>(y) * w;
        p[0] = 0;
        for (int x = 0; x < w; ++x) {
            p[x + 1] = p[x] + srcRow[x];
        }
        for (int x = 0; x < w; ++x) {
            const int left = qMax(0, x - radius);
            const int right = qMin(w - 1, x + radius);
            const int sum = p[right + 1] - p[left];
            const int count = right - left + 1;
            dstRow[x] = static_cast<quint8>(count > 0 ? sum / count : 0);
        }
    }
}

void blurVerticalAlpha(const quint8* src, quint8* dst, int w, int h, int radius, QVector<int>& prefix)
{
    if (prefix.size() < h + 1) {
        prefix.resize(h + 1);
    }
    int* p = prefix.data();

    for (int x = 0; x < w; ++x) {
        p[0] = 0;
        for (int y = 0; y < h; ++y) {
            p[y + 1] = p[y] + src[static_cast<size_t>(y) * w + x];
        }
        for (int y = 0; y < h; ++y) {
            const int top = qMax(0, y - radius);
            const int bottom = qMin(h - 1, y + radius);
            const int sum = p[bottom + 1] - p[top];
            const int count = bottom - top + 1;
            dst[static_cast<size_t>(y) * w + x] = static_cast<quint8>(count > 0 ? sum / count : 0);
        }
    }
}

QImage tintAlphaToImage(const quint8* alphaBuf, int w, int h, qreal dpr, const QColor& color, bool doubleOverlay)
{
    QImage out(QSize(w, h), QImage::Format_ARGB32_Premultiplied);
    out.setDevicePixelRatio(dpr);
    const int cr = color.red();
    const int cg = color.green();
    const int cb = color.blue();
    const int ca = color.alpha();

    for (int y = 0; y < h; ++y) {
        const quint8* alphaRow = alphaBuf + static_cast<size_t>(y) * w;
        QRgb* dstRow = reinterpret_cast<QRgb*>(out.scanLine(y));
        if (doubleOverlay) {
            for (int x = 0; x < w; ++x) {
                const int a1 = qMin(255, static_cast<int>(alphaRow[x]) * ca / 255);
                const int aEff = a1 + ((a1 * (255 - a1) + 127) / 255);
                dstRow[x] = qPremultiply(qRgba(cr, cg, cb, qMin(255, aEff)));
            }
        } else {
            for (int x = 0; x < w; ++x) {
                const int a = qMin(255, static_cast<int>(alphaRow[x]) * ca / 255);
                dstRow[x] = qPremultiply(qRgba(cr, cg, cb, a));
            }
        }
    }
    return out;
}

} // namespace

void SoftDesktopTextRenderer::drawText(QPainter* painter,
                                       const QRect& rect,
                                       const QString& text,
                                       const QFont& font,
                                       const Options& options)
{
    drawText(painter, rect, QStringList{ text }, font, options);
}

void SoftDesktopTextRenderer::drawText(QPainter* painter,
                                       const QRect& rect,
                                       const QStringList& lines,
                                       const QFont& font,
                                       const Options& options)
{
    if (!painter || rect.isEmpty() || lines.isEmpty()) {
        return;
    }

    QStringList filteredLines;
    filteredLines.reserve(lines.size());
    for (const QString& line : lines) {
        if (!line.isNull()) {
            filteredLines.push_back(line);
        }
    }

    if (filteredLines.isEmpty()) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setRenderHint(QPainter::TextAntialiasing);
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->setFont(font);

    const QFontMetrics metrics(font);
    const QStringList elidedLines = elideLines(filteredLines, metrics, rect.width(), options.elideMode);
    const QVector<QRect> lineRects = buildLineRects(rect, metrics, elidedLines.size(), options.lineSpacingAdjust, options.alignment);
    if (lineRects.isEmpty()) {
        painter->restore();
        return;
    }

    const bool hasLargeGlow = options.largeGlowRadius > 0;
    const bool hasTightGlow = options.tightGlowRadius > 0;
    if (hasLargeGlow || hasTightGlow) {
        const int maxRadius = qMax(options.largeGlowRadius, options.tightGlowRadius);
        const int maxOffset = qMax(qMax(qAbs(options.glowOffset.x()), qAbs(options.glowOffset.y())),
                                   qMax(qAbs(options.innerShadowOffset.x()), qAbs(options.innerShadowOffset.y())));
        const qreal devicePixelRatio = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        const int maskMargin = maxRadius + maxOffset;
        const QRect localTextRect(maskMargin, maskMargin, rect.width(), rect.height());
        const QSize maskLogicalSize(rect.width() + maskMargin * 2, rect.height() + maskMargin * 2);
        const QImage textMask = buildTextMask(maskLogicalSize, devicePixelRatio, localTextRect, elidedLines, font, options);

        if (!textMask.isNull()) {
            const int w = textMask.width();
            const int h = textMask.height();
            const int total = w * h;
            QVector<quint8> srcAlpha(total);
            for (int y = 0; y < h; ++y) {
                const QRgb* maskRow = reinterpret_cast<const QRgb*>(textMask.constScanLine(y));
                quint8* dstRow = srcAlpha.data() + static_cast<size_t>(y) * w;
                for (int x = 0; x < w; ++x) {
                    dstRow[x] = static_cast<quint8>(qAlpha(maskRow[x]));
                }
            }

            QVector<quint8> tempAlpha(total);
            QVector<quint8> outAlpha(total);
            QVector<int> prefix(qMax(w, h) + 1);
            const QPointF drawPos(rect.left() - maskMargin + options.glowOffset.x(),
                                  rect.top() - maskMargin + options.glowOffset.y());

            if (hasLargeGlow && hasTightGlow && options.largeGlowRadius == options.tightGlowRadius) {
                blurHorizontalAlpha(srcAlpha.constData(), tempAlpha.data(), w, h, options.largeGlowRadius, prefix);
                blurVerticalAlpha(tempAlpha.constData(), outAlpha.data(), w, h, options.largeGlowRadius, prefix);
                const QImage glow = tintAlphaToImage(outAlpha.constData(), w, h, devicePixelRatio, options.glowColor, true);
                painter->drawImage(drawPos, glow);
            } else {
                if (hasLargeGlow) {
                    blurHorizontalAlpha(srcAlpha.constData(), tempAlpha.data(), w, h, options.largeGlowRadius, prefix);
                    blurVerticalAlpha(tempAlpha.constData(), outAlpha.data(), w, h, options.largeGlowRadius, prefix);
                    const QImage glowLarge = tintAlphaToImage(outAlpha.constData(), w, h, devicePixelRatio, options.glowColor, false);
                    painter->drawImage(drawPos, glowLarge);
                }
                if (hasTightGlow) {
                    blurHorizontalAlpha(srcAlpha.constData(), tempAlpha.data(), w, h, options.tightGlowRadius, prefix);
                    blurVerticalAlpha(tempAlpha.constData(), outAlpha.data(), w, h, options.tightGlowRadius, prefix);
                    const QImage glowTight = tintAlphaToImage(outAlpha.constData(), w, h, devicePixelRatio, options.glowColor, false);
                    painter->drawImage(drawPos, glowTight);
                }
            }
        }
    }

    if (options.outlineWidth > 0 && options.outlineColor.alpha() > 0) {
        painter->setPen(options.outlineColor);
        for (int i = 0; i < elidedLines.size() && i < lineRects.size(); ++i) {
            for (int dy = -options.outlineWidth; dy <= options.outlineWidth; ++dy) {
                for (int dx = -options.outlineWidth; dx <= options.outlineWidth; ++dx) {
                    if (dx == 0 && dy == 0) {
                        continue;
                    }
                    painter->drawText(lineRects[i].translated(dx + options.outlineOffset.x(),
                                                              dy + options.outlineOffset.y()),
                                      options.alignment,
                                      elidedLines[i]);
                }
            }
        }
    }

    painter->setPen(options.innerShadowColor);
    for (int i = 0; i < elidedLines.size() && i < lineRects.size(); ++i) {
        painter->drawText(lineRects[i].translated(options.innerShadowOffset), options.alignment, elidedLines[i]);
    }

    painter->setPen(options.textColor);
    for (int i = 0; i < elidedLines.size() && i < lineRects.size(); ++i) {
        painter->drawText(lineRects[i], options.alignment, elidedLines[i]);
    }

    painter->restore();
}

QImage SoftDesktopTextRenderer::buildTextMask(const QSize& logicalSize,
                                              qreal devicePixelRatio,
                                              const QRect& localTextRect,
                                              const QStringList& lines,
                                              const QFont& font,
                                              const Options& options)
{
    if (logicalSize.isEmpty()) {
        return QImage();
    }

    QImage textMask(QSize(qMax(1, qRound(logicalSize.width() * devicePixelRatio)),
                          qMax(1, qRound(logicalSize.height() * devicePixelRatio))),
                    QImage::Format_ARGB32_Premultiplied);
    textMask.setDevicePixelRatio(devicePixelRatio);
    textMask.fill(Qt::transparent);

    QPainter maskPainter(&textMask);
    maskPainter.setRenderHint(QPainter::Antialiasing);
    maskPainter.setRenderHint(QPainter::TextAntialiasing);
    maskPainter.setFont(font);
    maskPainter.setPen(Qt::white);

    const QFontMetrics metrics(font);
    const QVector<QRect> localLineRects = buildLineRects(localTextRect, metrics, lines.size(), options.lineSpacingAdjust, options.alignment);
    for (int i = 0; i < lines.size() && i < localLineRects.size(); ++i) {
        maskPainter.drawText(localLineRects[i], options.alignment, lines[i]);
    }

    return textMask;
}

QImage SoftDesktopTextRenderer::blurAlphaImage(const QImage& source, const QColor& color, int radius)
{
    if (radius <= 0 || source.isNull()) {
        return source;
    }

    const int w = source.width();
    const int h = source.height();
    const int total = w * h;
    QVector<quint8> srcAlpha(total);
    for (int y = 0; y < h; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        quint8* dstRow = srcAlpha.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            dstRow[x] = static_cast<quint8>(qAlpha(row[x]));
        }
    }

    QVector<quint8> tempAlpha(total);
    QVector<quint8> outAlpha(total);
    QVector<int> prefix(qMax(w, h) + 1);
    blurHorizontalAlpha(srcAlpha.constData(), tempAlpha.data(), w, h, radius, prefix);
    blurVerticalAlpha(tempAlpha.constData(), outAlpha.data(), w, h, radius, prefix);
    return tintAlphaToImage(outAlpha.constData(), w, h, source.devicePixelRatio(), color, false);
}

void SoftDesktopTextRenderer::blurHorizontal(const QImage& source, QImage& target, int radius)
{
    QVector<int> alphaPrefix(source.width() + 1);

    for (int y = 0; y < source.height(); ++y) {
        const QRgb* src = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        alphaPrefix[0] = 0;
        for (int x = 0; x < source.width(); ++x) {
            alphaPrefix[x + 1] = alphaPrefix[x] + qAlpha(src[x]);
        }

        QRgb* dst = reinterpret_cast<QRgb*>(target.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            const int left = qMax(0, x - radius);
            const int right = qMin(source.width() - 1, x + radius);
            const int sum = alphaPrefix[right + 1] - alphaPrefix[left];
            const int count = right - left + 1;
            const int alpha = count > 0 ? sum / count : 0;
            dst[x] = qRgba(255, 255, 255, alpha);
        }
    }
}

void SoftDesktopTextRenderer::blurVertical(const QImage& source, QImage& target, int radius)
{
    const int w = source.width();
    const int h = source.height();
    QVector<int> alphaPrefix(h + 1);
    QVector<const QRgb*> srcRows(h);
    QVector<QRgb*> dstRows(h);
    for (int y = 0; y < h; ++y) {
        srcRows[y] = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        dstRows[y] = reinterpret_cast<QRgb*>(target.scanLine(y));
    }

    for (int x = 0; x < w; ++x) {
        alphaPrefix[0] = 0;
        for (int y = 0; y < h; ++y) {
            alphaPrefix[y + 1] = alphaPrefix[y] + qAlpha(srcRows[y][x]);
        }

        for (int y = 0; y < h; ++y) {
            const int top = qMax(0, y - radius);
            const int bottom = qMin(h - 1, y + radius);
            const int sum = alphaPrefix[bottom + 1] - alphaPrefix[top];
            const int count = bottom - top + 1;
            const int alpha = count > 0 ? sum / count : 0;
            dstRows[y][x] = qRgba(255, 255, 255, alpha);
        }
    }
}

QVector<QRect> SoftDesktopTextRenderer::buildLineRects(const QRect& rect,
                                                       const QFontMetrics& metrics,
                                                       int lineCount,
                                                       int lineSpacingAdjust,
                                                       Qt::Alignment alignment)
{
    QVector<QRect> lineRects;
    if (rect.isEmpty() || lineCount <= 0) {
        return lineRects;
    }

    const int lineHeight = metrics.lineSpacing();
    const int visualLineStep = qMax(1, lineHeight + lineSpacingAdjust);
    const int totalHeight = lineHeight + qMax(0, lineCount - 1) * visualLineStep;
    int startY = rect.top();
    if (alignment & Qt::AlignBottom) {
        startY = rect.bottom() - totalHeight + 1;
    } else if (alignment & Qt::AlignVCenter) {
        startY = rect.top() + qMax(0, (rect.height() - totalHeight) / 2);
    }

    lineRects.reserve(lineCount);
    for (int i = 0; i < lineCount; ++i) {
        lineRects.push_back(QRect(rect.left(),
                                  startY + i * visualLineStep,
                                  rect.width(),
                                  lineHeight));
    }

    return lineRects;
}

QStringList SoftDesktopTextRenderer::elideLines(const QStringList& lines,
                                                const QFontMetrics& metrics,
                                                int width,
                                                Qt::TextElideMode mode)
{
    QStringList result;
    result.reserve(lines.size());
    const int safeWidth = qMax(1, width);
    for (const QString& line : lines) {
        result.push_back(metrics.elidedText(line, mode, safeWidth));
    }
    return result;
}
