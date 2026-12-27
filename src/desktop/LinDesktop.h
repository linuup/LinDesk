#pragma once
#include <QWidget>
#include <QDialog>
#include <QLabel>
#include <QApplication>
#include <QScreen>
#include <QList>
#include <QDir>
#include <QUuid>
#include <QVector>
#include <QSharedPointer>
#include "desktop/RightMenu.h"
#include <QtConcurrent/qtconcurrentrun>
#include "desktop/ListView.h"
#include "monitor/IRegistryListenerInterface.h"
#include "monitor/DesktopInfoMonitor.h"
#include <QScreen>
#include <QVariantAnimation>
#include <QPainter>
#include <QTimer>
#include <QImage>
#include <QSystemTrayIcon>
#include <QMenu>
#include <QAction>
#include <QCloseEvent>
#include <QMetaObject>
#include <QPointer>
#include <QElapsedTimer>
#include <windows.h>
class FluentDialog;
class QLocalServer;

class LinDesktop : public QWidget {
    Q_OBJECT
    Q_PROPERTY(float transitionOpacity READ transitionOpacity WRITE setTransitionOpacity)

public:
    explicit LinDesktop(QWidget* parent = nullptr);
    QPointer<SelectArea> selectArea; //选择区域对象

    //First Floor
    QPointer<ListView> listView;
    QPointer<DesktopInfoMonitor> m_monitor;
    ~LinDesktop();

    QRect m_lastSelectRect;
	
    float transitionOpacity() const { return m_transitionOpacity; }
    void setTransitionOpacity(float opacity);

    int transitionDuration() const { return m_transitionDuration; }
    void setTransitionDuration(int ms);

    bool showDefaultWallpaper() const;
    void setShowDefaultWallpaper(bool show);
    const QPixmap& scaledWallpaperPixmap() const { return m_scaledBackImagePixmap; }
    const QPixmap& blurredWallpaperPixmap() const { return m_blurredWallpaperPixmap; }
    void rebuildBlurredWallpaperPixmap();

    void onWallpaperChanged();

	//QRect drawingMaskRect;    // 拖拽选择框矩形
    void loadBackImage();
    void loadBackImageSync();
private:
    void loadBackImageInternal(bool sync);
    void applyFittedWallpaper(const QString& path, qint64 mtime, qint64 fileSize, const QImage& fittedImage, qreal dpr);
public:
    void applyLoadedWallpaper(const QString& path, const QImage& image);
    void applyFallbackWallpaper(const QString& path, const QString& reason);
    void rebuildScaledWallpaperPixmaps();
	// 请求绘制鼠标悬浮效果
    void requestHoverEffect();
    void checkFirstLaunchPrompt();
    void initializeTrayIcon();
    void cleanupTrayIcon();
    static LinDesktop* primaryInstance();
    static bool relaunchApplication();
    bool shouldMinimizeToTray() const;
    bool shouldShowTrayIcon() const;
    void setTrayIconEnabled(bool enabled);
    void syncTrayIconVisibility();
    void updateTrayMenuState();
    void restoreFromTray();
    void exitFromTray();
    void connectScreenSignals(QScreen* screen);
    void handleDpiOrScreenMetricsChanged();
    void clearSelectionOverlay();
    
    void embedToDesktop();
    void unembedFromDesktop();
    bool isEmbedded() const { return m_isEmbedded; }
    bool isSecondaryInstance() const { return m_isSecondaryInstance; }
    void selfHealAndRestoreDesktop();
    void forceDesktopRepaint();
    bool hasDesktopHostConflict() const { return m_hasDesktopHostConflict; }
    void handleDesktopHostWindowEvent(HWND hwnd, DWORD event);

signals:
    void trayIconPreferenceChanged(bool enabled);

private:
    void startDesktopHostWindowMonitor();
    void stopDesktopHostWindowMonitor();
    void rescanDesktopHostChildren();
    void scheduleDesktopHostChildrenRescan();
    void scheduleLinWidgetLayerRecovery();
    void evaluateDesktopLayerHealth();
    bool checkDesktopLayerObscured(QString* reasonOut = nullptr) const;
    void showDesktopLayerAnomalyPrompt(const QString& reason);
    void showDesktopHostConflictDialog(HWND conflictHwnd);
    void repairDesktopHostPresentation();
    void startSingleInstanceServer();
    void handleSingleInstanceCommand(const QString& command);
    HWND findThirdPartyDesktopHostChild() const;
    bool isDesktopHostWindow(HWND hwnd) const;
    bool isWindowUnderDesktopHost(HWND hwnd) const;
    bool isOwnProcessWindow(HWND hwnd) const;
    bool isOwnLinWidgetRuntimeWindow(HWND hwnd) const;
    bool isOwnLinWidgetRuntimeWindowOrDescendant(HWND hwnd) const;
    bool isCandidateThirdPartyWindow(HWND hwnd) const;
    QString windowClassName(HWND hwnd) const;
    QString windowProcessImageName(HWND hwnd) const;

    QString m_configPath;
    QPixmap m_backImagePixmap;
    QPixmap m_prevBackImagePixmap;
    QPixmap m_scaledBackImagePixmap;
    QPixmap m_prevScaledBackImagePixmap;
    QPixmap m_blurredWallpaperPixmap;
    float m_transitionOpacity = 1.0f;
    int m_transitionDuration = 350;
    QPointer<QVariantAnimation> m_transitionAnimation;
    QPointer<QTimer> m_wallpaperLoadTimer;
    QString m_currentWallpaperPath;
    qint64 m_currentWallpaperMtime = 0;
    qint64 m_currentWallpaperSize = -1;
    QString m_pendingWallpaperPath;
    QString m_fallbackWallpaperPath;
    quint64 m_wallpaperLoadRequestId = 0;
    quint64 m_blurWallpaperRequestId = 0;
    HANDLE m_singleInstanceMutex = nullptr;
    QPointer<QSystemTrayIcon> m_trayIcon;
    QPointer<QMenu> m_trayMenu;
    QPointer<QAction> m_showAction;
    QPointer<QAction> m_newBoxAction;
    QPointer<QAction> m_organizeAction;
    QPointer<QAction> m_refreshAction;
    QPointer<QAction> m_studioAction;
    QPointer<QAction> m_settingsAction;
    QPointer<QAction> m_hideTrayAction;
    QPointer<QAction> m_restartAction;
    QPointer<QAction> m_exitAction;
    QPointer<QTimer> m_layerHealthTimer;
    bool m_isQuittingFromTray = false;
    bool m_hasShownTrayHint = false;
    bool m_trayEmergencyVisible = false;
    bool m_hasDesktopLayerAnomaly = false;
    bool m_layerAnomalyDialogShown = false;
    int m_autoLayerHealAttempts = 0;
    QString m_lastLayerAnomalyReason;
    
    QPointer<QPushButton> m_embedBtn;
    bool m_isEmbedded = false;
    bool m_firstLaunchPromptShown = false;
    bool m_isFirstLaunch = true;
    QPointer<QScreen> m_connectedScreen;
    QMetaObject::Connection m_screenGeometryChangedConnection;
    QMetaObject::Connection m_screenDpiChangedConnection;
    QMetaObject::Connection m_windowScreenChangedConnection;
    QVector<HWINEVENTHOOK> m_desktopHostWindowEventHooks;
    bool m_hasDesktopHostConflict = false;
    HWND m_desktopHostConflictHwnd = nullptr;
    bool m_desktopHostRescanPending = false;
    bool m_desktopHostRescanAgain = false;
    bool m_linWidgetLayerRecoveryPending = false;
    UINT m_shellHookMessage = 0;
    bool m_shellHookRegistered = false;
    bool m_desktopHostConflictDialogShown = false;
    QPointer<FluentDialog> m_desktopHostConflictDialog;
    bool m_isSecondaryInstance = false;
    QPointer<QLocalServer> m_ipcServer;
    UINT m_restoreWindowMessage = 0;
    UINT m_showTrayWindowMessage = 0;

private slots:

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event);
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;

    void contextMenuEvent(QContextMenuEvent* event) override;
    bool nativeEvent(const QByteArray & eventType, void* message, long* result) override;
    
};


