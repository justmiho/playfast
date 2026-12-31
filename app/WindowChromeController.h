#pragma once

#include <QColor>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

class QTimer;

// Windows 11 原生无边框自定义标题栏控制器：
// - 通过 SetWindowSubclass 在 Qt 窗口过程最外层拦截 Win32 非客户区消息，
//   确保 WM_NCMOUSEMOVE / WM_NCLBUTTONDOWN / WM_NCLBUTTONUP 稳定送达且不被 Qt 事件层吞掉；
// - 保留 WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU 原生样式；
// - 通过 WM_NCCALCSIZE 移除原生标题栏并正确处理最大化外溢与自动隐藏任务栏；
// - 通过 DWMWA_WINDOW_CORNER_PREFERENCE + DwmExtendFrameIntoClientArea 保留原生圆角与阴影；
// - 通过 WM_NCHITTEST 返回 HTMAXBUTTON / HTCAPTION / HTCLIENT / 8 向缩放区，
//   完整支持 Windows 11 悬停最大化按钮弹出 Snap Layouts、拖边 Aero Snap、Win+Z、双击最大化与右键系统菜单。
class WindowChromeController : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QQuickWindow *window READ window WRITE setWindow NOTIFY windowChanged)
    Q_PROPERTY(QQuickItem *titleBarItem READ titleBarItem WRITE setTitleBarItem NOTIFY titleBarItemChanged)
    Q_PROPERTY(QQuickItem *maximizeButton READ maximizeButton WRITE setMaximizeButton NOTIFY maximizeButtonChanged)
    Q_PROPERTY(bool darkMode READ darkMode WRITE setDarkMode NOTIFY darkModeChanged)
    Q_PROPERTY(QColor windowsAccent READ windowsAccent NOTIFY windowsAccentChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY backgroundColorChanged)
    Q_PROPERTY(QColor titleBarColor READ titleBarColor WRITE setTitleBarColor NOTIFY titleBarColorChanged)
    Q_PROPERTY(bool maximized READ maximized NOTIFY maximizedChanged)
    Q_PROPERTY(bool minimized READ minimized NOTIFY minimizedChanged)
    Q_PROPERTY(bool fullscreen READ fullscreen NOTIFY fullscreenChanged)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(bool maximizeHovered READ maximizeHovered NOTIFY maximizeHoveredChanged)
    Q_PROPERTY(bool maximizePressed READ maximizePressed NOTIFY maximizePressedChanged)
    Q_PROPERTY(bool trackFullscreenTopEdge READ trackFullscreenTopEdge WRITE setTrackFullscreenTopEdge NOTIFY trackFullscreenTopEdgeChanged)
    Q_PROPERTY(QWindow *fullscreenOverlayWindow READ fullscreenOverlayWindow WRITE setFullscreenOverlayWindow NOTIFY fullscreenOverlayWindowChanged)
    Q_PROPERTY(bool cursorAtTopEdge READ cursorAtTopEdge NOTIFY cursorAtTopEdgeChanged)
    Q_PROPERTY(bool cursorOverFullscreenOverlay READ cursorOverFullscreenOverlay NOTIFY cursorOverFullscreenOverlayChanged)
    Q_PROPERTY(bool serviceManaged READ serviceManaged WRITE setServiceManaged NOTIFY serviceManagedChanged)

public:
    explicit WindowChromeController(QObject *parent = nullptr);
    ~WindowChromeController() override;

    QQuickWindow *window() const { return m_window; }
    void setWindow(QQuickWindow *window);

    QQuickItem *titleBarItem() const { return m_titleBarItem; }
    void setTitleBarItem(QQuickItem *item);

    QQuickItem *maximizeButton() const { return m_maximizeButton; }
    void setMaximizeButton(QQuickItem *item);

    bool darkMode() const { return m_darkMode; }
    QColor windowsAccent() const { return m_windowsAccent; }
    void setDarkMode(bool dark);

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor &color);

    QColor titleBarColor() const { return m_titleBarColor; }
    void setTitleBarColor(const QColor &color);

    bool maximized() const { return m_maximized; }
    bool minimized() const { return m_minimized; }
    bool fullscreen() const { return m_fullscreen; }
    bool active() const { return m_active; }
    bool maximizeHovered() const { return m_maximizeHovered; }
    bool maximizePressed() const { return m_maximizePressed; }

    bool trackFullscreenTopEdge() const { return m_trackFullscreenTopEdge; }
    void setTrackFullscreenTopEdge(bool track);

    QWindow *fullscreenOverlayWindow() const { return m_fullscreenOverlayWindow; }
    void setFullscreenOverlayWindow(QWindow *window);

    bool cursorAtTopEdge() const { return m_cursorAtTopEdge; }
    bool cursorOverFullscreenOverlay() const { return m_cursorOverFullscreenOverlay; }

    bool serviceManaged() const { return m_serviceManaged; }
    void setServiceManaged(bool managed);

    // 注册标题栏内的具体交互控件（如最小化、关闭按钮），命中时返回 HTCLIENT 而非 HTCAPTION。
    Q_INVOKABLE void registerInteractiveItem(QQuickItem *item);
    Q_INVOKABLE void unregisterInteractiveItem(QQuickItem *item);

    // 注册标题栏内的插槽容器（如 leftSlot / centerSlot / rightSlot），
    // 其内部任意可见且未标记 dragThrough=true 的子控件都会自动返回 HTCLIENT，空白处保持 HTCAPTION 可拖拽。
    Q_INVOKABLE void registerInteractiveContainer(QQuickItem *container);
    Q_INVOKABLE void unregisterInteractiveContainer(QQuickItem *container);

    Q_INVOKABLE void minimize();
    Q_INVOKABLE void restoreFromMinimized();
    Q_INVOKABLE void hideToTray();
    Q_INVOKABLE void toggleMaximize();
    Q_INVOKABLE void enterFullscreen();
    Q_INVOKABLE void exitFullscreen(bool restoreMaximized);
    Q_INVOKABLE void showSystemMenu(double sceneX, double sceneY);
    Q_INVOKABLE void releaseResourcesForTray();
    Q_INVOKABLE void reclaimMemoryAfterSession();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    void windowChanged();
    void titleBarItemChanged();
    void maximizeButtonChanged();
    void darkModeChanged();
    void windowsAccentChanged();
    void backgroundColorChanged();
    void titleBarColorChanged();
    void maximizedChanged();
    void minimizedChanged();
    void fullscreenChanged();
    void activeChanged();
    void maximizeHoveredChanged();
    void maximizePressedChanged();
    void trackFullscreenTopEdgeChanged();
    void fullscreenOverlayWindowChanged();
    void cursorAtTopEdgeChanged();
    void cursorOverFullscreenOverlayChanged();
    void serviceManagedChanged();

private:
    void attachToWindow();
    void detachFromWindow();
    void applyNativeChrome();
    void removeNativeSubclass();
    void applyDwmAttributes();
    void setMaximized(bool maximized);
    void setMinimized(bool minimized);
    void setFullscreen(bool fullscreen);
    void setActive(bool active);
    void setMaximizeHovered(bool hovered);
    void setMaximizePressed(bool pressed);
    void setCursorAtTopEdge(bool atEdge);
    void setCursorOverFullscreenOverlay(bool over);
    void pollFullscreenCursor();
    bool isFullscreenActive() const;

    bool hitTestItem(QQuickItem *item, const QPointF &scenePos) const;
    bool isPointOnInteractiveArea(const QPointF &scenePos) const;
    void popupSystemMenuAtScreenPos(int screenX, int screenY);
    void transferForegroundBeforeDeactivate(bool alwaysActivateFallback);

#if defined(_WIN32)
    void refreshWindowsAccent();
    static qintptr __stdcall subclassProc(void *hwnd, unsigned int msg, quintptr wParam, qintptr lParam,
                                          quintptr subclassId, quintptr refData);
    bool handleWin32Message(void *hwndPtr, unsigned int msg, quintptr wParam, qintptr lParam, qintptr &outResult);
#endif

    QPointer<QQuickWindow> m_window;
    QPointer<QQuickItem> m_titleBarItem;
    QPointer<QQuickItem> m_maximizeButton;
    QPointer<QWindow> m_fullscreenOverlayWindow;
    QList<QPointer<QQuickItem>> m_interactiveItems;
    QList<QPointer<QQuickItem>> m_interactiveContainers;

    quintptr m_hwnd = 0;
    bool m_subclassInstalled = false;
    bool m_chromeApplied = false;
    bool m_releasedForTray = false;
    bool m_darkMode = true;
    QColor m_windowsAccent = Qt::transparent;
    QColor m_backgroundColor = QColor(0x1e, 0x1e, 0x1e);
    QColor m_titleBarColor = QColor(0x18, 0x18, 0x18);
    bool m_maximized = false;
    bool m_minimized = false;
    bool m_fullscreen = false;
    bool m_active = true;
    bool m_maximizeHovered = false;
    bool m_maximizePressed = false;
    bool m_trackingNcLeave = false;
    bool m_trackFullscreenTopEdge = false;
    bool m_cursorAtTopEdge = false;
    bool m_cursorOverFullscreenOverlay = false;
    bool m_serviceManaged = false;
    QTimer *m_fullscreenCursorTimer = nullptr;
};
