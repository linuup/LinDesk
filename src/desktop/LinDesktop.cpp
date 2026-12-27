#include "ui/hub/WallpaperStudioWindow.h"
#include "desktop/LinDesktop.h"
#include "desktop/ListView.h"
#include "desktop/RenameManager.h"
#include "desktop/widgets/runtime_export.h"
#include "box/BoxManager.h"
#include "box/LinBox_Internal.h"
#include "ui/Fluent/FluentDialog.h"
#include "ui/Fluent/FluentInfoTip.h"
#include <QLocalServer>
#include <QLocalSocket>
#include "services/AppPaths.h"
#include "services/CrashHandler.h"
#include "services/DpiCoordinateHelper.h"
#include "services/power/WallpaperPowerStateManager.h"
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QImageReader>
#include <QFileInfo>
#include <QThreadPool>
#include <QtMath>
#include <QSettings>
#include <QAction>
#include <QMenu>
#include <QFontDatabase>
#include <QWindow>
#include <QProcess>
#include <QDebug>
#include <psapi.h>
#include <shellapi.h>


namespace {
QPointer<LinDesktop> g_desktopHostWindowMonitorOwner;
QPointer<LinDesktop> g_primaryDesktopInstance;

HWND findCurrentProcessTrayMessageHwnd()
{
    HWND foundHwnd = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM lParam) -> BOOL {
        wchar_t className[128] = {};
        if (GetClassNameW(hwnd, className, 127) > 0) {
            if (wcsstr(className, L"QTrayIcon") != nullptr ||
                wcsstr(className, L"QSystemTrayIcon") != nullptr) {
                *reinterpret_cast<HWND*>(lParam) = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&foundHwnd));
    return foundHwnd;
}

void sweepToolbarForStaleTrayIcons(HWND hToolbar)
{
    if (!hToolbar || !IsWindow(hToolbar)) {
        return;
    }
    RECT rc = {};
    if (!GetClientRect(hToolbar, &rc) || rc.right <= 0 || rc.bottom <= 0) {
        if (!GetWindowRect(hToolbar, &rc)) {
            return;
        }
        rc.right = rc.right - rc.left;
        rc.bottom = rc.bottom - rc.top;
        rc.left = 0;
        rc.top = 0;
    }
    const int width = qBound(64, static_cast<int>(rc.right), 800);
    const int height = qBound(48, static_cast<int>(rc.bottom), 600);
    for (int y = 8; y < height; y += 16) {
        for (int x = 8; x < width; x += 16) {
            PostMessageW(hToolbar, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        }
    }
}

void purgeStaleSystemTrayIcons(const QString& configPath)
{
    // 1. 若上次运行记录了托盘底层消息窗口 HWND 且已非当前进程存活窗口，直接通知 Explorer 移除
    if (!configPath.isEmpty()) {
        QSettings settings(configPath, QSettings::IniFormat);
        const qulonglong rawHwnd = settings.value(QStringLiteral("Tray/LastNotifyHwnd"), 0ULL).toULongLong();
        if (rawHwnd != 0) {
            HWND oldHwnd = reinterpret_cast<HWND>(static_cast<quintptr>(rawHwnd));
            DWORD ownerPid = 0;
            if (IsWindow(oldHwnd)) {
                GetWindowThreadProcessId(oldHwnd, &ownerPid);
            }
            if (!IsWindow(oldHwnd) || ownerPid != GetCurrentProcessId()) {
                for (UINT uid = 0; uid <= 2; ++uid) {
                    NOTIFYICONDATAW nid = {};
                    nid.cbSize = sizeof(nid);
                    nid.hWnd = oldHwnd;
                    nid.uID = uid;
                    Shell_NotifyIconW(NIM_DELETE, &nid);
                }
            }
        }
    }

    // 2. 向任务栏通知区域与溢出面板 ToolbarWindow32 投递非侵入式 WM_MOUSEMOVE，使 Explorer 自动淘汰所有失效进程残留图标
    if (HWND hShellTray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND hTrayNotify = FindWindowExW(hShellTray, nullptr, L"TrayNotifyWnd", nullptr)) {
            if (HWND hSysPager = FindWindowExW(hTrayNotify, nullptr, L"SysPager", nullptr)) {
                sweepToolbarForStaleTrayIcons(FindWindowExW(hSysPager, nullptr, L"ToolbarWindow32", nullptr));
            }
            sweepToolbarForStaleTrayIcons(FindWindowExW(hTrayNotify, nullptr, L"ToolbarWindow32", nullptr));
        }
    }
    if (HWND hOverflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        sweepToolbarForStaleTrayIcons(FindWindowExW(hOverflow, nullptr, L"ToolbarWindow32", nullptr));
    }
}

void recordCurrentProcessTrayHwnd(const QString& configPath)
{
    HWND trayHwnd = findCurrentProcessTrayMessageHwnd();
    CrashHandler::registerTrayWindow(trayHwnd);
    if (!configPath.isEmpty() && trayHwnd) {
        QSettings settings(configPath, QSettings::IniFormat);
        settings.setValue(QStringLiteral("Tray/LastNotifyHwnd"),
                          static_cast<qulonglong>(reinterpret_cast<quintptr>(trayHwnd)));
        settings.sync();
    }
}

QIcon createFluentTrayMenuIcon(char16_t glyphCode, const QColor& color = QColor("#1b1b1b"))
{
    static bool s_fontLoaded = false;
    if (!s_fontLoaded) {
        s_fontLoaded = true;
        QFontDatabase::addApplicationFont(QStringLiteral(":/Assets/Segoe Fluent Icons.ttf"));
    }

    QIcon icon;
    for (int px : { 16, 20, 24, 32 }) {
        QPixmap pix(px, px);
        pix.fill(Qt::transparent);
        QPainter p(&pix);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        QFont font(QStringLiteral("Segoe Fluent Icons"));
        font.setPixelSize(qMax(12, qRound(px * 0.82)));
        p.setFont(font);
        p.setPen(color);
        p.drawText(QRect(0, 0, px, px), Qt::AlignCenter, QString(QChar(glyphCode)));
        icon.addPixmap(pix);
    }
    return icon;
}

struct WallpaperLoadResult {
    QString path;
    qint64 mtime = 0;
    qint64 fileSize = -1;
    bool unchanged = false;
    QImage fittedImage;
};

// Pure QImage aspect-fill crop & scale (thread-safe, avoids main-thread scaling)
QImage buildFittedWallpaperImage(const QImage& source, const QSize& targetPhysicalSize)
{
    if (source.isNull() || !targetPhysicalSize.isValid() || targetPhysicalSize.isEmpty()) {
        return QImage();
    }

    if (source.size() == QSize(1, 1)) {
        QImage fitted(targetPhysicalSize, QImage::Format_RGB32);
        fitted.fill(source.pixelColor(0, 0));
        return fitted;
    }

    const QSize srcSize = source.size();
    const double scale = qMax(double(targetPhysicalSize.width()) / srcSize.width(),
                              double(targetPhysicalSize.height()) / srcSize.height());
    const int cropW = qBound(1, qRound(targetPhysicalSize.width() / scale), srcSize.width());
    const int cropH = qBound(1, qRound(targetPhysicalSize.height() / scale), srcSize.height());
    const QRect cropRect((srcSize.width() - cropW) / 2,
                         (srcSize.height() - cropH) / 2,
                         cropW,
                         cropH);

    QImage cropped = (cropRect == source.rect()) ? source : source.copy(cropRect);
    if (cropped.size() != targetPhysicalSize) {
        cropped = cropped.scaled(targetPhysicalSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    if (cropped.format() != QImage::Format_RGB32 && cropped.format() != QImage::Format_ARGB32_Premultiplied) {
        cropped = cropped.convertToFormat(QImage::Format_RGB32);
    }
    return cropped;
}

// 解码壁纸：若原图大于目标尺寸，解码阶段直接缩到"刚好覆盖目标"的大小，避免先解出整张原图（如 4K 约 33MB）造成内存峰值。
QImage loadWallpaperImageScaled(const QString& path, const QSize& targetSize)
{
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    if (targetSize.isValid()) {
        const QSize original = reader.size();
        if (original.isValid() && !original.isEmpty()
            && (original.width() > targetSize.width() || original.height() > targetSize.height())) {
            const double scale = qMax(double(targetSize.width()) / original.width(),
                                      double(targetSize.height()) / original.height());
            if (scale < 1.0) {
                const QSize scaledSize(qMax(1, qCeil(original.width() * scale)),
                                       qMax(1, qCeil(original.height() * scale)));
                reader.setScaledSize(scaledSize);
            }
        }
    }
    return reader.read();
}

static const char* kSingleInstanceServerName = "LinDesk_SingleInstance_IPC";

static UINT getRestoreWindowMessage()
{
    static const UINT s_msg = RegisterWindowMessageW(L"LINDESK_IPC_RESTORE_MSG");
    return s_msg;
}

static UINT getShowTrayWindowMessage()
{
    static const UINT s_msg = RegisterWindowMessageW(L"LINDESK_IPC_SHOW_TRAY_MSG");
    return s_msg;
}

static void sendSingleInstanceCommand(const QString& cmd)
{
    // Channel 1: QLocalSocket Named Pipe
    QLocalSocket socket;
    socket.connectToServer(QString::fromLatin1(kSingleInstanceServerName));
    if (socket.waitForConnected(600)) {
        socket.write(cmd.toUtf8() + "\n");
        socket.flush();
        socket.waitForBytesWritten(600);
        socket.disconnectFromServer();
    }

    // Channel 2: Direct Win32 message delivery to LinDesk host window (bypassing WorkerW child-window broadcast barrier)
    const UINT msg = (cmd == QStringLiteral("RESTORE")) ? getRestoreWindowMessage() : getShowTrayWindowMessage();
    HWND hostHwnd = reinterpret_cast<HWND>(GetPropW(GetDesktopWindow(), L"LinDesk_HostHwnd"));
    if (hostHwnd && IsWindow(hostHwnd)) {
        PostMessageW(hostHwnd, msg, 0, 0);
    }
    HWND desktopHwnd = CSystemApi::FindRealDesktop();
    if (desktopHwnd) {
        EnumChildWindows(desktopHwnd, [](HWND hwnd, LPARAM lParam) -> BOOL {
            WCHAR title[64] = {0};
            GetWindowTextW(hwnd, title, 63);
            if (wcscmp(title, L"LinDesk") == 0) {
                PostMessageW(hwnd, static_cast<UINT>(lParam), 0, 0);
                return FALSE;
            }
            return TRUE;
        }, static_cast<LPARAM>(msg));
    }
    PostMessageW(HWND_BROADCAST, msg, 0, 0);
}

// Secondary instance dialog removed in favor of silent single-instance activation

void CALLBACK desktopHostWindowEventProc(HWINEVENTHOOK,
                                         DWORD event,
                                         HWND hwnd,
                                         LONG idObject,
                                         LONG idChild,
                                         DWORD,
                                         DWORD)
{
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) {
        return;
    }

    if (g_desktopHostWindowMonitorOwner) {
        QMetaObject::invokeMethod(
            g_desktopHostWindowMonitorOwner,
            [owner = g_desktopHostWindowMonitorOwner, hwnd, event]() {
                if (owner) {
                    owner->handleDesktopHostWindowEvent(hwnd, event);
                }
            },
            Qt::QueuedConnection);
    }
}

QRect nativeDesktopWindowRect(HWND hwnd)
{
    RECT rect = {};
    if (!hwnd || !GetWindowRect(hwnd, &rect)) {
        return {};
    }

    return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
}

QRect virtualDesktopGeometry()
{
    QRect virtualRect;
    const auto screens = QGuiApplication::screens();
    for (QScreen* s : screens) {
        if (s) {
            virtualRect = virtualRect.united(s->geometry());
        }
    }
    if (virtualRect.isEmpty() && QGuiApplication::primaryScreen()) {
        virtualRect = QGuiApplication::primaryScreen()->geometry();
    }
    return virtualRect.isValid() ? virtualRect : QRect(0, 0, 1920, 1080);
}

void logDesktopDpiTrace(const char* source, QWidget* widget, const QRect& suggestedNativeRect = QRect())
{
    QScreen* screen = widget ? widget->screen() : nullptr;
    if (!screen) {
        screen = QApplication::primaryScreen();
    }

    const HWND hwnd = widget ? reinterpret_cast<HWND>(widget->winId()) : nullptr;
    qDebug() << "[DpiTrace][LinDesktop]"
             << "source=" << source
             << "qtGeometry=" << (widget ? widget->geometry() : QRect())
             << "qtFrameGeometry=" << (widget ? widget->frameGeometry() : QRect())
             << "nativeWindowRect=" << nativeDesktopWindowRect(hwnd)
             << "suggestedNativeRect=" << suggestedNativeRect
             << "nativeDpi=" << (hwnd ? GetDpiForWindow(hwnd) : 0)
             << "widgetDpr=" << (widget ? widget->devicePixelRatioF() : 0.0)
             << "screenDpr=" << (screen ? screen->devicePixelRatio() : 0.0)
             << "screenGeometry=" << (screen ? screen->geometry() : QRect())
             << "screenAvailable=" << (screen ? screen->availableGeometry() : QRect());
}
}

LinDesktop::LinDesktop(QWidget* parent)
    : QWidget(parent)
{
    m_singleInstanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\LinDesk_SingleInstance");
    const DWORD mutexErr = GetLastError();
    if (!m_singleInstanceMutex || mutexErr == ERROR_ALREADY_EXISTS) {
        if (m_singleInstanceMutex) {
            CloseHandle(m_singleInstanceMutex);
            m_singleInstanceMutex = nullptr;
        }
        m_isSecondaryInstance = true;
        return;
    }

    m_configPath = AppPaths::configFilePath();
    g_primaryDesktopInstance = this;
    {
        QSettings settings(m_configPath, QSettings::IniFormat);
        m_isFirstLaunch = settings.value("Firslanuch", true).toBool();
    }

    setWindowTitle(tr("LinDesk"));
    setObjectName("LinDesk");
    setGeometry(virtualDesktopGeometry());
    setFocusPolicy(Qt::StrongFocus);
    initializeTrayIcon();

    // setAttribute(Qt::WA_TranslucentBackground);

    m_transitionAnimation = new QVariantAnimation(this);
    m_transitionAnimation->setDuration(m_transitionDuration);
    m_transitionAnimation->setStartValue(0.0f);
    m_transitionAnimation->setEndValue(1.0f);
    m_transitionAnimation->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_transitionAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        setTransitionOpacity(value.toFloat());
    });
    connect(m_transitionAnimation, &QVariantAnimation::finished, this, [this]() {
        m_prevScaledBackImagePixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        m_transitionOpacity = 1.0f;
        update();
    });
    // Synchronously load wallpaper on cold startup so m_scaledBackImagePixmap is ready on first paint
    loadBackImageSync();

    listView = ListView::instance(this);
    listView->setGeometry(rect());
    listView->show();

    selectArea = new SelectArea(listView);
    selectArea->syncToRect(listView->rect());
    selectArea->lower();
    setFocusProxy(listView);

    embedToDesktop();
    m_shellHookMessage = RegisterWindowMessageW(L"SHELLHOOK");
    m_shellHookRegistered = RegisterShellHookWindow(reinterpret_cast<HWND>(winId())) != FALSE;
    qDebug() << "[LinDesktop] shell hook"
             << "registered=" << m_shellHookRegistered
             << "message=" << m_shellHookMessage
             << "hwnd=" << QString::number(static_cast<quintptr>(winId()), 16);
    startDesktopHostWindowMonitor();

    m_monitor = new DesktopInfoMonitor(this);
    m_monitor->startListening();
    connect(m_monitor, &DesktopInfoMonitor::wallpaperChanged, this, &LinDesktop::onWallpaperChanged);

    m_wallpaperLoadTimer = new QTimer(this);
    m_wallpaperLoadTimer->setSingleShot(true);
    m_wallpaperLoadTimer->setInterval(180);
    connect(m_wallpaperLoadTimer, &QTimer::timeout, this, &LinDesktop::loadBackImage);
    QTimer::singleShot(800, this, &LinDesktop::checkFirstLaunchPrompt);
    QTimer::singleShot(0, this, [this]() {
        if (windowHandle()) {
            m_windowScreenChangedConnection = connect(
                windowHandle(),
                &QWindow::screenChanged,
                this,
                [this](QScreen* screen) {
                    connectScreenSignals(screen);
                    handleDpiOrScreenMetricsChanged();
                });
        }
        connectScreenSignals(screen());
        handleDpiOrScreenMetricsChanged();
    });

    m_restoreWindowMessage = getRestoreWindowMessage();
    m_showTrayWindowMessage = getShowTrayWindowMessage();
#ifdef Q_OS_WIN
    if (HWND hwnd = reinterpret_cast<HWND>(winId())) {
        ChangeWindowMessageFilterEx(hwnd, m_restoreWindowMessage, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd, m_showTrayWindowMessage, MSGFLT_ALLOW, nullptr);
        SetPropW(GetDesktopWindow(), L"LinDesk_HostHwnd", reinterpret_cast<HANDLE>(hwnd));
    }
#endif
    startSingleInstanceServer();
}

LinDesktop::~LinDesktop()
{
    RemovePropW(GetDesktopWindow(), L"LinDesk_HostHwnd");
    if (m_shellHookRegistered) {
        DeregisterShellHookWindow(reinterpret_cast<HWND>(winId()));
    }
    stopDesktopHostWindowMonitor();

    if (m_ipcServer) {
        m_ipcServer->close();
        delete m_ipcServer;
        m_ipcServer = nullptr;
    }

    cleanupTrayIcon();

    if (g_primaryDesktopInstance == this) {
        g_primaryDesktopInstance.clear();
    }

    if (m_singleInstanceMutex) {
        ReleaseMutex(m_singleInstanceMutex);
        CloseHandle(m_singleInstanceMutex);
        m_singleInstanceMutex = nullptr;
    }
}

void LinDesktop::setTransitionOpacity(float opacity)
{
    m_transitionOpacity = opacity;
    update();
}

void LinDesktop::setTransitionDuration(int ms)
{
    m_transitionDuration = ms;
    if (m_transitionAnimation) {
        m_transitionAnimation->setDuration(ms);
    }
}

bool LinDesktop::showDefaultWallpaper() const
{
    QSettings settings(m_configPath, QSettings::IniFormat);
    return settings.value("General/ShowDefaultWallpaper", true).toBool();
}

void LinDesktop::setShowDefaultWallpaper(bool show)
{
    QSettings settings(m_configPath, QSettings::IniFormat);
    settings.setValue("General/ShowDefaultWallpaper", show);
    settings.sync();

    if (show) {
        loadBackImage();
    } else {
        m_backImagePixmap = QPixmap();
        m_scaledBackImagePixmap = QPixmap();
        m_blurredWallpaperPixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        m_prevScaledBackImagePixmap = QPixmap();
        m_currentWallpaperPath.clear();
        m_currentWallpaperMtime = 0;
        m_currentWallpaperSize = -1;
        m_pendingWallpaperPath.clear();
        m_fallbackWallpaperPath.clear();
        ++m_wallpaperLoadRequestId;
        ++m_blurWallpaperRequestId;
        update();
    }
}

void LinDesktop::onWallpaperChanged()
{
    if (!showDefaultWallpaper()) {
        return;
    }
    qDebug() << "[LinDesktop] Wallpaper registry change detected, debouncing...";
    m_wallpaperLoadTimer->start();
}

void LinDesktop::loadBackImage()
{
    loadBackImageInternal(false);
}

void LinDesktop::loadBackImageSync()
{
    loadBackImageInternal(true);
}

void LinDesktop::loadBackImageInternal(bool sync)
{
    if (!showDefaultWallpaper()) {
        m_backImagePixmap = QPixmap();
        m_scaledBackImagePixmap = QPixmap();
        m_blurredWallpaperPixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        m_prevScaledBackImagePixmap = QPixmap();
        m_currentWallpaperPath.clear();
        m_currentWallpaperMtime = 0;
        m_currentWallpaperSize = -1;
        m_pendingWallpaperPath.clear();
        m_fallbackWallpaperPath.clear();
        ++m_wallpaperLoadRequestId;
        ++m_blurWallpaperRequestId;
        update();
        return;
    }

    const qreal dpr = qMax<qreal>(1.0, devicePixelRatioF());
    const QSize logicalWallpaperSize = size().isValid() && !size().isEmpty()
        ? size()
        : (QApplication::primaryScreen() ? QApplication::primaryScreen()->geometry().size() : QSize(1920, 1080));
    const QSize wallpaperTargetSize(qMax(1, qRound(logicalWallpaperSize.width() * dpr)),
                                    qMax(1, qRound(logicalWallpaperSize.height() * dpr)));

    if (sync) {
        const QString path = SysInfoUtil::GetRobustWallpaperPath();
        qDebug() << "[LinDesktop] Loading wallpaper from:" << path << "(sync cold start)";
        m_pendingWallpaperPath.clear();
        if (path.isEmpty()) {
            applyFallbackWallpaper(QString(), QStringLiteral("wallpaper path is empty"));
            return;
        }
        const QFileInfo fi(path);
        const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
        const qint64 fileSize = fi.exists() ? fi.size() : -1;
        const QImage image = loadWallpaperImageScaled(path, wallpaperTargetSize);
        const QImage fitted = buildFittedWallpaperImage(image, wallpaperTargetSize);
        if (fitted.isNull()) {
            applyFallbackWallpaper(path, QStringLiteral("failed to decode wallpaper"));
        } else {
            applyFittedWallpaper(path, mtime, fileSize, fitted, dpr);
        }
        return;
    }

    const quint64 requestId = ++m_wallpaperLoadRequestId;
    const QString currentPath = m_currentWallpaperPath;
    const qint64 currentMtime = m_currentWallpaperMtime;
    const qint64 currentSize = m_currentWallpaperSize;
    const bool hasCurrentPixmap = !m_scaledBackImagePixmap.isNull();

    auto* watcher = new QFutureWatcher<WallpaperLoadResult>(this);
    connect(watcher, &QFutureWatcher<WallpaperLoadResult>::finished, this, [this, watcher, requestId, dpr]() {
        const WallpaperLoadResult result = watcher->result();
        watcher->deleteLater();

        if (requestId != m_wallpaperLoadRequestId || !showDefaultWallpaper()) {
            return;
        }

        m_pendingWallpaperPath.clear();
        if (result.unchanged) {
            return;
        }
        if (result.path.isEmpty()) {
            applyFallbackWallpaper(QString(), QStringLiteral("wallpaper path is empty"));
            return;
        }
        if (result.fittedImage.isNull()) {
            applyFallbackWallpaper(result.path, QStringLiteral("failed to decode wallpaper"));
            return;
        }

        applyFittedWallpaper(result.path, result.mtime, result.fileSize, result.fittedImage, dpr);
    });
    watcher->setFuture(QtConcurrent::run([wallpaperTargetSize, currentPath, currentMtime, currentSize, hasCurrentPixmap]() -> WallpaperLoadResult {
        WallpaperLoadResult res;
        res.path = SysInfoUtil::GetRobustWallpaperPath();
        if (res.path.isEmpty()) {
            return res;
        }
        const QFileInfo fi(res.path);
        res.mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
        res.fileSize = fi.exists() ? fi.size() : -1;

        if (hasCurrentPixmap &&
            res.path == currentPath &&
            res.mtime == currentMtime &&
            res.fileSize == currentSize) {
            res.unchanged = true;
            return res;
        }

        const QImage decoded = loadWallpaperImageScaled(res.path, wallpaperTargetSize);
        res.fittedImage = buildFittedWallpaperImage(decoded, wallpaperTargetSize);
        return res;
    }));
}

void LinDesktop::applyFittedWallpaper(const QString& path, qint64 mtime, qint64 fileSize, const QImage& fittedImage, qreal dpr)
{
    if (fittedImage.isNull()) {
        return;
    }

    m_currentWallpaperPath = path;
    m_currentWallpaperMtime = mtime;
    m_currentWallpaperSize = fileSize;
    m_fallbackWallpaperPath.clear();

    if (!m_scaledBackImagePixmap.isNull()) {
        m_prevScaledBackImagePixmap = m_scaledBackImagePixmap;
    }

    QPixmap fittedPixmap = QPixmap::fromImage(fittedImage);
    if (dpr > 1.0) {
        fittedPixmap.setDevicePixelRatio(dpr);
    }
    m_scaledBackImagePixmap = fittedPixmap;
    m_backImagePixmap = QPixmap();
    m_prevBackImagePixmap = QPixmap();

    if (!m_prevScaledBackImagePixmap.isNull()) {
        m_transitionAnimation->stop();
        m_transitionAnimation->start();
    } else {
        m_prevScaledBackImagePixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        m_transitionOpacity = 1.0f;
        update();
    }

    // Rebuild blurred box backdrop asynchronously so frame 0 of crossfade is never blocked
    rebuildBlurredWallpaperPixmap();
}

void LinDesktop::applyLoadedWallpaper(const QString& path, const QImage& image)
{
    if (image.isNull()) {
        return;
    }

    const qreal dpr = qMax<qreal>(1.0, devicePixelRatioF());
    const QSize targetLogicalSize = size().isValid() && !size().isEmpty()
        ? size()
        : image.size();
    const QSize targetPhysicalSize(qMax(1, qRound(targetLogicalSize.width() * dpr)),
                                   qMax(1, qRound(targetLogicalSize.height() * dpr)));
    const QImage fitted = buildFittedWallpaperImage(image, targetPhysicalSize);
    const QFileInfo fi(path);
    applyFittedWallpaper(path,
                         fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0,
                         fi.exists() ? fi.size() : -1,
                         fitted,
                         dpr);
}

void LinDesktop::applyFallbackWallpaper(const QString& path, const QString& reason)
{
    const QString fallbackKey = path.isEmpty() ? QStringLiteral("__black_wallpaper__") : path;
    if (m_fallbackWallpaperPath == fallbackKey && !m_scaledBackImagePixmap.isNull()) {
        return;
    }

    qDebug() << "[LinDesktop] Using generated black wallpaper fallback:" << reason << "path=" << path;

    if (!m_scaledBackImagePixmap.isNull()) {
        m_prevScaledBackImagePixmap = m_scaledBackImagePixmap;
    }

    QPixmap fallback(1, 1);
    fallback.fill(Qt::black);
    m_backImagePixmap = fallback;
    m_currentWallpaperPath = fallbackKey;
    m_fallbackWallpaperPath = fallbackKey;
    rebuildScaledWallpaperPixmaps();

    if (!m_prevScaledBackImagePixmap.isNull()) {
        m_transitionAnimation->stop();
        m_transitionAnimation->start();
    } else {
        m_prevScaledBackImagePixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        m_transitionOpacity = 1.0f;
        update();
    }
}

void LinDesktop::rebuildScaledWallpaperPixmaps()
{
    const QSize targetLogicalSize = size();
    if (!targetLogicalSize.isValid()) {
        m_scaledBackImagePixmap = QPixmap();
        m_blurredWallpaperPixmap = QPixmap();
        m_prevScaledBackImagePixmap = QPixmap();
        m_backImagePixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        return;
    }

    const qreal dpr = qMax<qreal>(1.0, devicePixelRatioF());
    const QSize targetPhysicalSize(qMax(1, qRound(targetLogicalSize.width() * dpr)),
                                  qMax(1, qRound(targetLogicalSize.height() * dpr)));

    // 若当前尺寸已匹配且已经生成过 scaled pixmap，无需重复重构
    if (!m_scaledBackImagePixmap.isNull() && m_scaledBackImagePixmap.size() == targetPhysicalSize && qFuzzyCompare(m_scaledBackImagePixmap.devicePixelRatio(), dpr) && m_backImagePixmap.isNull()) {
        return;
    }

    // 若原图已释放但窗口发生 resize，从当前壁纸路径重新按需读取原图
    if (m_backImagePixmap.isNull() && !m_currentWallpaperPath.isEmpty()) {
        if (m_fallbackWallpaperPath == m_currentWallpaperPath) {
            QPixmap fallback(1, 1);
            fallback.fill(Qt::black);
            m_backImagePixmap = fallback;
        } else {
            const QImage img = loadWallpaperImageScaled(m_currentWallpaperPath, targetPhysicalSize);
            if (!img.isNull()) {
                m_backImagePixmap = QPixmap::fromImage(img);
            }
        }
    }

    const auto buildFittedPixmap = [targetPhysicalSize, dpr](const QPixmap& source) {
        if (source.isNull()) {
            return QPixmap();
        }
        if (source.size() == QSize(1, 1)) {
            QPixmap fitted(targetPhysicalSize);
            fitted.fill(source.toImage().pixelColor(0, 0));
            if (dpr > 1.0) fitted.setDevicePixelRatio(dpr);
            return fitted;
        }

        QPixmap fitted(targetPhysicalSize);
        fitted.fill(Qt::transparent);

        QPainter painter(&fitted);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);

        QPixmap scaled = source.scaled(targetPhysicalSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const int x = (targetPhysicalSize.width() - scaled.width()) / 2;
        const int y = (targetPhysicalSize.height() - scaled.height()) / 2;
        painter.drawPixmap(x, y, scaled);
        if (dpr > 1.0) {
            fitted.setDevicePixelRatio(dpr);
        }
        return fitted;
    };

    if (!m_backImagePixmap.isNull()) {
        m_scaledBackImagePixmap = buildFittedPixmap(m_backImagePixmap);
        // 生成 m_scaledBackImagePixmap 之后释放 m_backImagePixmap 原图，避免常驻占用多份显存/内存
        m_backImagePixmap = QPixmap();
        m_prevBackImagePixmap = QPixmap();
        rebuildBlurredWallpaperPixmap();
    }
}

void LinDesktop::rebuildBlurredWallpaperPixmap()
{
    if (m_scaledBackImagePixmap.isNull()) {
        ++m_blurWallpaperRequestId;
        m_blurredWallpaperPixmap = QPixmap();
        return;
    }

    // Skip blur computation completely when no visible glass LinBox exists
    bool hasVisibleGlassBox = false;
    if (BoxManager* bm = BoxManager::instance()) {
        for (const auto& boxPtr : bm->allBoxes()) {
            if (LinBox* box = boxPtr.data()) {
                if (box->isVisible() && box->glassEffect()) {
                    hasVisibleGlassBox = true;
                    break;
                }
            }
        }
    }
    if (!hasVisibleGlassBox) {
        ++m_blurWallpaperRequestId;
        m_blurredWallpaperPixmap = QPixmap();
        return;
    }

    const QSize physSize = m_scaledBackImagePixmap.size();
    const qreal dpr = qMax<qreal>(1.0, m_scaledBackImagePixmap.devicePixelRatio());
    constexpr int kDownsample = 4;
    const QSize downSize(qMax(1, physSize.width() / kDownsample),
                         qMax(1, physSize.height() / kDownsample));

    // Render directly into a 1/4-scale QImage (< 1ms on main thread)
    QImage downComposite(downSize, QImage::Format_ARGB32_Premultiplied);
    downComposite.fill(Qt::transparent);
    {
        QPainter painter(&downComposite);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawPixmap(QRect(QPoint(0, 0), downSize), m_scaledBackImagePixmap);
        if (listView && width() > 0 && height() > 0) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setRenderHint(QPainter::TextAntialiasing, true);
            painter.scale(static_cast<qreal>(downSize.width()) / width(),
                          static_cast<qreal>(downSize.height()) / height());
            listView->paintDesktopIconsTo(painter);
            painter.restore();
        }
    }

    const quint64 blurReqId = ++m_blurWallpaperRequestId;
    QPointer<LinDesktop> self(this);
    QThreadPool::globalInstance()->start([self, downComposite, downSize, blurReqId]() {
        // Keep the blurred backdrop at 1/4 resolution (~94% memory reduction) and skip baking noise
        const QImage blurredImg = buildAcrylicWallpaperFromDownsampled(downComposite, downSize, 1.0, false);
        if (!self || blurredImg.isNull()) {
            return;
        }
        QMetaObject::invokeMethod(self, [self, blurredImg, blurReqId]() {
            if (!self || self->m_blurWallpaperRequestId != blurReqId) {
                return;
            }
            self->m_blurredWallpaperPixmap = QPixmap::fromImage(blurredImg);
            if (BoxManager* bm = BoxManager::instance()) {
                for (const auto& boxPtr : bm->allBoxes()) {
                    if (LinBox* box = boxPtr.data()) {
                        if (box->isVisible() && box->glassEffect()) {
                            box->update();
                        }
                    }
                }
            }
        }, Qt::QueuedConnection);
    });
}

void LinDesktop::requestHoverEffect()
{
}

void LinDesktop::connectScreenSignals(QScreen* screen)
{
    if (m_connectedScreen == screen) {
        return;
    }

    if (m_connectedScreen) {
        disconnect(m_screenGeometryChangedConnection);
        disconnect(m_screenDpiChangedConnection);
    }

    m_connectedScreen = screen ? screen : QApplication::primaryScreen();
    if (!m_connectedScreen) {
        return;
    }

    m_screenGeometryChangedConnection = connect(
        m_connectedScreen,
        &QScreen::geometryChanged,
        this,
        [this](const QRect&) {
            handleDpiOrScreenMetricsChanged();
        });
    m_screenDpiChangedConnection = connect(
        m_connectedScreen,
        &QScreen::logicalDotsPerInchChanged,
        this,
        [this](qreal) {
            handleDpiOrScreenMetricsChanged();
        });
}

void LinDesktop::handleDpiOrScreenMetricsChanged()
{
    QScreen* activeScreen = screen();
    if (!activeScreen && windowHandle()) {
        activeScreen = windowHandle()->screen();
    }
    if (!activeScreen) {
        activeScreen = QApplication::primaryScreen();
    }
    if (!activeScreen) {
        return;
    }

    const QRect targetGeometry = m_isEmbedded
        ? virtualDesktopGeometry()
        : geometry();

    if (m_isEmbedded && geometry() != targetGeometry) {
        setGeometry(targetGeometry);
    }

    if (listView) {
        listView->setGeometry(rect());
        listView->refreshForDpiChange();
    }

    rebuildScaledWallpaperPixmaps();
    if (selectArea) {
        selectArea->syncToRect(listView ? listView->rect() : rect());
    }
    update();
}

void LinDesktop::clearSelectionOverlay()
{
    if (!selectArea) {
        return;
    }

    const QRect previousRect = selectArea->selectionRect();
    selectArea->clearAndHide();
    if (!previousRect.isNull()) {
        if (listView) {
            const QRect dirtyRect = previousRect.adjusted(-2, -2, 2, 2);
            listView->update(dirtyRect);
            const QPoint topLeft = listView->mapTo(this, dirtyRect.topLeft());
            update(QRect(topLeft, dirtyRect.size()));
        } else {
            update(previousRect.adjusted(-2, -2, 2, 2));
        }
    }
}

void LinDesktop::checkFirstLaunchPrompt()
{
    if (m_firstLaunchPromptShown || !m_isFirstLaunch) {
        return;
    }

    m_firstLaunchPromptShown = true;

    auto markHandled = [this]() {
        QSettings writeSettings(m_configPath, QSettings::IniFormat);
        writeSettings.setValue("Firslanuch", false);
        writeSettings.sync();
        m_isFirstLaunch = false;
    };

    FluentDialog* dlg = new FluentDialog(nullptr);
    dlg->setDialogTitle(tr("Desktop Organization"));
    dlg->setMessage(tr("This appears to be the first launch. Do you want to organize the desktop now or keep the current Windows layout?"));
    listView->hide();
    dlg->addActionButton(tr("Organize Desktop"), FluentDialog::ActionType::Primary, [this, markHandled]() {
        markHandled();
        if (listView) {
            listView->sortItems(ListView::SortOrderType::SortByName_ASC);
            listView->updateRightMenuState();
            listView->applyAutoArrangeLayout(false, false);
            listView->update();
            listView->requestSaveBoxes();
            listView->createRecentModifiedItemsBox();
            listView->show();
        }
    });
    dlg->addActionButton(tr("Keep Windows Layout"), FluentDialog::ActionType::Secondary, [this, markHandled]() {
        markHandled();
        if (listView) {
            listView->show();
            listView->createRecentModifiedItemsBox();
        }
    });
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void LinDesktop::initializeTrayIcon()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }
    if (m_trayIcon) {
        syncTrayIconVisibility();
        return;
    }

    purgeStaleSystemTrayIcons(m_configPath);

    m_trayIcon = new QSystemTrayIcon(this);
    QIcon trayIcon = QApplication::windowIcon();
    if (trayIcon.isNull()) {
        trayIcon = QIcon(":/Assets/icon.png");
    }
    m_trayIcon->setIcon(trayIcon);
    m_trayIcon->setToolTip(tr("LinDesk"));

    m_trayMenu = new QMenu(this);
    m_trayMenu->setStyleSheet(
        "QMenu {"
        " background: #ffffff;"
        " color: #1b1b1b;"
        " border: 1px solid #e5e5e5;"
        " padding: 6px 4px;"
        " }"
        "QMenu::item {"
        " padding: 7px 16px 7px 12px;"
        " margin: 1px 4px;"
        " border-radius: 5px;"
        " font-size: 13px;"
        " background: transparent;"
        " color: #1b1b1b;"
        " }"
        "QMenu::item:selected {"
        " background: rgba(0, 0, 0, 0.06);"
        " color: #1b1b1b;"
        " }"
        "QMenu::item:disabled {"
        " color: #9e9e9e;"
        " }"
        "QMenu::icon {"
        " padding-left: 6px;"
        " }"
        "QMenu::separator {"
        " height: 1px;"
        " margin: 5px 10px;"
        " background: #ebebeb;"
        " }"
    );

    m_showAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE777, QColor("#0067c0")), tr("Restore Desktop Layer"));
    m_refreshAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE72C, QColor("#1b1b1b")), tr("Refresh Desktop"));
    m_trayMenu->addSeparator();

    m_newBoxAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE710, QColor("#1b1b1b")), tr("New Box"));
    m_organizeAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE8EC, QColor("#1b1b1b")), tr("Organize Desktop"));
    m_trayMenu->addSeparator();

    QIcon studioIcon(QStringLiteral(":/Assets/hub_icon.png"));
    if (studioIcon.isNull()) {
        studioIcon = createFluentTrayMenuIcon(0xE790, QColor("#0067c0"));
    }
    m_studioAction = m_trayMenu->addAction(studioIcon, tr("LinDesk Hub"));
    m_settingsAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE713, QColor("#1b1b1b")), tr("Open Settings"));
    m_trayMenu->addSeparator();

    m_hideTrayAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xED1A, QColor("#5c5c5c")), tr("Hide Tray Icon"));
    m_restartAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE777, QColor("#1b1b1b")), tr("Restart LinDesk"));
    m_exitAction = m_trayMenu->addAction(createFluentTrayMenuIcon(0xE7E8, QColor("#c42b1c")), tr("Exit"));
    m_trayIcon->setContextMenu(m_trayMenu);

    connect(m_trayMenu, &QMenu::aboutToShow, this, &LinDesktop::updateTrayMenuState);

    connect(m_showAction, &QAction::triggered, this, [this]() {
        restoreFromTray();
        if (listView) {
            listView->showTransientTip(tr("Desktop layer restored and refreshed."), 2400);
        }
    });
    connect(m_refreshAction, &QAction::triggered, this, [this]() {
        if (listView) {
            listView->onMenuRefresh();
        }
        forceDesktopRepaint();
    });
    connect(m_newBoxAction, &QAction::triggered, this, [this]() {
        selfHealAndRestoreDesktop();
        if (listView) {
            listView->onMenuCreateBox();
        }
    });
    connect(m_organizeAction, &QAction::triggered, this, [this]() {
        selfHealAndRestoreDesktop();
        if (listView) {
            listView->onMenuOrganizeDesktop();
        }
    });
    connect(m_studioAction, &QAction::triggered, this, []() {
        LinHub::WallpaperStudioWindow::showStudio();
    });
    connect(m_settingsAction, &QAction::triggered, this, [this]() {
        if (listView) {
            listView->showSettings(nullptr);
        }
    });
    connect(m_hideTrayAction, &QAction::triggered, this, [this]() {
        m_trayEmergencyVisible = false;
        setTrayIconEnabled(false);
        if (listView) {
            listView->showTransientTip(tr("Tray icon hidden. You can re-enable it in Settings > General."), 3200);
        }
    });
    connect(m_restartAction, &QAction::triggered, this, []() {
        LinDesktop::relaunchApplication();
    });
    connect(m_exitAction, &QAction::triggered, this, &LinDesktop::exitFromTray);

    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            if (m_hasDesktopHostConflict || m_hasDesktopLayerAnomaly) {
                restoreFromTray();
                if (listView) {
                    listView->showTransientTip(tr("Desktop layer restored and refreshed."), 2400);
                }
            } else if (listView) {
                listView->showSettings(nullptr);
            }
        }
    });

    if (QCoreApplication* app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, &LinDesktop::cleanupTrayIcon, Qt::UniqueConnection);
    }

    syncTrayIconVisibility();
}

void LinDesktop::updateTrayMenuState()
{
    const bool hasAnomaly = m_hasDesktopHostConflict || m_hasDesktopLayerAnomaly;
    if (m_showAction) {
        if (hasAnomaly) {
            m_showAction->setIcon(createFluentTrayMenuIcon(0xE7BA, QColor("#d83b01")));
            m_showAction->setText(tr("Layer Anomaly · Repair Now"));
        } else {
            m_showAction->setIcon(createFluentTrayMenuIcon(0xE777, QColor("#0067c0")));
            m_showAction->setText(tr("Restore Desktop Layer"));
        }
    }

    if (m_refreshAction) m_refreshAction->setText(tr("Refresh Desktop"));
    if (m_newBoxAction) m_newBoxAction->setText(tr("New Box"));
    if (m_organizeAction) m_organizeAction->setText(tr("Organize Desktop"));
    if (m_studioAction) m_studioAction->setText(tr("LinDesk Hub"));
    if (m_settingsAction) m_settingsAction->setText(tr("Open Settings"));
    if (m_hideTrayAction) m_hideTrayAction->setText(tr("Hide Tray Icon"));
    if (m_restartAction) m_restartAction->setText(tr("Restart LinDesk"));
    if (m_exitAction) m_exitAction->setText(tr("Exit"));

    if (m_trayIcon) {
        if (hasAnomaly) {
            m_trayIcon->setToolTip(tr("LinDesk - Desktop layer anomaly detected. Click to repair."));
        } else {
            m_trayIcon->setToolTip(tr("LinDesk"));
        }
    }
}

void LinDesktop::syncTrayIconVisibility()
{
    if (m_isQuittingFromTray || !QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }

    const bool wantVisible = shouldShowTrayIcon() || m_trayEmergencyVisible || m_hasDesktopHostConflict || m_hasDesktopLayerAnomaly;
    if (wantVisible) {
        if (!m_trayIcon) {
            initializeTrayIcon();
            return;
        }
        updateTrayMenuState();
        if (!m_trayIcon->isVisible()) {
            m_trayIcon->show();
            recordCurrentProcessTrayHwnd(m_configPath);
        }
    } else {
        if (m_trayIcon && m_trayIcon->isVisible()) {
            m_trayIcon->hide();
        }
    }
}

void LinDesktop::cleanupTrayIcon()
{
    HWND trayHwnd = findCurrentProcessTrayMessageHwnd();
    if (m_trayIcon) {
        m_trayIcon->hide();
        delete m_trayIcon;
        m_trayIcon = nullptr;
    }
    if (trayHwnd) {
        for (UINT uid = 0; uid <= 2; ++uid) {
            NOTIFYICONDATAW nid = {};
            nid.cbSize = sizeof(nid);
            nid.hWnd = trayHwnd;
            nid.uID = uid;
            Shell_NotifyIconW(NIM_DELETE, &nid);
        }
    }
    CrashHandler::registerTrayWindow(nullptr);
}

LinDesktop* LinDesktop::primaryInstance()
{
    return g_primaryDesktopInstance.data();
}

bool LinDesktop::relaunchApplication()
{
    if (g_primaryDesktopInstance) {
        g_primaryDesktopInstance->m_isQuittingFromTray = true;
        g_primaryDesktopInstance->cleanupTrayIcon();
        if (g_primaryDesktopInstance->m_ipcServer) {
            g_primaryDesktopInstance->m_ipcServer->close();
        }
        if (g_primaryDesktopInstance->m_singleInstanceMutex) {
            ReleaseMutex(g_primaryDesktopInstance->m_singleInstanceMutex);
            CloseHandle(g_primaryDesktopInstance->m_singleInstanceMutex);
            g_primaryDesktopInstance->m_singleInstanceMutex = nullptr;
        }
    }

    const bool started = QProcess::startDetached(
        QCoreApplication::applicationFilePath(),
        QCoreApplication::arguments(),
        QCoreApplication::applicationDirPath());
    if (started) {
        QCoreApplication::quit();
    }
    return started;
}

bool LinDesktop::shouldMinimizeToTray() const
{
    return shouldShowTrayIcon();
}

bool LinDesktop::shouldShowTrayIcon() const
{
    QSettings settings(m_configPath, QSettings::IniFormat);
    if (settings.contains("General/ShowTrayIcon")) {
        return settings.value("General/ShowTrayIcon", true).toBool();
    }
    return settings.value("General/MinimizeToTray", true).toBool();
}

void LinDesktop::setTrayIconEnabled(bool enabled)
{
    QSettings settings(m_configPath, QSettings::IniFormat);
    settings.setValue("General/ShowTrayIcon", enabled);
    settings.setValue("General/MinimizeToTray", enabled);
    settings.sync();

    if (!enabled && !m_hasDesktopHostConflict && !m_hasDesktopLayerAnomaly) {
        m_trayEmergencyVisible = false;
    }
    syncTrayIconVisibility();
    emit trayIconPreferenceChanged(enabled);
}

void LinDesktop::restoreFromTray()
{
    selfHealAndRestoreDesktop();
    if (listView) {
        listView->syncLinWidgetLayer();
    }

    QString obscureReason;
    if (!m_hasDesktopHostConflict && !checkDesktopLayerObscured(&obscureReason)) {
        m_hasDesktopLayerAnomaly = false;
        m_layerAnomalyDialogShown = false;
        m_autoLayerHealAttempts = 0;
        if (!shouldShowTrayIcon()) {
            QTimer::singleShot(1200, this, [this]() {
                if (!m_hasDesktopHostConflict && !m_hasDesktopLayerAnomaly && !shouldShowTrayIcon()) {
                    m_trayEmergencyVisible = false;
                    syncTrayIconVisibility();
                }
            });
        }
    }
    updateTrayMenuState();
}

void LinDesktop::exitFromTray()
{
    m_isQuittingFromTray = true;
    cleanupTrayIcon();
    QCoreApplication::quit();
}

void LinDesktop::embedToDesktop()
{
    HWND hwnd = CSystemApi::FindRealDesktop();
    if (hwnd) {
        logDesktopDpiTrace("embedBefore", this);
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_TranslucentBackground, false);
        const QRect vRect = virtualDesktopGeometry();
        setGeometry(vRect);
        
        HWND hostWindow = (HWND)this->winId();
        SetParent(hostWindow, hwnd);
        SetWindowPos(hostWindow, HWND_TOP, vRect.x(), vRect.y(), vRect.width(), vRect.height(), SWP_NOACTIVATE | SWP_SHOWWINDOW);

        // Strip WS_EX_LAYERED to prevent child window rendering issues in Qt
        LONG_PTR exStyle = GetWindowLongPtr(hostWindow, GWL_EXSTYLE);
        exStyle &= ~WS_EX_LAYERED;
        SetWindowLongPtr(hostWindow, GWL_EXSTYLE, exStyle);
        SetPropW(GetDesktopWindow(), L"LinDesk_HostHwnd", reinterpret_cast<HANDLE>(hostWindow));

        m_isEmbedded = true;
        show();
        logDesktopDpiTrace("embedAfter", this);
        forceDesktopRepaint();
    }
}

void LinDesktop::startDesktopHostWindowMonitor()
{
    if (!m_desktopHostWindowEventHooks.isEmpty()) {
        return;
    }

    g_desktopHostWindowMonitorOwner = this;
    const DWORD events[] = {
        EVENT_OBJECT_CREATE,
        EVENT_OBJECT_SHOW,
        EVENT_OBJECT_HIDE,
        EVENT_OBJECT_DESTROY,
        EVENT_OBJECT_REORDER,
        EVENT_OBJECT_PARENTCHANGE,
        EVENT_SYSTEM_FOREGROUND
    };

    for (DWORD event : events) {
        HWINEVENTHOOK hook = SetWinEventHook(
            event,
            event,
            nullptr,
            desktopHostWindowEventProc,
            0,
            0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (hook) {
            m_desktopHostWindowEventHooks.append(hook);
        }
    }

    rescanDesktopHostChildren();

    if (!m_layerHealthTimer) {
        m_layerHealthTimer = new QTimer(this);
        m_layerHealthTimer->setInterval(2500);
        connect(m_layerHealthTimer, &QTimer::timeout, this, [this]() {
            evaluateDesktopLayerHealth();
        });
    }
    m_layerHealthTimer->start();
}

void LinDesktop::stopDesktopHostWindowMonitor()
{
    if (m_layerHealthTimer) {
        m_layerHealthTimer->stop();
    }
    for (HWINEVENTHOOK hook : m_desktopHostWindowEventHooks) {
        if (hook) {
            UnhookWinEvent(hook);
        }
    }
    m_desktopHostWindowEventHooks.clear();

    if (g_desktopHostWindowMonitorOwner == this) {
        g_desktopHostWindowMonitorOwner.clear();
    }
}

void LinDesktop::handleDesktopHostWindowEvent(HWND hwnd, DWORD event)
{
    if (hwnd && isOwnLinWidgetRuntimeWindowOrDescendant(hwnd)) {
        return;
    }

    if (event == EVENT_OBJECT_REORDER ||
        event == EVENT_OBJECT_SHOW ||
        event == EVENT_OBJECT_HIDE ||
        event == EVENT_SYSTEM_FOREGROUND) {
        scheduleLinWidgetLayerRecovery();
    }

    if (event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_PARENTCHANGE) {
        scheduleDesktopHostChildrenRescan();
        return;
    }

    if (!hwnd || isWindowUnderDesktopHost(hwnd) || isDesktopHostWindow(hwnd) || hwnd == reinterpret_cast<HWND>(winId())) {
        scheduleDesktopHostChildrenRescan();
    }
}

void LinDesktop::scheduleLinWidgetLayerRecovery()
{
    if (!listView || m_linWidgetLayerRecoveryPending) {
        return;
    }

    m_linWidgetLayerRecoveryPending = true;
    const int delays[] = { 50, 200, 600, 1200 };
    for (int delay : delays) {
        QTimer::singleShot(delay, this, [this, delay]() {
            if (listView) {
                listView->syncLinWidgetLayer();
            }
            if (delay == 1200) {
                m_linWidgetLayerRecoveryPending = false;
            }
        });
    }
}

void LinDesktop::scheduleDesktopHostChildrenRescan()
{
    if (m_desktopHostRescanPending) {
        m_desktopHostRescanAgain = true;
        return;
    }

    m_desktopHostRescanPending = true;
    QTimer::singleShot(100, this, [this]() {
        m_desktopHostRescanPending = false;
        rescanDesktopHostChildren();
        if (m_desktopHostRescanAgain) {
            m_desktopHostRescanAgain = false;
            scheduleDesktopHostChildrenRescan();
        }
    });
}

void LinDesktop::rescanDesktopHostChildren()
{
    HWND conflictHwnd = findThirdPartyDesktopHostChild();
    const bool hasConflict = conflictHwnd != nullptr;
    const bool conflictChanged = (m_hasDesktopHostConflict != hasConflict || m_desktopHostConflictHwnd != conflictHwnd);

    const bool hadConflict = m_hasDesktopHostConflict;
    m_hasDesktopHostConflict = hasConflict;
    m_desktopHostConflictHwnd = conflictHwnd;

    if (conflictChanged) {
        if (hasConflict) {
            qWarning() << "[LinDesktopHostMonitor] third-party window under desktop host"
                       << "hwnd=" << conflictHwnd
                       << "class=" << windowClassName(conflictHwnd);
            m_trayEmergencyVisible = true;
            syncTrayIconVisibility();
            showDesktopHostConflictDialog(conflictHwnd);
        } else {
            m_desktopHostConflictDialogShown = false;
            qWarning() << "[LinDesktopHostMonitor] desktop host conflict cleared";
            if (hadConflict) {
                repairDesktopHostPresentation();
            }
        }
    }

    evaluateDesktopLayerHealth();
}

bool LinDesktop::checkDesktopLayerObscured(QString* reasonOut) const
{
    HWND selfHwnd = reinterpret_cast<HWND>(const_cast<LinDesktop*>(this)->winId());
    if (!selfHwnd || !IsWindow(selfHwnd)) {
        return false;
    }

    if (!m_isEmbedded || !isVisible() || isMinimized() || !IsWindowVisible(selfHwnd)) {
        if (reasonOut) {
            *reasonOut = tr("The LinDesk desktop host window is currently hidden or minimized.");
        }
        return true;
    }

    // Qt::Tool | Qt::FramelessWindowHint 为 WS_POPUP 窗口，GetParent 会返回 NULL，必须使用 GetAncestor(GA_PARENT) 获取真实父窗口
    HWND parentHwnd = GetAncestor(selfHwnd, GA_PARENT);
    if (!parentHwnd || !IsWindow(parentHwnd) || parentHwnd == GetDesktopWindow()) {
        if (reasonOut) {
            *reasonOut = tr("The desktop parent container was detached or recreated by Windows Explorer.");
        }
        return true;
    }

    const QString parentClass = windowClassName(parentHwnd);
    const bool validParent = isDesktopHostWindow(parentHwnd) ||
        parentClass.compare(QStringLiteral("SHELLDLL_DefView"), Qt::CaseInsensitive) == 0;
    if (!validParent) {
        if (reasonOut) {
            *reasonOut = tr("The desktop parent container changed unexpectedly (%1).").arg(parentClass);
        }
        return true;
    }

    // 检查同一桌面宿主父窗口下，是否有可见的原生桌面视图或第三方全屏层跑到了 LinDesktop 的 Z-Order 上方
    for (HWND prev = GetWindow(selfHwnd, GW_HWNDPREV); prev != nullptr; prev = GetWindow(prev, GW_HWNDPREV)) {
        if (!IsWindowVisible(prev) || isOwnLinWidgetRuntimeWindowOrDescendant(prev)) {
            continue;
        }
        RECT rc = {};
        if (!GetWindowRect(prev, &rc) || IsRectEmpty(&rc)) {
            continue;
        }
        const QString siblingClass = windowClassName(prev);
        if (siblingClass.compare(QStringLiteral("SHELLDLL_DefView"), Qt::CaseInsensitive) == 0 ||
            siblingClass.compare(QStringLiteral("SysListView32"), Qt::CaseInsensitive) == 0) {
            if (reasonOut) {
                *reasonOut = tr("The Windows native desktop layer moved above LinDesk.");
            }
            return true;
        }
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w >= width() / 2 && h >= height() / 2) {
            const QString procName = windowProcessImageName(prev);
            if (reasonOut) {
                *reasonOut = procName.isEmpty()
                    ? tr("Another desktop window (%1) is covering the LinDesk layer.").arg(siblingClass)
                    : tr("Another desktop program (%1 / %2) is covering the LinDesk layer.").arg(procName, siblingClass);
            }
            return true;
        }
    }

    return false;
}

void LinDesktop::evaluateDesktopLayerHealth()
{
    if (m_isQuittingFromTray || m_isSecondaryInstance) {
        return;
    }

    QString obscureReason;
    const bool obscured = checkDesktopLayerObscured(&obscureReason);

    if (m_hasDesktopHostConflict) {
        m_hasDesktopLayerAnomaly = true;
        m_trayEmergencyVisible = true;
        syncTrayIconVisibility();
        return;
    }

    if (!obscured) {
        m_autoLayerHealAttempts = 0;
        if (m_hasDesktopLayerAnomaly || m_trayEmergencyVisible) {
            m_hasDesktopLayerAnomaly = false;
            m_layerAnomalyDialogShown = false;
            if (!shouldShowTrayIcon()) {
                m_trayEmergencyVisible = false;
            }
            syncTrayIconVisibility();
        }
        return;
    }

    // 检测到非第三方冲突的层级偏移或被原生桌面压制：先自动静默执行自愈重挂载
    if (m_autoLayerHealAttempts < 2) {
        ++m_autoLayerHealAttempts;
        qWarning() << "[LinDesktop] layer obscured (" << obscureReason
                   << "), attempting silent auto-heal #" << m_autoLayerHealAttempts;
        selfHealAndRestoreDesktop();
        QTimer::singleShot(220, this, [this]() {
            QString afterReason;
            if (!checkDesktopLayerObscured(&afterReason)) {
                m_autoLayerHealAttempts = 0;
                if (m_hasDesktopLayerAnomaly) {
                    m_hasDesktopLayerAnomaly = false;
                    m_layerAnomalyDialogShown = false;
                    if (!shouldShowTrayIcon()) {
                        m_trayEmergencyVisible = false;
                    }
                    syncTrayIconVisibility();
                }
            } else if (m_autoLayerHealAttempts >= 2) {
                m_hasDesktopLayerAnomaly = true;
                m_trayEmergencyVisible = true;
                syncTrayIconVisibility();
                showDesktopLayerAnomalyPrompt(afterReason);
            }
        });
        return;
    }

    // 自动静默自愈后仍被压制：临时唤醒右下角托盘并向用户发出提示
    m_hasDesktopLayerAnomaly = true;
    m_trayEmergencyVisible = true;
    syncTrayIconVisibility();
    showDesktopLayerAnomalyPrompt(obscureReason);
}

void LinDesktop::showDesktopLayerAnomalyPrompt(const QString& reason)
{
    m_lastLayerAnomalyReason = reason;
    if (m_trayIcon && !shouldShowTrayIcon() && !m_hasShownTrayHint) {
        m_trayIcon->showMessage(
            tr("LinDesk Desktop Layer Anomaly"),
            tr("LinDesk detected a desktop layer anomaly and temporarily enabled the system tray icon so you can restore or manage the desktop."),
            QSystemTrayIcon::Warning,
            4000);
        m_hasShownTrayHint = true;
    }

    if (m_layerAnomalyDialogShown || m_desktopHostConflictDialog) {
        return;
    }

    m_layerAnomalyDialogShown = true;
    FluentDialog* dialog = new FluentDialog(nullptr);
    m_desktopHostConflictDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowFlags(dialog->windowFlags() | Qt::WindowStaysOnTopHint);
    dialog->setDialogTitle(tr("Desktop Layer Anomaly Detected"));

    QString msg = reason.isEmpty()
        ? tr("LinDesk detected that its desktop layer is currently obscured or detached.")
        : reason;
    if (!shouldShowTrayIcon()) {
        msg += QStringLiteral("\n\n") +
            tr("Because the system tray icon is set to hidden, LinDesk has temporarily shown the tray icon in the bottom-right corner for quick recovery.");
    }
    dialog->setMessage(msg);
    dialog->addActionButton(tr("Restore Desktop Now"), FluentDialog::ActionType::Primary, [this]() {
        m_autoLayerHealAttempts = 0;
        restoreFromTray();
        if (listView) {
            listView->showTransientTip(tr("Desktop layer restored and refreshed."), 2500);
        }
    });
    dialog->addActionButton(tr("Open Settings"), FluentDialog::ActionType::Secondary, [this]() {
        if (listView) {
            listView->showSettings(nullptr);
        }
    });
    dialog->addActionButton(tr("Later"), FluentDialog::ActionType::Close);
    connect(dialog, &QObject::destroyed, this, [this]() {
        m_desktopHostConflictDialog = nullptr;
    });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void LinDesktop::showDesktopHostConflictDialog(HWND conflictHwnd)
{
    if (m_desktopHostConflictDialogShown || m_desktopHostConflictDialog) {
        return;
    }

    m_desktopHostConflictDialogShown = true;
    m_hasDesktopLayerAnomaly = true;
    m_trayEmergencyVisible = true;
    syncTrayIconVisibility();

    if (m_trayIcon && !shouldShowTrayIcon()) {
        m_trayIcon->showMessage(
            tr("Desktop Manager Conflict Detected"),
            tr("Another desktop window is conflicting with LinDesk. The system tray icon has been temporarily shown for recovery."),
            QSystemTrayIcon::Warning,
            4000);
    }

    FluentDialog* dialog = new FluentDialog(nullptr);
    m_desktopHostConflictDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowFlags(dialog->windowFlags() | Qt::WindowStaysOnTopHint);
    dialog->setDialogTitle(tr("Desktop Manager Conflict Detected"));

    const QString className = windowClassName(conflictHwnd);
    const QString procName = windowProcessImageName(conflictHwnd);
    const QString targetDesc = !procName.isEmpty()
        ? QStringLiteral("%1 (%2)").arg(procName, className)
        : className;
    const QString detail = targetDesc.isEmpty()
        ? tr("LinDesk detected another desktop management window under the Windows desktop host.")
        : tr("LinDesk detected another desktop management window under the Windows desktop host: %1.").arg(targetDesc);
    QString fullMsg = detail + QStringLiteral("\n\n") +
        tr("Please close the third-party desktop management software or click Restore Desktop Now to bring LinDesk back to the top.");
    if (!shouldShowTrayIcon()) {
        fullMsg += QStringLiteral("\n\n") +
            tr("The bottom-right system tray icon has been temporarily enabled while this conflict exists.");
    }
    dialog->setMessage(fullMsg);
    dialog->addActionButton(tr("Restore Desktop Now"), FluentDialog::ActionType::Primary, [this]() {
        m_autoLayerHealAttempts = 0;
        restoreFromTray();
        if (listView) {
            listView->showTransientTip(tr("Desktop layer restored and refreshed."), 2500);
        }
    });
    dialog->addActionButton(tr("Dismiss"), FluentDialog::ActionType::Close);
    connect(dialog, &QObject::destroyed, this, [this]() {
        m_desktopHostConflictDialog = nullptr;
    });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void LinDesktop::startSingleInstanceServer()
{
    QLocalServer::removeServer(QString::fromLatin1(kSingleInstanceServerName));
    m_ipcServer = new QLocalServer(this);
    connect(m_ipcServer, &QLocalServer::newConnection, this, [this]() {
        while (m_ipcServer && m_ipcServer->hasPendingConnections()) {
            QLocalSocket* socket = m_ipcServer->nextPendingConnection();
            connect(socket, &QLocalSocket::readyRead, this, [this, socket]() {
                const QByteArray data = socket->readAll();
                const QString command = QString::fromUtf8(data).trimmed();
                handleSingleInstanceCommand(command);
            });
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
    m_ipcServer->listen(QString::fromLatin1(kSingleInstanceServerName));
}

void LinDesktop::handleSingleInstanceCommand(const QString& command)
{
    qWarning() << "[LinDesktop] Received single instance command:" << command;
    if (command == QStringLiteral("QUIT") || command == QStringLiteral("EXIT")) {
        exitFromTray();
        return;
    }
    if (!m_trayIcon) {
        initializeTrayIcon();
    }
    if (command == QStringLiteral("SHOW_STUDIO") || command == QStringLiteral("SHOW_WALLPAPER")) {
        LinHub::WallpaperStudioWindow::showStudio();
    } else if (command == QStringLiteral("SHOW_SETTINGS")) {
        syncTrayIconVisibility();
        if (listView) {
            listView->showSettings(nullptr);
        }
    } else if (command == QStringLiteral("RESTORE")) {
        restoreFromTray();
        if (listView) {
            listView->showTransientTip(tr("Desktop layer restored and refreshed."), 2400);
        }
    } else if (command == QStringLiteral("SHOW_TRAY")) {
        // 唤醒托盘：保持当前桌面状态，临时把托盘打开以供随时操作并弹出系统气泡
        m_trayEmergencyVisible = true;
        syncTrayIconVisibility();
        if (m_trayIcon) {
            m_trayIcon->showMessage(
                tr("LinDesk"),
                tr("LinDesk is running in the background. Right-click here to restore or exit."),
                QSystemTrayIcon::Information,
                3000
            );
        }
    }
}

void LinDesktop::selfHealAndRestoreDesktop()
{
    HWND selfHwnd = reinterpret_cast<HWND>(winId());
    if (!selfHwnd || !IsWindow(selfHwnd)) {
        return;
    }

    qWarning() << "[LinDesktop] executing selfHealAndRestoreDesktop";

    if (windowState() & Qt::WindowMinimized) {
        setWindowState(windowState() & ~Qt::WindowMinimized);
    }

    HWND realDesktop = CSystemApi::FindRealDesktop();
    if (realDesktop && IsWindow(realDesktop)) {
        HWND currentParent = GetAncestor(selfHwnd, GA_PARENT);
        if (currentParent != realDesktop) {
            qWarning() << "[LinDesktop] Desktop host parent changed from" << currentParent << "to" << realDesktop << ", re-embedding...";
            SetParent(selfHwnd, realDesktop);

            LONG_PTR exStyle = GetWindowLongPtr(selfHwnd, GWL_EXSTYLE);
            exStyle &= ~WS_EX_LAYERED;
            SetWindowLongPtr(selfHwnd, GWL_EXSTYLE, exStyle);
            m_isEmbedded = true;
        }
    }

    const QRect vRect = virtualDesktopGeometry();
    setGeometry(vRect);
    SetWindowPos(
        selfHwnd,
        HWND_TOP,
        vRect.x(),
        vRect.y(),
        vRect.width(),
        vRect.height(),
        SWP_SHOWWINDOW | SWP_FRAMECHANGED
    );

    show();
    showNormal();
    raise();
    activateWindow();

    if (listView) {
        listView->setGeometry(rect());
        listView->show();
        listView->raise();
        listView->update();
    }
    forceDesktopRepaint();

    qWarning() << "[LinDesktop] selfHealAndRestoreDesktop completed successfully";
}

void LinDesktop::repairDesktopHostPresentation()
{
    selfHealAndRestoreDesktop();
}

HWND LinDesktop::findThirdPartyDesktopHostChild() const
{
    QVector<HWND> hosts;
    if (HWND progman = FindWindow(_T("progman"), _T("program manager"))) {
        hosts.append(progman);
    }

    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* hosts = reinterpret_cast<QVector<HWND>*>(lparam);
        wchar_t className[256] = {};
        if (GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) &&
            _wcsicmp(className, L"WorkerW") == 0) {
            hosts->append(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&hosts));

    for (HWND host : hosts) {
        QVector<HWND> pendingChildren;
        for (HWND child = GetWindow(host, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            pendingChildren.append(child);
        }

        while (!pendingChildren.isEmpty()) {
            HWND child = pendingChildren.takeLast();
            if (isCandidateThirdPartyWindow(child)) {
                return child;
            }

            for (HWND grandChild = GetWindow(child, GW_CHILD); grandChild; grandChild = GetWindow(grandChild, GW_HWNDNEXT)) {
                pendingChildren.append(grandChild);
            }
        }
    }

    return nullptr;
}

bool LinDesktop::isDesktopHostWindow(HWND hwnd) const
{
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }

    const QString className = windowClassName(hwnd);
    return className.compare(QStringLiteral("WorkerW"), Qt::CaseInsensitive) == 0 ||
        className.compare(QStringLiteral("Progman"), Qt::CaseInsensitive) == 0;
}

bool LinDesktop::isWindowUnderDesktopHost(HWND hwnd) const
{
    HWND desktopRoot = GetDesktopWindow();
    for (HWND parent = GetAncestor(hwnd, GA_PARENT); parent && parent != desktopRoot; parent = GetAncestor(parent, GA_PARENT)) {
        if (isDesktopHostWindow(parent)) {
            return true;
        }
    }
    return false;
}

bool LinDesktop::isOwnProcessWindow(HWND hwnd) const
{
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    return processId == GetCurrentProcessId();
}

bool LinDesktop::isOwnLinWidgetRuntimeWindow(HWND hwnd) const
{
    const QString className = windowClassName(hwnd);
    return className.startsWith(QStringLiteral("Qt5152"), Qt::CaseInsensitive) &&
        className.contains(QStringLiteral("QWindow"), Qt::CaseInsensitive);
}

bool LinDesktop::isOwnLinWidgetRuntimeWindowOrDescendant(HWND hwnd) const
{
    HWND desktopRoot = GetDesktopWindow();
    for (HWND current = hwnd; current && current != desktopRoot && IsWindow(current); current = GetAncestor(current, GA_PARENT)) {
        if (isOwnProcessWindow(current) || isOwnLinWidgetRuntimeWindow(current)) {
            return true;
        }

        if (isDesktopHostWindow(current)) {
            break;
        }
    }
    return false;
}

bool LinDesktop::isCandidateThirdPartyWindow(HWND hwnd) const
{
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || isOwnLinWidgetRuntimeWindowOrDescendant(hwnd)) {
        return false;
    }

    const QString className = windowClassName(hwnd);
    if (className.compare(QStringLiteral("SHELLDLL_DefView"), Qt::CaseInsensitive) == 0 ||
        className.compare(QStringLiteral("SysListView32"), Qt::CaseInsensitive) == 0) {
        return false;
    }

    RECT rect = {};
    return GetWindowRect(hwnd, &rect) && !IsRectEmpty(&rect);
}

QString LinDesktop::windowClassName(HWND hwnd) const
{
    if (!hwnd || !IsWindow(hwnd)) {
        return QString();
    }

    wchar_t className[256] = {};
    if (!GetClassNameW(hwnd, className, static_cast<int>(std::size(className)))) {
        return QString();
    }
    return QString::fromWCharArray(className);
}

QString LinDesktop::windowProcessImageName(HWND hwnd) const
{
    if (!hwnd || !IsWindow(hwnd)) {
        return QString();
    }

    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == 0) {
        return QString();
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, processId);
    if (!process) {
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    }
    if (!process) {
        return QString();
    }

    wchar_t path[MAX_PATH] = {};
    QString result;
    if (GetModuleFileNameExW(process, nullptr, path, static_cast<DWORD>(std::size(path)))) {
        result = QFileInfo(QString::fromWCharArray(path)).fileName();
    }
    CloseHandle(process);
    return result;
}

void LinDesktop::forceDesktopRepaint()
{
    HWND selfHwnd = reinterpret_cast<HWND>(winId());
    if (!selfHwnd || !IsWindow(selfHwnd)) {
        return;
    }

    RedrawWindow(selfHwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    if (listView) {
        listView->update();
    }
    update();
}

void LinDesktop::unembedFromDesktop()
{
    SetParent((HWND)this->winId(), NULL);
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
    //setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAutoFillBackground(false);
    m_isEmbedded = false;

    QRect screenGeom = QApplication::primaryScreen()->availableGeometry();
    resize(screenGeom.width() * 0.8, screenGeom.height() * 0.8);
    move(screenGeom.center() - rect().center());

    show();
}

void LinDesktop::mousePressEvent(QMouseEvent* event)
{
    if (listView) {
        listView->clearWidgetFocus();
    }
    if (event->button() == Qt::LeftButton && listView) {
        listView->activateWindow();
        listView->setFocus(Qt::MouseFocusReason);
        listView->beginBackgroundSelection(event->pos());
        m_lastSelectRect = QRect();
        if (!mouseGrabber()) {
            grabMouse();
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void LinDesktop::keyPressEvent(QKeyEvent* event)
{
    // 1. 防重入保护：避免 Qt 内部 sendEvent 引起的递归与栈溢出
    static bool s_inKeyPressDispatch = false;
    if (s_inKeyPressDispatch) {
        QWidget::keyPressEvent(event);
        return;
    }

    // 2. 焦点检查：若 listView 已经是焦点部件，说明该按键本就是 listView 冒泡上来的，绝不可反向 sendEvent 造成死循环
    if (!listView || QApplication::focusWidget() == listView) {
        QWidget::keyPressEvent(event);
        return;
    }

    // 3. 独立修饰键保护：单按 Ctrl/Shift/Alt/Meta 等修饰键在桌面层不产生独立动作，
    // 若嵌入式小组件处于激活状态则直接桥接给小组件，否则直接忽略，禁止派发非自发事件触发 ShortcutOverride 递归。
    const int key = event->key();
    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta) {
        if (key == Qt::Key_Control && listView) {
            listView->refreshWidgetResizeHint(listView->mapFromGlobal(QCursor::pos()), true);
        }
        auto& bridge = LinWidgetRuntimeBridge::instance();
        if (bridge.isLoaded() && bridge.forwardKeyEvent(event)) {
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
        return;
    }

    // 4. 安全受控的非修饰键转发
    s_inKeyPressDispatch = true;
    QApplication::sendEvent(listView, event);
    s_inKeyPressDispatch = false;

    if (event->isAccepted()) {
        return;
    }
    QWidget::keyPressEvent(event);
}

void LinDesktop::keyReleaseEvent(QKeyEvent* event)
{
    static bool s_inKeyReleaseDispatch = false;
    if (s_inKeyReleaseDispatch) {
        QWidget::keyReleaseEvent(event);
        return;
    }

    if (!listView || QApplication::focusWidget() == listView) {
        QWidget::keyReleaseEvent(event);
        return;
    }

    const int key = event->key();
    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta) {
        if (key == Qt::Key_Control && listView) {
            listView->refreshWidgetResizeHint(listView->mapFromGlobal(QCursor::pos()), false);
        }
        auto& bridge = LinWidgetRuntimeBridge::instance();
        if (bridge.isLoaded() && bridge.forwardKeyEvent(event)) {
            event->accept();
            return;
        }
        QWidget::keyReleaseEvent(event);
        return;
    }

    s_inKeyReleaseDispatch = true;
    QApplication::sendEvent(listView, event);
    s_inKeyReleaseDispatch = false;

    if (event->isAccepted()) {
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void LinDesktop::mouseMoveEvent(QMouseEvent* event)
{
    if (!listView || !listView->isBackgroundSelectionActive()) {
        QWidget::mouseMoveEvent(event);
        return;
    }

    QRect rect;
    listView->updateBackgroundSelection(event->pos(), &rect);
    m_lastSelectRect = rect;
    event->accept();
}

void LinDesktop::mouseReleaseEvent(QMouseEvent* event)
{
    if (listView && listView->isBackgroundSelectionActive()) {
        clearSelectionOverlay();
        listView->endBackgroundSelection();
        if (mouseGrabber() == this) {
            releaseMouse();
        }
        m_lastSelectRect = QRect();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void LinDesktop::paintEvent(QPaintEvent* event)
{
    const QRect dirtyLogical = event->rect().adjusted(-1, -1, 1, 1).intersected(rect());
    if (dirtyLogical.isEmpty()) {
        return;
    }

    QPainter painter(this);

    if (!showDefaultWallpaper()) {
        painter.fillRect(dirtyLogical, Qt::transparent);
        return;
    }

    auto drawWallpaperSlice = [&](const QPixmap& pix) {
        const qreal dpr = qMax<qreal>(1.0, pix.devicePixelRatio());
        const QRectF srcRect(dirtyLogical.x() * dpr,
                             dirtyLogical.y() * dpr,
                             dirtyLogical.width() * dpr,
                             dirtyLogical.height() * dpr);
        const QRectF bounds(0.0, 0.0, static_cast<qreal>(pix.width()), static_cast<qreal>(pix.height()));
        const QRectF validSrc = srcRect.intersected(bounds);
        if (!validSrc.isEmpty()) {
            const QRectF targetRect(validSrc.x() / dpr,
                                    validSrc.y() / dpr,
                                    validSrc.width() / dpr,
                                    validSrc.height() / dpr);
            painter.drawPixmap(targetRect, pix, validSrc);
        }
    };

    if (m_transitionOpacity < 1.0f && !m_prevScaledBackImagePixmap.isNull()) {
        painter.setOpacity(1.0);
        drawWallpaperSlice(m_prevScaledBackImagePixmap);
    }

    if (!m_scaledBackImagePixmap.isNull()) {
        painter.setOpacity(m_transitionOpacity);
        drawWallpaperSlice(m_scaledBackImagePixmap);
    } else {
        painter.fillRect(dirtyLogical, Qt::black);
    }
}

void LinDesktop::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (listView) {
        listView->setGeometry(rect());
    }
    rebuildScaledWallpaperPixmaps();
    if (selectArea) {
        selectArea->syncToRect(listView ? listView->rect() : rect());
    }
    update();
}

void LinDesktop::closeEvent(QCloseEvent* event)
{
    const bool forceQuit = QCoreApplication::instance() &&
        QCoreApplication::instance()->property("LinDeskForceQuit").toBool();
    if (!forceQuit && !m_isQuittingFromTray) {
        // 桌面宿主层常驻运行，拦截非显式退出触发的窗口关闭事件，避免桌面意外消失
        event->ignore();
        return;
    }

    cleanupTrayIcon();
    QWidget::closeEvent(event);
}

void LinDesktop::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::LanguageChange) {
        updateTrayMenuState();
    } else if (event->type() == QEvent::WindowStateChange && !m_isQuittingFromTray) {
        if (isMinimized()) {
            QTimer::singleShot(0, this, [this]() {
                if (m_isQuittingFromTray || !isMinimized()) {
                    return;
                }
                setWindowState(windowState() & ~Qt::WindowMinimized);
                selfHealAndRestoreDesktop();
            });
        }
    }

    QWidget::changeEvent(event);
}

void LinDesktop::contextMenuEvent(QContextMenuEvent* event)
{
    Q_UNUSED(event);
}

bool LinDesktop::nativeEvent(const QByteArray& eventType, void* message, long* result)
{
    MSG* msg = static_cast<MSG*>(message);
    if (msg && (msg->message == WM_ENDSESSION || msg->message == WM_CLOSE)) {
        if (msg->message == WM_ENDSESSION && msg->wParam != FALSE) {
            cleanupTrayIcon();
        }
    }
    if (msg && m_restoreWindowMessage != 0 && msg->message == m_restoreWindowMessage) {
        handleSingleInstanceCommand(QStringLiteral("RESTORE"));
        if (result) *result = 0;
        return true;
    }
    if (msg && m_showTrayWindowMessage != 0 && msg->message == m_showTrayWindowMessage) {
        handleSingleInstanceCommand(QStringLiteral("SHOW_TRAY"));
        if (result) *result = 0;
        return true;
    }
    if (msg && msg->message == WM_POWERBROADCAST) {
        if (msg->wParam == PBT_APMPOWERSTATUSCHANGE || msg->wParam == PBT_APMRESUMEAUTOMATIC) {
            LinPower::WallpaperPowerStateManager::instance().onPowerStatusChanged();
        }
    }
    if (msg && m_shellHookMessage != 0 && msg->message == m_shellHookMessage) {
        const WPARAM shellEvent = msg->wParam;
        if (shellEvent == HSHELL_WINDOWACTIVATED ||
            shellEvent == HSHELL_RUDEAPPACTIVATED ||
            shellEvent == HSHELL_REDRAW ||
            shellEvent == HSHELL_WINDOWREPLACED ||
            shellEvent == HSHELL_WINDOWREPLACING) {
            if ((shellEvent == HSHELL_WINDOWACTIVATED || shellEvent == HSHELL_RUDEAPPACTIVATED) &&
                LinPower::WallpaperPowerStateManager::instance().isSuspended()) {
                LinPower::WallpaperPowerStateManager::instance().requestImmediateCheck();
            }
            HWND eventHwnd = reinterpret_cast<HWND>(msg->lParam);
            if (eventHwnd && isOwnLinWidgetRuntimeWindowOrDescendant(eventHwnd)) {
                return QWidget::nativeEvent(eventType, message, result);
            }
            scheduleLinWidgetLayerRecovery();
        }
        return QWidget::nativeEvent(eventType, message, result);
    }
    if (msg && msg->message == WM_DPICHANGED) {
        QRect suggestedNativeRect;
        if (RECT* suggestedRect = reinterpret_cast<RECT*>(msg->lParam)) {
            suggestedNativeRect = QRect(
                suggestedRect->left,
                suggestedRect->top,
                suggestedRect->right - suggestedRect->left,
                suggestedRect->bottom - suggestedRect->top);
            logDesktopDpiTrace("wmDpiChangedBefore", this, suggestedNativeRect);
            const UINT newDpi = HIWORD(msg->wParam);
            const QRect logicalGeometry = DpiCoordinateHelper::nativeRectToQtGlobalRectForDpi(*suggestedRect, newDpi);
            setGeometry(logicalGeometry);
        }
        QTimer::singleShot(0, this, [this]() {
            connectScreenSignals(screen());
            handleDpiOrScreenMetricsChanged();
            logDesktopDpiTrace("wmDpiChangedAfter", this);
        });
        if (result) {
            *result = 0;
        }
        return true;
    }
    return QWidget::nativeEvent(eventType, message, result);
}

