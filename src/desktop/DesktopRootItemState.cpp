#include "desktop/DesktopRootItemRenderData.h"
#include "desktop/DesktopItemRenderCacheHelper.h"
#include "desktop/DesktopRootItemModel.h"
#include "desktop/DesktopRootItemState.h"
#include "models/data/ListItemData.h"
#include "services/DpiScaleHelper.h"
#include "desktop/RenameManager.h"
#include "services/DesktopItemLoader.h"
#include "SystemApi/SystemApi.h"

#include <QFontMetrics>
#include <QPainter>
#include <QDir>
#include <QImageReader>
#include <QSvgRenderer>
#include <QtWinExtras/qwinfunctions.h>
#include <shellapi.h>
#include <QSet>
#include <QRegularExpression>
#include "services/IconCacheManager.h"
#include "services/SysInfoUtil.h"

namespace {

bool isSvgImageSuffix(const QString& ext)
{
    const QString lower = ext.toLower();
    return lower == QLatin1String("svg") || lower == QLatin1String("svgz");
}

bool isDirectRasterImageSuffix(const QString& ext)
{
    static const QSet<QString> s_rasterExts = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("jpe"),
        QStringLiteral("jfif"), QStringLiteral("png"), QStringLiteral("webp"),
        QStringLiteral("bmp"), QStringLiteral("dib"), QStringLiteral("gif"),
        QStringLiteral("ico"), QStringLiteral("cur"), QStringLiteral("tif"),
        QStringLiteral("tiff"), QStringLiteral("tga"), QStringLiteral("icns"),
        QStringLiteral("wbmp"), QStringLiteral("pbm"), QStringLiteral("pgm"),
        QStringLiteral("ppm"), QStringLiteral("xbm"), QStringLiteral("xpm")
    };
    return s_rasterExts.contains(ext.toLower());
}

bool isShellThumbnailSuffix(const QString& ext)
{
    static const QSet<QString> s_shellExts = {
        // Modern & HDR & RAW & Design images
        QStringLiteral("heic"), QStringLiteral("heif"), QStringLiteral("avif"),
        QStringLiteral("jxl"), QStringLiteral("psd"), QStringLiteral("psb"),
        QStringLiteral("ai"), QStringLiteral("eps"), QStringLiteral("dng"),
        QStringLiteral("cr2"), QStringLiteral("cr3"), QStringLiteral("nef"),
        QStringLiteral("arw"), QStringLiteral("orf"), QStringLiteral("rw2"),
        QStringLiteral("raf"), QStringLiteral("pef"), QStringLiteral("srw"),
        QStringLiteral("raw"), QStringLiteral("dds"), QStringLiteral("exr"),
        QStringLiteral("hdr"), QStringLiteral("jp2"), QStringLiteral("j2k"),
        QStringLiteral("ani"), QStringLiteral("apng"),
        // Videos
        QStringLiteral("mp4"), QStringLiteral("m4v"), QStringLiteral("mkv"),
        QStringLiteral("avi"), QStringLiteral("mov"), QStringLiteral("wmv"),
        QStringLiteral("webm"), QStringLiteral("flv"), QStringLiteral("mpg"),
        QStringLiteral("mpeg"), QStringLiteral("ts"), QStringLiteral("m2ts"),
        QStringLiteral("3gp"), QStringLiteral("ogv"),
        // Documents & 3D assets supported by installed Windows Shell handlers
        QStringLiteral("pdf"), QStringLiteral("docx"), QStringLiteral("xlsx"),
        QStringLiteral("pptx"), QStringLiteral("stl"), QStringLiteral("obj"),
        QStringLiteral("glb"), QStringLiteral("gltf"), QStringLiteral("3mf"),
        QStringLiteral("fbx"), QStringLiteral("gcode")
    };
    return s_shellExts.contains(ext.toLower());
}

bool isPreviewableFileSuffix(const QString& ext)
{
    return isSvgImageSuffix(ext) || isDirectRasterImageSuffix(ext) || isShellThumbnailSuffix(ext);
}

bool hasVisibleAlphaPixels(const QImage& img)
{
    if (img.isNull()) {
        return false;
    }
    const QImage argb = (img.format() == QImage::Format_ARGB32 || img.format() == QImage::Format_ARGB32_Premultiplied)
        ? img
        : img.convertToFormat(QImage::Format_ARGB32);
    const int w = argb.width();
    const int h = argb.height();
    for (int y = 0; y < h; ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            if (qAlpha(line[x]) > 4) {
                return true;
            }
        }
    }
    return false;
}

void fixRgbxZeroAlphaIfNeeded(QImage& img)
{
    if (img.isNull() || img.depth() != 32) {
        return;
    }
    QImage argb = img.convertToFormat(QImage::Format_ARGB32);
    const int w = argb.width();
    const int h = argb.height();
    bool hasAnyAlpha = false;
    bool hasAnyRgb = false;
    for (int y = 0; y < h && !hasAnyAlpha; ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = line[x];
            if (qAlpha(px) != 0) {
                hasAnyAlpha = true;
                break;
            }
            if ((px & 0x00FFFFFF) != 0) {
                hasAnyRgb = true;
            }
        }
    }
    if (!hasAnyAlpha && hasAnyRgb) {
        for (int y = 0; y < h; ++y) {
            QRgb* line = reinterpret_cast<QRgb*>(argb.scanLine(y));
            for (int x = 0; x < w; ++x) {
                line[x] |= 0xFF000000;
            }
        }
        img = argb;
    }
}

QImage frameThumbnailToSquare(const QImage& img, int physicalIconSide, qreal dpr, bool allowUpscale)
{
    if (img.isNull() || physicalIconSide <= 0) {
        return QImage();
    }
    QImage src = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QSize targetThumbSize(physicalIconSide, physicalIconSide);
    QImage res(targetThumbSize, QImage::Format_ARGB32_Premultiplied);
    res.fill(Qt::transparent);

    QImage drawImg = src;
    if (allowUpscale || src.width() > physicalIconSide || src.height() > physicalIconSide) {
        drawImg = src.scaled(targetThumbSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    QPainter pp(&res);
    pp.setRenderHint(QPainter::SmoothPixmapTransform, true);
    pp.drawImage(QPoint((targetThumbSize.width() - drawImg.width()) / 2,
                        (targetThumbSize.height() - drawImg.height()) / 2),
                 drawImg);
    if (dpr > 1.0) {
        res.setDevicePixelRatio(dpr);
    }
    return res;
}

QImage renderSvgThumbnail(const QString& absPath, int physicalIconSide, qreal dpr)
{
    constexpr qint64 kMaxSvgBytes = 16LL * 1024 * 1024;
    const QFileInfo fi(absPath);
    if (!fi.exists() || fi.size() <= 0 || fi.size() > kMaxSvgBytes) {
        return QImage();
    }

    QSvgRenderer renderer(absPath);
    if (!renderer.isValid()) {
        return QImage();
    }

    QSizeF intrinsic = renderer.viewBoxF().size();
    if (!intrinsic.isValid() || intrinsic.isEmpty()) {
        intrinsic = QSizeF(renderer.defaultSize());
    }
    if (!intrinsic.isValid() || intrinsic.isEmpty()) {
        intrinsic = QSizeF(physicalIconSide, physicalIconSide);
    }

    const QSizeF scaledF = intrinsic.scaled(QSizeF(physicalIconSide, physicalIconSide), Qt::KeepAspectRatio);
    const int drawW = qMax(1, qRound(scaledF.width()));
    const int drawH = qMax(1, qRound(scaledF.height()));
    const QRectF targetRect((physicalIconSide - drawW) / 2.0,
                            (physicalIconSide - drawH) / 2.0,
                            drawW,
                            drawH);

    QImage canvas(physicalIconSide, physicalIconSide, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    {
        QPainter p(&canvas);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        renderer.render(&p, targetRect);
    }

    if (!hasVisibleAlphaPixels(canvas)) {
        return QImage();
    }
    if (dpr > 1.0) {
        canvas.setDevicePixelRatio(dpr);
    }
    return canvas;
}

QImage renderRasterThumbnail(const QString& absPath, int physicalIconSide, qreal dpr)
{
    QImageReader r(absPath);
    r.setDecideFormatFromContent(true);
    r.setAutoTransform(true);
    if (!r.canRead()) {
        return QImage();
    }

    const int count = r.imageCount();
    if (count > 1) {
        int minLargerSide = 999999;
        int minLargerIdx = -1;
        int maxSmallerSide = 0;
        int maxSmallerIdx = 0;
        for (int i = 0; i < count; ++i) {
            r.jumpToImage(i);
            const QSize sz = r.size();
            const int s = qMax(sz.width(), sz.height());
            if (s >= physicalIconSide && s < minLargerSide) {
                minLargerSide = s;
                minLargerIdx = i;
            }
            if (s > maxSmallerSide) {
                maxSmallerSide = s;
                maxSmallerIdx = i;
            }
        }
        const int bestIdx = (minLargerIdx != -1) ? minLargerIdx : maxSmallerIdx;
        r.jumpToImage(bestIdx);
    } else {
        const QSize sz = r.size();
        if (sz.isValid() && qMax(sz.width(), sz.height()) > physicalIconSide * 2) {
            r.setScaledSize(sz.scaled(physicalIconSide, physicalIconSide, Qt::KeepAspectRatio));
        }
    }

    const QImage img = r.read();
    if (img.isNull()) {
        return QImage();
    }
    return frameThumbnailToSquare(img, physicalIconSide, dpr, false);
}

QImage renderShellThumbnail(const QString& absPath, int physicalIconSide, qreal dpr)
{
    const int reqSide = qMax(physicalIconSide, 256);
    HBITMAP hBmp = CSystemApi::GetShellThumbnailOnly(QDir::toNativeSeparators(absPath), reqSide, reqSide);
    if (!hBmp) {
        return QImage();
    }
    QImage img = QtWin::imageFromHBITMAP(hBmp, QtWin::HBitmapAlpha);
    DeleteObject(hBmp);
    if (img.isNull()) {
        return QImage();
    }
    fixRgbxZeroAlphaIfNeeded(img);
    if (!hasVisibleAlphaPixels(img)) {
        return QImage();
    }
    return frameThumbnailToSquare(img, physicalIconSide, dpr, false);
}

int scalePxByDpi(qreal dpiScale, int logicalPx)
{
    return qRound(logicalPx * dpiScale);
}

bool isShortcutSuffix(const QFileInfo& fi)
{
    const QString suffix = fi.suffix().toLower();
    return suffix == "lnk" || suffix == "url" || suffix == "appref-ms";
}

bool isWrapSeparator(QChar ch)
{
    return ch.isSpace() || ch == '-' || ch == '_' || ch == '.' || ch == '(' || ch == ')' || ch == '[' || ch == ']';
}

QRect buildSelectionContentRect(const DesktopRootItemModel& model, const DesktopRootItemRenderData& rd, qreal dpiScale)
{
    if (model.layoutMode != DesktopLayoutMode::IconMode) {
        const int inset = scalePxByDpi(dpiScale, 2);
        return rd.itemRect.adjusted(inset, inset, -inset, -inset);
    }

    const int textHeight = qMax(1, model.visibleTextHeight);
    const QRect visibleTextRect(
        rd.textRect.left(),
        rd.textRect.top(),
        rd.textRect.width(),
        qMin(textHeight, rd.textRect.height()));
    return rd.iconRect.united(visibleTextRect);
}

int desiredDesktopItemHeight(const DesktopRootItemModel& model,
                             const DesktopRootItemRenderData& rd,
                             const DesktopRenderParams& params,
                             int baseItemHeight,
                             int visibleTextHeight,
                             int lineHeight)
{
    if (model.layoutMode != DesktopLayoutMode::IconMode) {
        return baseItemHeight;
    }

    const auto sp = [&](int px) { return scalePxByDpi(params.dpiScale, px); };
    const int textHeight = qMax(visibleTextHeight, lineHeight);
    const int contentBottom = rd.textRect.top() + textHeight;
    return qMax(baseItemHeight, contentBottom - model.position.y() + sp(2));
}

QStringList buildDesktopRootLines(const QString& text, const QFontMetrics& metrics, int width, int maxLines)
{
    QString remaining = text;
    remaining.replace('\n', ' ');
    QStringList lines;
    if (remaining.isEmpty() || width <= 0 || maxLines <= 0) {
        lines << remaining;
        return lines;
    }
    while (!remaining.isEmpty() && lines.size() < maxLines) {
        if (metrics.horizontalAdvance(remaining) <= width) {
            lines << remaining;
            break;
        }
        if (lines.size() == maxLines - 1) {
            lines << metrics.elidedText(remaining, Qt::ElideRight, width);
            break;
        }
        int bestFit = 0, preferredBreak = -1;
        for (int i = 1; i <= remaining.size(); ++i) {
            const QString candidate = remaining.left(i);
            if (metrics.horizontalAdvance(candidate) > width) break;
            bestFit = i;
            if (isWrapSeparator(remaining.at(i - 1))) preferredBreak = i;
        }
        int splitIndex = preferredBreak;
        if (splitIndex <= 0 || bestFit - splitIndex > 3) splitIndex = bestFit;
        if (splitIndex <= 0) splitIndex = 1;
        QString currentLine = remaining.left(splitIndex).trimmed();
        if (currentLine.isEmpty()) currentLine = remaining.left(splitIndex);
        lines << currentLine;
        remaining = remaining.mid(splitIndex).trimmed();
    }
    return lines;
}

static QString normalizeDisplayNameTitleCase(const QString& rawName)
{
    if (rawName.isEmpty()) return rawName;

    const int dotIndex = rawName.lastIndexOf(QLatin1Char('.'));
    const QString base = (dotIndex > 0) ? rawName.left(dotIndex) : rawName;
    const QString ext = (dotIndex > 0) ? rawName.mid(dotIndex) : QString();

    static const QRegularExpression newTextDocRegex(
        QStringLiteral("^([Nn]ew)\\s+([Tt]ext)\\s+([Dd]ocument)(\\s*\\(\\d+\\))?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto textMatch = newTextDocRegex.match(base);
    if (textMatch.hasMatch()) {
        const QString suffixNum = textMatch.captured(4);
        return QStringLiteral("New Text Document") + suffixNum + ext;
    }

    static const QRegularExpression newFolderRegex(
        QStringLiteral("^([Nn]ew)\\s+([Ff]older)(\\s*\\(\\d+\\))?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto folderMatch = newFolderRegex.match(base);
    if (folderMatch.hasMatch()) {
        const QString suffixNum = folderMatch.captured(3);
        return QStringLiteral("New Folder") + suffixNum + ext;
    }

    return rawName;
}

QString buildDisplayName(const ListItemData& data, const QFileInfo& fileInfo, ObjectType type, const QString& filePath)
{
    if (type == ObjectType::SpecialFolder) return normalizeDisplayNameTitleCase(data.fullName());
    if (type == ObjectType::DiskLetter) {
        const QString fullName = data.fullName().trimmed();
        return fullName.isEmpty() ? QDir::toNativeSeparators(filePath) : fullName;
    }
    if (isShortcutSuffix(fileInfo)) {
        const QString shortcutName = fileInfo.completeBaseName();
        return normalizeDisplayNameTitleCase(shortcutName.isEmpty() ? data.fullName() : shortcutName);
    }
    if (fileInfo.isFile() || fileInfo.isDir()) {
        const QString shellName = data.fullName().trimmed();
        const QString fileName = fileInfo.fileName();
        if (!shellName.isEmpty() && shellName.compare(fileName, Qt::CaseInsensitive) == 0) {
            return normalizeDisplayNameTitleCase(shellName);
        }
        const QString name = !fileName.isEmpty() ? fileName : shellName;
        return normalizeDisplayNameTitleCase(name);
    }
    return normalizeDisplayNameTitleCase(data.fullName());
}

QString buildIconIdentityKey(const ListItemData& data, ObjectType type, const QFileInfo& fileInfo, const QString& normalizedPath)
{
    if (type == ObjectType::SpecialFolder) return QString("special:%1").arg(data.getCLSID());
    const QString suffix = fileInfo.suffix().toLower();
    if (fileInfo.isDir()) return QString("dir:v3:%1").arg(normalizedPath);
    if (suffix == "exe" || suffix == "msi" || suffix == "msp" || suffix == "msu" ||
        suffix == "dll" || suffix == "cpl" || suffix == "scr" ||
        suffix == "lnk" || suffix == "url" || suffix == "ico" ||
        suffix == "cur" || suffix == "ani" || suffix == "appref-ms") {
        return QString("path:%1").arg(normalizedPath);
    }
    if (!suffix.isEmpty()) return QString("ext:%1").arg(suffix);
    return QString("path:%1").arg(normalizedPath);
}

bool checkFileHiddenAttribute(const QString& filePath)
{
    if (filePath.isEmpty() || filePath.startsWith("::")) return false;
    const std::wstring nativePath = QDir::toNativeSeparators(filePath).toStdWString();
    const DWORD attributes = GetFileAttributesW(nativePath.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_HIDDEN);
}

QString normalizeClsidString(QString clsid)
{
    return clsid.replace("::", "").replace("{", "").replace("}", "").toLower();
}

int fixedIconSideForParams(const DesktopRenderParams& params, DesktopLayoutMode layoutMode, int itemWidth)
{
    if (layoutMode == DesktopLayoutMode::ListMode) return scalePxByDpi(params.dpiScale, 20);
    const int largeThreshold = params.largeIconW;
    const int smallThreshold = params.smallIconW;
    if (itemWidth >= largeThreshold) return scalePxByDpi(params.dpiScale, 96);
    if (itemWidth <= smallThreshold) return scalePxByDpi(params.dpiScale, 32);
    return scalePxByDpi(params.dpiScale, 48);
}

QPixmap buildCroppedRenderPix(const QIcon& icon, int iconSide, qreal dpr = 1.0)
{
    if (icon.isNull() || iconSide <= 0) return QPixmap();
    dpr = qMax<qreal>(1.0, dpr);
    const int physicalSide = qMax(1, qRound(iconSide * dpr));
    const int requestSide = qMax(physicalSide, 256);
    QPixmap pix = icon.pixmap(requestSide, requestSide);
    if (pix.isNull()) pix = icon.pixmap(physicalSide, physicalSide);
    if (pix.isNull()) pix = icon.pixmap(iconSide, iconSide);
    if (pix.isNull()) return QPixmap();
    bool wasCropped = false;
    const QImage cropped = SysInfoUtil::autoCropImage(pix.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied), &wasCropped);
    if (wasCropped && !cropped.isNull()) pix = QPixmap::fromImage(cropped);

    if (pix.width() > physicalSide || pix.height() > physicalSide) {
        pix = pix.scaled(physicalSide, physicalSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    } else if (pix.width() < physicalSide || pix.height() < physicalSide) {
        // 原生真实分辨率低于目标尺寸时：按最大的真实原生分辨率显示，绝不强行放大拉伸导致模糊，水平垂直居中显示
        QPixmap canvas(physicalSide, physicalSide);
        canvas.fill(Qt::transparent);
        {
            QPainter p(&canvas);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            const int posX = (physicalSide - pix.width()) / 2;
            const int posY = (physicalSide - pix.height()) / 2;
            p.drawPixmap(posX, posY, pix);
        }
        pix = canvas;
    }

    if (dpr > 1.0) pix.setDevicePixelRatio(dpr);
    return pix;
}

QPixmap applyOpacityEffect(const QPixmap& source, qreal opacity)
{
    if (source.isNull()) return source;
    const qreal dpr = source.devicePixelRatio();
    const QSize physicalSize = source.size() * (dpr > 0.0 ? dpr : 1.0);
    QPixmap result(physicalSize);
    if (dpr > 0.0) result.setDevicePixelRatio(dpr);
    result.fill(Qt::transparent);
    QPainter p(&result);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setOpacity(opacity);
    p.drawPixmap(0, 0, source);
    return result;
}

} // anonymous namespace

DesktopRootItemRenderData buildDesktopRootItemRenderData(const DesktopRootItemState& state, bool forceSelected)
{
    DesktopRootItemRenderData rd = state.model.renderData;
    if (forceSelected) { rd.selected = true; rd.hovered = false; }
    return rd;
}

void initDesktopRootItemModel(DesktopRootItemModel& model, const ListItemData& data, const DesktopItemInitContext& context)
{
    model.itemData = data;
    model.objectType = data.type();
    model.specialFolder = data.specialFolderType();
    model.clsid = data.getCLSID();
    model.filePath = (model.objectType == ObjectType::SpecialFolder) ? data.itemData().path : data.filePath();
    model.normalizedPath = QDir::toNativeSeparators(model.filePath);
    while (model.normalizedPath.endsWith('\\')) model.normalizedPath.chop(1);
    model.fileInfo = QFileInfo(model.filePath);
    model.displayName = buildDisplayName(data, model.fileInfo, model.objectType, model.filePath);
    model.displayName = DesktopItemLoader::applyDisplayNameOverride(model.filePath, model.displayName);
    model.isShortcut = isShortcutSuffix(model.fileInfo);
    if (context.getBoxId) model.boxId = context.getBoxId(model.filePath);
    const QString iconKey = buildIconIdentityKey(data, model.objectType, model.fileInfo, model.normalizedPath);
    model.iconCacheKey = iconKey;
    model.sourceIcon = IconCacheManager::instance().getIcon(QString("%1|base|%2").arg(iconKey).arg(ListItemData::s_targetIconSize), [&data]() {
        ListItemData mData = data; mData.initIcon(); return mData.icon();
    });
    const bool isSpecial = !model.isShortcut && ((model.objectType == ObjectType::SpecialFolder) || context.systemFolderCLSIDs.contains(model.clsid) || model.fileInfo.fileName().toLower() == "desktop.ini" || model.filePath.startsWith("::"));
    const bool isOsHidden = checkFileHiddenAttribute(model.filePath);
    const bool isAppHidden = DesktopItemLoader::shouldTreatAsHiddenShellFolder(data);
    model.isHiddenFileVisual = (isOsHidden || isAppHidden);
    bool isVisibleSpecial = false;
    if (isSpecial) {
        QString normClsid = normalizeClsidString(model.clsid);
        for (const auto& info : context.sysIconRegisterInfo) { if (normalizeClsidString(info.clsid) == normClsid) { isVisibleSpecial = !info.isHidden; break; } }
    }
    model.visible = (model.objectType != ObjectType::DiskLetter) && !isAppHidden && model.boxId.isEmpty() && ((isSpecial && isVisibleSpecial) || (!isSpecial && (context.showHiddenFiles || !isOsHidden)));
    model.isReady = true;
}

DesktopRootItemRenderData buildRenderDataFromModel(const DesktopRootItemModel& model, const DesktopRenderParams& params, bool buildStaticCache)
{
    DesktopRootItemRenderData rd;
    const auto sp = [&](int px) { return scalePxByDpi(params.dpiScale, px); };
    rd.filePath = model.filePath;
    rd.displayName = model.displayName;
    rd.devicePixelRatio = params.devicePixelRatio;
    const qreal dpr = qMax<qreal>(1.0, params.devicePixelRatio);
    const int itemWidth = params.iconWidth;
    const int itemHeight = params.iconHeight;
    const int iconSide = qBound(sp(16), fixedIconSideForParams(params, model.layoutMode, itemWidth), sp(128));
    const bool listMode = model.layoutMode == DesktopLayoutMode::ListMode;
    const int clampedIconSide = qMin(iconSide, listMode ? (itemHeight - sp(6)) : (itemWidth - sp(4)));
    const int physicalIconSide = qMax(1, qRound(clampedIconSide * dpr));
    int textTop = 0;
    if (listMode) {
        const int leftPadding = sp(8);
        const int rightPadding = sp(12);
        const int iconY = model.position.y() + qMax(0, (itemHeight - clampedIconSide) / 2);
        rd.iconRect = QRect(model.position.x() + leftPadding, iconY, clampedIconSide, clampedIconSide);
        const int textLeft = rd.iconRect.right() + 1 + sp(params.iconTextGap);
        const int textWidth = qMax(sp(10), itemWidth - (textLeft - model.position.x()) - rightPadding);
        textTop = model.position.y() + sp(2);
        rd.textRect = QRect(textLeft, textTop, textWidth, qMax(sp(18), itemHeight - sp(4)));
    } else {
        rd.iconRect = QRect(model.position.x() + (itemWidth - clampedIconSide) / 2, model.position.y() + sp(4), clampedIconSide, clampedIconSide);
        textTop = rd.iconRect.bottom() + sp(params.iconTextGap);
        const int textWidth = qMax(sp(10), itemWidth - sp(4));
        rd.textRect = QRect(model.position.x() + sp(2), textTop, textWidth, qMax(sp(18), itemHeight - (textTop - model.position.y())));
    }
    QPixmap rawPix;
    // 1. Multi-tier thumbnail preview pipeline (SVG/SVGZ, extended raster, and Windows Shell thumbnails)
    QString previewTargetImgPath;
    QString previewTargetSuffix;
    qint64 previewTargetMtime = 0;
    if (model.objectType != ObjectType::SpecialFolder) {
        if (model.fileInfo.isFile() && !model.isShortcut && isPreviewableFileSuffix(model.fileInfo.suffix())) {
            previewTargetImgPath = model.fileInfo.absoluteFilePath();
            previewTargetSuffix = model.fileInfo.suffix().toLower();
            previewTargetMtime = model.fileInfo.lastModified().toMSecsSinceEpoch();
        } else if (model.isShortcut) {
            QString targetPath = model.itemData.itemData().shortcutTargetPath;
            if (targetPath.isEmpty()) {
                targetPath = SysInfoUtil::ResolveShortcutTargetPath(model.filePath);
            }
            if (!targetPath.isEmpty()) {
                QFileInfo targetFi(targetPath);
                if (targetFi.isFile() && isPreviewableFileSuffix(targetFi.suffix())) {
                    previewTargetImgPath = targetFi.absoluteFilePath();
                    previewTargetSuffix = targetFi.suffix().toLower();
                    previewTargetMtime = targetFi.lastModified().toMSecsSinceEpoch();
                }
            }
        }
    }

    if (!previewTargetImgPath.isEmpty()) {
        const QString pKey = QString("image_preview:%1|%2|%3")
            .arg(QDir::toNativeSeparators(previewTargetImgPath))
            .arg(previewTargetMtime)
            .arg(physicalIconSide);
        if (!IconCacheManager::instance().hasFailedAsync(pKey)) {
            const QString diskKey = IconCacheManager::instance().computeDiskKey(previewTargetImgPath, previewTargetMtime, physicalIconSide);
            rawPix = IconCacheManager::instance().getPixmap(pKey, nullptr);
            if (rawPix.isNull() && IconCacheManager::instance().hasDiskCache(diskKey)) {
                QImage diskImg = IconCacheManager::instance().loadDiskCache(diskKey);
                if (!diskImg.isNull()) {
                    rawPix = QPixmap::fromImage(diskImg);
                    if (dpr > 1.0) rawPix.setDevicePixelRatio(dpr);
                    IconCacheManager::instance().putPixmap(pKey, rawPix);
                }
            }
            if (rawPix.isNull()) {
                // Show the item's own icon while thumbnail extraction runs asynchronously
                const QString fallbackRenderKey = QString("%1|render|%2").arg(model.iconCacheKey).arg(physicalIconSide);
                rawPix = IconCacheManager::instance().getPixmap(fallbackRenderKey, [&]() {
                    return buildCroppedRenderPix(model.sourceIcon, clampedIconSide, dpr);
                });
                if (rawPix.isNull()) {
                    rawPix = IconCacheManager::instance().genericFilePlaceholder(physicalIconSide);
                    if (dpr > 1.0 && !rawPix.isNull() && rawPix.devicePixelRatio() < dpr) rawPix.setDevicePixelRatio(dpr);
                }

                const QString absPath = previewTargetImgPath;
                const QString suffix = previewTargetSuffix;
                IconCacheManager::instance().requestAsyncPixmap(
                    pKey, diskKey, model.filePath,
                    [absPath, suffix, physicalIconSide, dpr]() -> QImage {
                        if (isSvgImageSuffix(suffix)) {
                            QImage svgImg = renderSvgThumbnail(absPath, physicalIconSide, dpr);
                            if (!svgImg.isNull()) {
                                return svgImg;
                            }
                            return renderShellThumbnail(absPath, physicalIconSide, dpr);
                        }
                        if (isDirectRasterImageSuffix(suffix)) {
                            QImage rasterImg = renderRasterThumbnail(absPath, physicalIconSide, dpr);
                            if (!rasterImg.isNull()) {
                                return rasterImg;
                            }
                            return renderShellThumbnail(absPath, physicalIconSide, dpr);
                        }
                        return renderShellThumbnail(absPath, physicalIconSide, dpr);
                    }
                );
            }
        }
    }

    // 2. Folder live preview matte pipeline (pure QImage on worker thread)
    if (rawPix.isNull() && model.objectType != ObjectType::SpecialFolder && model.fileInfo.isDir()) {
        const qint64 dirMtime = model.fileInfo.lastModified().toMSecsSinceEpoch();
        const QString matteKey = QString("%1|matte|%2|%3").arg(model.iconCacheKey).arg(dirMtime).arg(physicalIconSide);
        if (!IconCacheManager::instance().hasFailedAsync(matteKey)) {
            const QString diskKey = IconCacheManager::instance().computeDiskKey(model.filePath, dirMtime, physicalIconSide);
            rawPix = IconCacheManager::instance().getPixmap(matteKey, nullptr);
            if (rawPix.isNull() && IconCacheManager::instance().hasDiskCache(diskKey)) {
                QImage diskImg = IconCacheManager::instance().loadDiskCache(diskKey);
                if (!diskImg.isNull()) {
                    rawPix = QPixmap::fromImage(diskImg);
                    if (dpr > 1.0) rawPix.setDevicePixelRatio(dpr);
                    IconCacheManager::instance().putPixmap(matteKey, rawPix);
                }
            }
            if (rawPix.isNull()) {
                rawPix = IconCacheManager::instance().genericFolderPlaceholder(physicalIconSide);
                if (dpr > 1.0 && !rawPix.isNull() && rawPix.devicePixelRatio() < dpr) rawPix.setDevicePixelRatio(dpr);
                const QString nativeDirPath = QDir::toNativeSeparators(model.filePath);
                IconCacheManager::instance().requestAsyncPixmap(
                    matteKey, diskKey, model.filePath,
                    [nativeDirPath, physicalIconSide, dpr]() -> QImage {
                        if (QDir(nativeDirPath).isEmpty()) {
                            return QImage();
                        }
                        HBITMAP hBmp = CSystemApi::GetShellThumbnail(nativeDirPath, 256, 256);
                        if (!hBmp) return QImage();
                        QImage rawImg = QtWin::imageFromHBITMAP(hBmp, QtWin::HBitmapAlpha);
                        DeleteObject(hBmp);
                        if (rawImg.isNull()) return QImage();
                        QImage sanitized = SysInfoUtil::sanitizeFolderPreviewMatteImage(rawImg);
                        QImage finalPreview = !sanitized.isNull() ? sanitized : rawImg;
                        if (!finalPreview.isNull()) {
                            finalPreview = finalPreview.scaled(physicalIconSide, physicalIconSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                            if (dpr > 1.0) finalPreview.setDevicePixelRatio(dpr);
                            return finalPreview;
                        }
                        return QImage();
                    }
                );
            }
        }
    }

    // 3. Render key (extension shared pool or path key)
    if (rawPix.isNull()) {
        const QString renderKey = QString("%1|render|%2").arg(model.iconCacheKey).arg(physicalIconSide);
        rawPix = IconCacheManager::instance().getPixmap(renderKey, nullptr);
        if (rawPix.isNull() && model.iconCacheKey.startsWith("path:")) {
            const QString diskKey = IconCacheManager::instance().computeDiskKey(model.filePath, model.fileInfo.lastModified().toMSecsSinceEpoch(), physicalIconSide);
            if (IconCacheManager::instance().hasDiskCache(diskKey)) {
                QImage diskImg = IconCacheManager::instance().loadDiskCache(diskKey);
                if (!diskImg.isNull()) {
                    rawPix = QPixmap::fromImage(diskImg);
                if (dpr > 1.0) rawPix.setDevicePixelRatio(dpr);
                    IconCacheManager::instance().putPixmap(renderKey, rawPix);
                }
            }
        }
        if (rawPix.isNull()) {
            rawPix = IconCacheManager::instance().getPixmap(renderKey, [&]() {
                return buildCroppedRenderPix(model.sourceIcon, clampedIconSide, dpr);
            });
            if (!rawPix.isNull() && model.iconCacheKey.startsWith("path:")) {
                const QString diskKey = IconCacheManager::instance().computeDiskKey(model.filePath, model.fileInfo.lastModified().toMSecsSinceEpoch(), physicalIconSide);
                IconCacheManager::instance().saveDiskCacheAsync(diskKey, rawPix.toImage());
            }
        }
    }

    // 4. Fallback placeholder
    if (rawPix.isNull()) {
        rawPix = IconCacheManager::instance().genericPlaceholder(static_cast<int>(model.objectType), model.fileInfo.suffix(), physicalIconSide);
        if (dpr > 1.0 && !rawPix.isNull() && rawPix.devicePixelRatio() < dpr) rawPix.setDevicePixelRatio(dpr);
    }
    if (model.objectType == ObjectType::DiskLetter && !rawPix.isNull()) rawPix = applyOpacityEffect(rawPix, 0.8);
    if (model.isHiddenFileVisual && !rawPix.isNull()) rawPix = applyOpacityEffect(rawPix, 0.45);
    rd.iconPixmap = rawPix;
    if (model.isShortcut && params.showShortcutArrow) {
        const int as = listMode ? qMin(clampedIconSide, sp(16)) : sp(32);
        const int physicalAs = qMax(1, qRound(as * dpr));
        rd.shortcutArrowPixmap = IconCacheManager::instance().getPixmap(QString("shortcut_arrow|%1").arg(physicalAs), [physicalAs, dpr]() {
            QIcon ai = SysInfoUtil::SysFileIconByDLL(155, 256, "imageres.dll"); if (ai.isNull()) ai = SysInfoUtil::SysFileIconByDLL(30, 256, "shell32.dll"); QPixmap p = ai.pixmap(physicalAs, physicalAs); if (dpr > 1.0) p.setDevicePixelRatio(dpr); return p;
        });
        if (listMode) {
            rd.shortcutArrowRect = QRect(rd.iconRect.left(), rd.iconRect.bottom() - as + 1, as, as);
        } else {
            rd.shortcutArrowRect = QRect(rd.iconRect.left(), rd.iconRect.bottom() - as, as, as);
        }
    }
    rd.labelFont = params.labelFont;
    const QFontMetrics fm(rd.labelFont);
    const QString renderText = model.expandedPreviewText.isEmpty() ? model.displayName : model.expandedPreviewText;
    int visibleTextHeight = 0;
    if (model.layoutMode == DesktopLayoutMode::IconMode) {
        if (!model.isRenaming) {
            rd.textLines = buildDesktopRootLines(renderText, fm, rd.textRect.width(), model.isFullNameExpanded ? 64 : 2);
            visibleTextHeight = qMax(1, rd.textLines.size()) * fm.lineSpacing();
        }
        rd.textOptions.alignment = Qt::AlignHCenter | Qt::AlignTop; rd.textOptions.outlineWidth = 1;
    } else {
        if (!model.isRenaming) {
            rd.textLines << fm.elidedText(renderText, Qt::ElideRight, rd.textRect.width());
            visibleTextHeight = fm.lineSpacing();
        }
        rd.textOptions.alignment = Qt::AlignVCenter | Qt::AlignLeft; rd.textOptions.outlineWidth = 1;
    }
    if (visibleTextHeight <= 0) {
        visibleTextHeight = qMax(model.visibleTextHeight, fm.lineSpacing());
    }
    const int effectiveHeight = desiredDesktopItemHeight(model, rd, params, itemHeight, visibleTextHeight, fm.lineSpacing());
    rd.textRect.setHeight(qMax(sp(18), effectiveHeight - (textTop - model.position.y())));
    rd.itemRect = QRect(model.position, QSize(itemWidth, effectiveHeight));
    DesktopRootItemModel modelForGeometry = model;
    modelForGeometry.visibleTextHeight = visibleTextHeight;
    rd.selectionContentRect = buildSelectionContentRect(modelForGeometry, rd, params.dpiScale);
    rd.renameEditorRect = rd.textRect;
    rd.renameEditorRect.setHeight(qMax(sp(22), rd.renameEditorRect.height()));
    rd.staticContentRect = rd.iconRect.united(rd.textRect);
    if (!rd.shortcutArrowRect.isNull()) {
        rd.staticContentRect = rd.staticContentRect.united(rd.shortcutArrowRect);
    }
    rd.outerHighlightRect = rd.selectionContentRect.adjusted(-sp(3), -sp(3), sp(3), sp(3));
    rd.innerHighlightRect = rd.selectionContentRect.adjusted(sp(1), sp(1), -sp(1), -sp(1));
    rd.outerHighlightRadius = sp(8);
    rd.innerHighlightRadius = sp(2);
    rd.selectionBorderWidth = qMax<qreal>(1.0, params.dpiScale * 0.9);
    rd.textOptions.textColor = QColor(255, 255, 255); rd.textOptions.outlineColor = QColor(0, 0, 0, 105); rd.textOptions.outlineOffset = QPoint(0, 1);
    rd.textOptions.glowColor = QColor(0, 0, 0, 52); rd.textOptions.glowOffset = QPoint(0, 1); rd.textOptions.largeGlowRadius = 1; rd.textOptions.tightGlowRadius = 1;
    rd.selected = model.isSelected;
    rd.hovered = model.isHovered && !model.isSelected;
    rd.cutMarked = model.isCutMarked;
    rd.expandedFullName = model.isFullNameExpanded;
    if (buildStaticCache) {
        prepareDesktopRootItemStaticContentCache(rd);
    }
    return rd;
}

DesktopRootItemRenderData localizeDesktopRootItemRenderData(
    const DesktopRootItemRenderData& item,
    const QPoint& origin)
{
    DesktopRootItemRenderData localized = item;
    const QPoint offset = -origin;
    localized.itemRect.translate(offset);
    localized.iconRect.translate(offset);
    localized.textRect.translate(offset);
    localized.renameEditorRect.translate(offset);
    localized.shortcutArrowRect.translate(offset);
    localized.selectionContentRect.translate(offset);
    localized.staticContentRect.translate(offset);
    localized.outerHighlightRect.translate(offset);
    localized.innerHighlightRect.translate(offset);
    return localized;
}

QRect desktopRootItemHighlightDirtyRect(const DesktopRootItemState& state)
{
    return desktopRootItemHighlightDirtyRect(state.model.renderData);
}

bool openDesktopRootItem(const DesktopRootItemModel& model)
{
    if (model.filePath.isEmpty()) {
        return false;
    }

    const QString nativePath = QDir::toNativeSeparators(model.filePath);
    if (QFileInfo(nativePath).isDir()) {
        const QString explorerArgument = QStringLiteral("\"%1\"").arg(nativePath);
        HINSTANCE result = ShellExecuteW(nullptr,
            L"open",
            L"explorer.exe",
            reinterpret_cast<LPCWSTR>(explorerArgument.utf16()),
            nullptr,
            SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(result) > 32;
    }

    CSystemApi::File_RightMenuOperations(nativePath, Z_OPEN);
    return true;
}
