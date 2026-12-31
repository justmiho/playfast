#include "WindowChromeController.h"

#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QPixmapCache>
#include <QQmlEngine>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <cmath>

#if defined(_WIN32)
#include <QSurfaceFormat>
#include <malloc.h>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <memory>

#ifndef DWMWA_CLOAKED
#  define DWMWA_CLOAKED 14
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#  define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#  define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DONOTROUND
#  define DWMWCP_DONOTROUND 1
#endif
#ifndef DWMWCP_ROUND
#  define DWMWCP_ROUND 2
#endif
#endif

namespace {

constexpr quintptr kWindowChromeSubclassId = 0x50465743u; // 'PFWC'

// Qt 6.12 的 QQuickShape 未重写 releaseResources()：窗口在 setPersistentSceneGraph(false) + releaseResources()
// 后重新 show() 时，QQuickShape 的内部 CurveRenderer 不会自动重建 QSGNode，导致所有 Shape 图标空白。
// 通过切换 preferredRendererType 触发 QQuickShape 重置 renderer 并标记全量 ShapePath 脏位即可 100% 恢复。
void collectShapesRecursive(QQuickItem *item, QList<QQuickItem *> &out)
{
    if (item == nullptr) {
        return;
    }
    if (item->inherits("QQuickShape")) {
        out.append(item);
    }
    const auto children = item->childItems();
    for (QQuickItem *child : children) {
        collectShapesRecursive(child, out);
    }
}

void refreshShapesInWindow(QQuickWindow *window)
{
    if (window == nullptr || window->contentItem() == nullptr) {
        return;
    }
    QList<QQuickItem *> shapes;
    collectShapesRecursive(window->contentItem(), shapes);
    QList<QPair<QPointer<QQuickItem>, int>> toRestore;
    for (QQuickItem *item : shapes) {
        const QVariant prev = item->property("preferredRendererType");
        if (prev.isValid()) {
            const int prevVal = prev.toInt();
            // QQuickShape::GeometryRenderer = 1, QQuickShape::CurveRenderer = 4
            const int altVal = (prevVal == 1) ? 4 : 1;
            item->setProperty("preferredRendererType", altVal);
            toRestore.emplaceBack(item, prevVal);
        }
        item->update();
    }
    window->update();
    if (!toRestore.isEmpty()) {
        QPointer<QQuickWindow> winGuard(window);
        QTimer::singleShot(16, window, [winGuard, toRestore = std::move(toRestore)] {
            for (const auto &entry : toRestore) {
                if (entry.first) {
                    entry.first->setProperty("preferredRendererType", entry.second);
                    entry.first->update();
                }
            }
            if (winGuard) {
                winGuard->update();
            }
        });
    }
}

bool isInteractiveQuickItem(const QQuickItem *item)
{
    if (item == nullptr) {
        return false;
    }
    const QVariant explicitProp = item->property("hitTestInteractive");
    if (explicitProp.isValid()) {
        return explicitProp.toBool();
    }
    if (item->acceptedMouseButtons() != Qt::NoButton) {
        return true;
    }
    if (item->acceptHoverEvents()) {
        return true;
    }
    if ((item->flags() & QQuickItem::ItemIsFocusScope) != 0) {
        return true;
    }
    return false;
}

bool hitTestInteractiveTree(QQuickItem *item, const QPointF &scenePos)
{
    if (item == nullptr || !item->isVisible() || item->opacity() <= 0.0) {
        return false;
    }
    if (item->property("dragThrough").toBool()) {
        return false;
    }

    const QRectF itemRect = item->mapRectToScene(QRectF(0.0, 0.0, item->width(), item->height()));
    const bool containsPoint = item->width() > 0.0 && item->height() > 0.0 && itemRect.contains(scenePos);

    if (item->clip() && !containsPoint) {
        return false;
    }

    const QList<QQuickItem *> children = item->childItems();
    for (auto it = children.crbegin(); it != children.crend(); ++it) {
        if (hitTestInteractiveTree(*it, scenePos)) {
            return true;
        }
    }

    return containsPoint && isInteractiveQuickItem(item);
}

#if defined(_WIN32)
void setSwapChainBackground(ID3D11DeviceContext *context, const QColor &color)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11RenderTargetView> target;
    context->OMGetRenderTargets(1, target.GetAddressOf(), nullptr);
    if (!target) {
        return;
    }
    ComPtr<ID3D11Resource> buffer;
    target->GetResource(buffer.GetAddressOf());
    ComPtr<IDXGISurface> surface;
    ComPtr<IDXGISwapChain1> swapChain;
    if (buffer && SUCCEEDED(buffer.As(&surface)) && SUCCEEDED(surface->GetParent(IID_PPV_ARGS(&swapChain)))) {
        const DXGI_RGBA fill{color.redF(), color.greenF(), color.blueF(), 1.0f};
        swapChain->SetBackgroundColor(&fill);
    }
}

void adjustMaximizedRectForAutoHideTaskbar(HWND hwnd, RECT &rect)
{
    APPBARDATA stateData{};
    stateData.cbSize = sizeof(stateData);
    if ((SHAppBarMessage(ABM_GETSTATE, &stateData) & ABS_AUTOHIDE) == 0) {
        return;
    }

    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return;
    }

    constexpr UINT kEdges[] = {ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT};
    for (UINT edge : kEdges) {
        APPBARDATA edgeData{};
        edgeData.cbSize = sizeof(edgeData);
        edgeData.uEdge = edge;
        edgeData.rc = mi.rcMonitor;
        HWND taskbar = reinterpret_cast<HWND>(SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &edgeData));
        if (taskbar != nullptr && MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST) == monitor) {
            constexpr int kAutoHideMargin = 2;
            switch (edge) {
            case ABE_BOTTOM:
                rect.bottom -= kAutoHideMargin;
                break;
            case ABE_TOP:
                rect.top += kAutoHideMargin;
                break;
            case ABE_LEFT:
                rect.left += kAutoHideMargin;
                break;
            case ABE_RIGHT:
                rect.right -= kAutoHideMargin;
                break;
            default:
                break;
            }
            break;
        }
    }
}

uint32_t queryTokenIntegrityRid(HANDLE token)
{
    uint8_t buf[128] = {};
    DWORD needed = 0;
    if (!GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &needed)) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const auto *til = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(buf);
    if (til->Label.Sid == nullptr || !IsValidSid(til->Label.Sid)) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const UCHAR *count = GetSidSubAuthorityCount(til->Label.Sid);
    if (count == nullptr || *count == 0) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const DWORD *rid = GetSidSubAuthority(til->Label.Sid, static_cast<DWORD>(*count - 1));
    return rid != nullptr ? static_cast<uint32_t>(*rid) : SECURITY_MANDATORY_MEDIUM_RID;
}

uint32_t currentProcessIntegrityRid(bool &outHasUiAccess)
{
    static const struct Cached {
        uint32_t rid = SECURITY_MANDATORY_MEDIUM_RID;
        bool uiAccess = false;
    } cached = [] {
        Cached c{};
        HANDLE tok = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            c.rid = queryTokenIntegrityRid(tok);
            DWORD ui = 0;
            DWORD len = 0;
            if (GetTokenInformation(tok, TokenUIAccess, &ui, sizeof(ui), &len)) {
                c.uiAccess = (ui != 0);
            }
            CloseHandle(tok);
        }
        return c;
    }();
    outHasUiAccess = cached.uiAccess;
    return cached.rid;
}

bool canCurrentProcessInjectIntoWindow(HWND targetHwnd)
{
    if (targetHwnd == nullptr) {
        return false;
    }
    bool hasUiAccess = false;
    const uint32_t selfRid = currentProcessIntegrityRid(hasUiAccess);
    if (selfRid >= SECURITY_MANDATORY_SYSTEM_RID) {
        return true;
    }
    if (hasUiAccess && selfRid >= SECURITY_MANDATORY_MEDIUM_RID) {
        return true;
    }
    DWORD pid = 0;
    if (GetWindowThreadProcessId(targetHwnd, &pid) == 0 || pid == 0) {
        return false;
    }
    if (pid == GetCurrentProcessId()) {
        return true;
    }
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == nullptr) {
        return GetLastError() != ERROR_ACCESS_DENIED;
    }
    HANDLE tok = nullptr;
    bool allowed = true;
    if (OpenProcessToken(proc, TOKEN_QUERY, &tok)) {
        const uint32_t targetRid = queryTokenIntegrityRid(tok);
        DWORD targetUi = 0;
        DWORD retLen = 0;
        const bool targetHasUiAccess =
            GetTokenInformation(tok, TokenUIAccess, &targetUi, sizeof(targetUi), &retLen) != FALSE && targetUi != 0;
        allowed = (targetRid <= selfRid) && (!targetHasUiAccess || hasUiAccess || selfRid >= SECURITY_MANDATORY_HIGH_RID);
        CloseHandle(tok);
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
        allowed = false;
    }
    CloseHandle(proc);
    return allowed;
}

bool isShellDesktopOrTrayWindow(HWND hwnd, HWND shellHwnd, HWND trayHwnd)
{
    if (hwnd == nullptr) {
        return false;
    }
    if (hwnd == shellHwnd || hwnd == trayHwnd) {
        return true;
    }
    wchar_t cls[64] = {};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) {
        return false;
    }
    return _wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0
        || _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}
#endif

} // namespace

WindowChromeController::WindowChromeController(QObject *parent)
    : QObject(parent)
{
#if defined(_WIN32)
    refreshWindowsAccent();
#endif
    m_fullscreenCursorTimer = new QTimer(this);
    m_fullscreenCursorTimer->setInterval(50);
    connect(m_fullscreenCursorTimer, &QTimer::timeout, this, &WindowChromeController::pollFullscreenCursor);
    if (auto *app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

WindowChromeController::~WindowChromeController()
{
    if (auto *app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
    detachFromWindow();
}

bool WindowChromeController::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type type = event->type();
    if (type == QEvent::Show || type == QEvent::Hide || type == QEvent::Expose) {
        if (auto *win = qobject_cast<QQuickWindow *>(watched); win != nullptr && win != m_window) {
            // 辅助窗口 / ToolTip / Popup.Window 绝不常驻 D3D11 渲染上下文：
            // 首次见到该辅助窗口时绑定 visibleChanged，隐藏 400 ms 后自动释放独立 D3D11 设备与 SwapChain，
            // 再次显示时刷新其中的 QQuickShape 图标。
            if (!win->property("_pfSecondaryHooked").toBool()) {
                win->setProperty("_pfSecondaryHooked", true);
                win->setPersistentSceneGraph(false);
                win->setPersistentGraphics(false);
                QPointer<QQuickWindow> winGuard(win);
                connect(win, &QWindow::visibleChanged, this, [this, winGuard](bool visible) {
                    if (!winGuard) {
                        return;
                    }
                    if (!visible) {
                        QTimer::singleShot(400, this, [winGuard] {
                            if (winGuard && !winGuard->isVisible()) {
                                winGuard->releaseResources();
                                winGuard->setProperty("_pfShapesNeedRefresh", true);
                            }
                        });
                    } else if (winGuard->property("_pfShapesNeedRefresh").toBool()) {
                        winGuard->setProperty("_pfShapesNeedRefresh", false);
                        QTimer::singleShot(0, this, [winGuard] {
                            if (winGuard && winGuard->isVisible()) {
                                refreshShapesInWindow(winGuard);
                            }
                        });
                    }
                });
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void WindowChromeController::setWindow(QQuickWindow *window)
{
    if (m_window == window) {
        return;
    }
    detachFromWindow();
    m_window = window;
    attachToWindow();
    emit windowChanged();
}

void WindowChromeController::setTitleBarItem(QQuickItem *item)
{
    if (m_titleBarItem == item) {
        return;
    }
    m_titleBarItem = item;
    emit titleBarItemChanged();
}

void WindowChromeController::setMaximizeButton(QQuickItem *item)
{
    if (m_maximizeButton == item) {
        return;
    }
    m_maximizeButton = item;
    emit maximizeButtonChanged();
}

void WindowChromeController::setDarkMode(bool dark)
{
    if (m_darkMode == dark) {
        return;
    }
    m_darkMode = dark;
    applyDwmAttributes();
    emit darkModeChanged();
}

void WindowChromeController::setBackgroundColor(const QColor &color)
{
    if (!color.isValid() || m_backgroundColor == color) {
        return;
    }
    m_backgroundColor = color;
    if (m_window) {
        m_window->update();
    }
    emit backgroundColorChanged();
}

void WindowChromeController::setTitleBarColor(const QColor &color)
{
    if (!color.isValid() || m_titleBarColor == color) {
        return;
    }
    m_titleBarColor = color;
    emit titleBarColorChanged();
}

void WindowChromeController::registerInteractiveItem(QQuickItem *item)
{
    if (item == nullptr) {
        return;
    }
    for (const auto &existing : m_interactiveItems) {
        if (existing == item) {
            return;
        }
    }
    m_interactiveItems.append(item);
}

void WindowChromeController::unregisterInteractiveItem(QQuickItem *item)
{
    m_interactiveItems.removeIf([item](const QPointer<QQuickItem> &ptr) {
        return ptr.isNull() || ptr == item;
    });
}

void WindowChromeController::registerInteractiveContainer(QQuickItem *container)
{
    if (container == nullptr) {
        return;
    }
    for (const auto &existing : m_interactiveContainers) {
        if (existing == container) {
            return;
        }
    }
    m_interactiveContainers.append(container);
}

void WindowChromeController::unregisterInteractiveContainer(QQuickItem *container)
{
    m_interactiveContainers.removeIf([container](const QPointer<QQuickItem> &ptr) {
        return ptr.isNull() || ptr == container;
    });
}

void WindowChromeController::minimize()
{
    if (m_window.isNull()) {
        return;
    }
    transferForegroundBeforeDeactivate(false);
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd != nullptr) {
        ShowWindow(hwnd, SW_MINIMIZE);
        setMinimized(IsIconic(hwnd) != FALSE);
        return;
    }
#endif
    m_window->showMinimized();
    setMinimized(true);
}

void WindowChromeController::restoreFromMinimized()
{
    if (m_window.isNull()) {
        return;
    }
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd != nullptr) {
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        setMinimized(IsIconic(hwnd) != FALSE);
        setMaximized(IsZoomed(hwnd) != FALSE);
        return;
    }
#endif
    if (m_window->windowStates() & Qt::WindowMinimized) {
        if (m_window->windowStates() & Qt::WindowMaximized) {
            m_window->showMaximized();
        } else {
            m_window->showNormal();
        }
    }
    setMinimized(false);
}

void WindowChromeController::hideToTray()
{
    if (m_window.isNull()) {
        return;
    }
    transferForegroundBeforeDeactivate(true);
    m_window->hide();
}

void WindowChromeController::setServiceManaged(bool managed)
{
    if (m_serviceManaged == managed) {
        return;
    }
    m_serviceManaged = managed;
    emit serviceManagedChanged();
}

void WindowChromeController::transferForegroundBeforeDeactivate(bool alwaysActivateFallback)
{
#if defined(_WIN32)
    if (m_window.isNull()) {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd == nullptr || GetForegroundWindow() != hwnd) {
        return;
    }

    // 普通用户态（未由 SYSTEM 服务托管）下，若主窗口隐藏到托盘或最小化时系统默认将焦点回退给
    // 下方的管理员权限（High Integrity）窗口，Windows 内核 UIPI 会立刻拒绝整个桌面的 SendInput 注入，
    // 导致远端控制端连移动鼠标去点击桌面或普通窗口都无法做到（只能观看）；若下方无任何窗口，SW_HIDE
    // 还会令 GetForegroundWindow 变为 NULL 导致键盘注入丢失焦点目标。
    // 因此趁本窗口仍持有前台权限时，主动将焦点移交给 Z 序下方首个可注入的普通窗口，无合适窗口时回退桌面 Shell。
    const DWORD selfPid = GetCurrentProcessId();
    const HWND shellHwnd = GetShellWindow();
    const HWND trayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool mustFilterUipi = !m_serviceManaged;

    HWND candidate = nullptr;
    bool skippedElevated = false;

    for (HWND cur = GetWindow(hwnd, GW_HWNDNEXT); cur != nullptr; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if (cur == hwnd || !IsWindowVisible(cur) || !IsWindowEnabled(cur) || IsIconic(cur)) {
            continue;
        }
        DWORD pid = 0;
        GetWindowThreadProcessId(cur, &pid);
        if (pid == selfPid) {
            continue;
        }
        if (isShellDesktopOrTrayWindow(cur, shellHwnd, trayHwnd)) {
            continue;
        }
        if (GetWindow(cur, GW_OWNER) == hwnd) {
            continue;
        }
        const LONG_PTR exStyle = GetWindowLongPtrW(cur, GWL_EXSTYLE);
        if ((exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0) {
            continue;
        }
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            continue;
        }
        RECT rc{};
        if (!GetWindowRect(cur, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
            continue;
        }
        if (mustFilterUipi && !canCurrentProcessInjectIntoWindow(cur)) {
            skippedElevated = true;
            continue;
        }
        candidate = cur;
        break;
    }

    if (candidate != nullptr) {
        if (alwaysActivateFallback || skippedElevated) {
            SetForegroundWindow(candidate);
        }
        return;
    }

    if (alwaysActivateFallback || skippedElevated) {
        if (shellHwnd != nullptr && (!mustFilterUipi || canCurrentProcessInjectIntoWindow(shellHwnd))) {
            if (SetForegroundWindow(shellHwnd) != FALSE) {
                return;
            }
        }
        if (trayHwnd != nullptr && (!mustFilterUipi || canCurrentProcessInjectIntoWindow(trayHwnd))) {
            SetForegroundWindow(trayHwnd);
        }
    }
#else
    Q_UNUSED(alwaysActivateFallback)
#endif
}

void WindowChromeController::toggleMaximize()
{
    if (m_window.isNull()) {
        return;
    }
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd != nullptr) {
        ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        setMinimized(IsIconic(hwnd) != FALSE);
        setMaximized(IsZoomed(hwnd) != FALSE);
        return;
    }
#endif
    if (m_window->windowState() & Qt::WindowMaximized) {
        m_window->showNormal();
    } else {
        m_window->showMaximized();
    }
}

void WindowChromeController::enterFullscreen()
{
    if (m_window.isNull()) {
        return;
    }
    setFullscreen(true);
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd != nullptr) {
        applyDwmAttributes();
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const LONG_PTR fsStyle = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU))
            | WS_CLIPCHILDREN;
        if (fsStyle != style) {
            SetWindowLongPtrW(hwnd, GWL_STYLE, fsStyle);
        }
    }
#endif
    m_window->showFullScreen();
}

void WindowChromeController::exitFullscreen(bool restoreMaximized)
{
    if (m_window.isNull()) {
        return;
    }
    setFullscreen(false);
    if (restoreMaximized) {
        m_window->showMaximized();
    } else {
        m_window->showNormal();
    }
    applyNativeChrome();
}

void WindowChromeController::setTrackFullscreenTopEdge(bool track)
{
    if (m_trackFullscreenTopEdge == track) {
        return;
    }
    m_trackFullscreenTopEdge = track;
    if (m_trackFullscreenTopEdge) {
        if (m_fullscreenCursorTimer != nullptr && !m_fullscreenCursorTimer->isActive()) {
            m_fullscreenCursorTimer->start();
        }
        pollFullscreenCursor();
    } else {
        if (m_fullscreenCursorTimer != nullptr) {
            m_fullscreenCursorTimer->stop();
        }
        setCursorAtTopEdge(false);
        setCursorOverFullscreenOverlay(false);
    }
    emit trackFullscreenTopEdgeChanged();
}

void WindowChromeController::setFullscreenOverlayWindow(QWindow *window)
{
    if (m_fullscreenOverlayWindow == window) {
        return;
    }
    m_fullscreenOverlayWindow = window;
    emit fullscreenOverlayWindowChanged();
}

void WindowChromeController::showSystemMenu(double sceneX, double sceneY)
{
    if (m_window.isNull()) {
        return;
    }
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (hwnd == nullptr) {
        return;
    }
    const qreal dpr = m_window->devicePixelRatio();
    POINT pt{
        static_cast<LONG>(std::lround(sceneX * dpr)),
        static_cast<LONG>(std::lround(sceneY * dpr)),
    };
    ClientToScreen(hwnd, &pt);
    popupSystemMenuAtScreenPos(pt.x, pt.y);
#else
    Q_UNUSED(sceneX)
    Q_UNUSED(sceneY)
#endif
}

void WindowChromeController::attachToWindow()
{
    if (m_window.isNull()) {
        return;
    }

#if defined(_WIN32)
    if (QQuickWindow::graphicsApi() == QSGRendererInterface::Direct3D11) {
        auto format = m_window->requestedFormat();
        format.setSwapInterval(0);
        m_window->setFormat(format);
    }
    struct ResizeFill {
        QColor requested;
        QColor configured;
        QRhiSwapChain *chain = nullptr;
    };
    auto fill = std::make_shared<ResizeFill>();
    connect(m_window, &QQuickWindow::beforeSynchronizing, this, [this, fill] {
        fill->requested = m_backgroundColor;
    }, Qt::DirectConnection);
    const auto forgetChain = [fill] { fill->chain = nullptr; };
    connect(m_window, &QQuickWindow::sceneGraphAboutToStop, this, forgetChain, Qt::DirectConnection);
    connect(m_window, &QQuickWindow::sceneGraphInvalidated, this, forgetChain, Qt::DirectConnection);
    connect(m_window, &QQuickWindow::beforeRenderPassRecording, this, [window = m_window.data(), fill] {
        auto *chain = window->swapChain();
        if (!chain || (chain == fill->chain && fill->configured == fill->requested)) {
            return;
        }
        auto *renderer = window->rendererInterface();
        if (renderer->graphicsApi() == QSGRendererInterface::Direct3D11) {
            auto *context = static_cast<ID3D11DeviceContext *>(
                renderer->getResource(window, QSGRendererInterface::DeviceContextResource));
            if (context) {
                window->beginExternalCommands();
                setSwapChainBackground(context, fill->requested);
                window->endExternalCommands();
                fill->chain = chain;
                fill->configured = fill->requested;
            }
        }
    }, Qt::DirectConnection);
#endif

    connect(m_window, &QWindow::windowStateChanged, this, [this](Qt::WindowState state) {
        const bool nowFullscreen = (state & Qt::WindowFullScreen) != 0;
        const bool wasFullscreen = m_fullscreen;
#if defined(_WIN32)
        HWND hwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : (!m_window.isNull() ? static_cast<quintptr>(m_window->winId()) : 0));
        const bool iconic = hwnd != nullptr ? (IsIconic(hwnd) != FALSE) : ((state & Qt::WindowMinimized) != 0);
        setMinimized(iconic);
        setMaximized(!iconic && (hwnd != nullptr ? (IsZoomed(hwnd) != FALSE) : ((state & Qt::WindowMaximized) != 0)));
#else
        const bool iconic = (state & Qt::WindowMinimized) != 0;
        setMinimized(iconic);
        setMaximized(!iconic && (state & Qt::WindowMaximized) != 0);
#endif
        setFullscreen(nowFullscreen);
        if (wasFullscreen && !nowFullscreen) {
            applyNativeChrome();
        } else if (!wasFullscreen && nowFullscreen) {
            applyDwmAttributes();
        }
    });
    connect(m_window, &QWindow::activeChanged, this, [this]() {
        if (!m_window.isNull()) {
            const bool isActive = m_window->isActive();
            setActive(isActive);
            if (!isActive) {
                setMaximizeHovered(false);
                setMaximizePressed(false);
            }
        }
    });
    connect(m_window, &QQuickWindow::sceneGraphInvalidated, this, [this] {
        m_releasedForTray = true;
    }, Qt::QueuedConnection);
    connect(m_window, &QWindow::visibleChanged, this, [this](bool visible) {
        if (visible) {
            if (!m_chromeApplied || m_hwnd == 0) {
                applyNativeChrome();
            }
            if (m_releasedForTray && !m_window.isNull()) {
                m_releasedForTray = false;
                QPointer<QQuickWindow> guard(m_window);
                QTimer::singleShot(0, this, [guard] {
                    if (guard && guard->isVisible()) {
                        refreshShapesInWindow(guard);
                    }
                });
            }
        }
    });

    setMinimized((m_window->windowState() & Qt::WindowMinimized) != 0);
    setMaximized((m_window->windowState() & Qt::WindowMaximized) != 0);
    setFullscreen((m_window->windowState() & Qt::WindowFullScreen) != 0);
    setActive(m_window->isActive());

    applyNativeChrome();
}

void WindowChromeController::detachFromWindow()
{
    if (!m_window.isNull()) {
        disconnect(m_window, nullptr, this, nullptr);
    }
    removeNativeSubclass();
    m_hwnd = 0;
    m_chromeApplied = false;
    m_trackingNcLeave = false;
    setMaximizeHovered(false);
    setMaximizePressed(false);
}

void WindowChromeController::applyNativeChrome()
{
    if (m_window.isNull()) {
        return;
    }
#if defined(_WIN32)
    HWND hwnd = reinterpret_cast<HWND>(m_window->winId());
    if (hwnd == nullptr) {
        return;
    }

    if (m_subclassInstalled && m_hwnd != reinterpret_cast<quintptr>(hwnd)) {
        removeNativeSubclass();
    }

    m_hwnd = reinterpret_cast<quintptr>(hwnd);

    if (!m_subclassInstalled) {
        const BOOL ok = SetWindowSubclass(
            hwnd,
            reinterpret_cast<SUBCLASSPROC>(&WindowChromeController::subclassProc),
            kWindowChromeSubclassId,
            reinterpret_cast<DWORD_PTR>(this));
        m_subclassInstalled = (ok != FALSE);
    }

    // 保留 Windows 原生标题栏/缩放/最大化样式位，这是 Aero Snap 与 Windows 11 Snap Layouts 的前提；
    // WS_CLIPCHILDREN 确保嵌入式远程画面子窗口可见时不被父窗口重绘覆盖。
    // 全屏模式下移除标题栏/边框样式位，让 DWM 按无边框全屏合成（彻底隐藏任务栏、消除四角圆角漏边）。
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR requiredStyle = isFullscreenActive()
        ? ((style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU)) | WS_CLIPCHILDREN)
        : (style | WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN);
    if (requiredStyle != style) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, requiredStyle);
    }

    applyDwmAttributes();

    // 触发 WM_NCCALCSIZE 重新计算非客户区，立刻移除原生标题栏外观。
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    m_chromeApplied = true;
    setMinimized(IsIconic(hwnd) != FALSE);
    setMaximized(!m_minimized && IsZoomed(hwnd) != FALSE);
#endif
}

void WindowChromeController::removeNativeSubclass()
{
#if defined(_WIN32)
    if (m_subclassInstalled && m_hwnd != 0) {
        RemoveWindowSubclass(
            reinterpret_cast<HWND>(m_hwnd),
            reinterpret_cast<SUBCLASSPROC>(&WindowChromeController::subclassProc),
            kWindowChromeSubclassId);
    }
    m_subclassInstalled = false;
#endif
}

void WindowChromeController::applyDwmAttributes()
{
#if defined(_WIN32)
    if (m_hwnd == 0) {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd);

    // 全屏模式关闭圆角和玻璃扩展边，避免四角漏桌面或底部出现 1px 细线；窗口模式恢复 Windows 11 原生圆角与投影。
    const bool fs = isFullscreenActive();
    const DWORD cornerPref = fs ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

    // 同步深浅色 DWM 边框与系统菜单风格。
    const BOOL darkValue = m_darkMode ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkValue, sizeof(darkValue));

    // 扩展 1px 玻璃边框到客户区底部，保留 Windows 11 原生投影阴影与 1px 描边。
    const MARGINS margins = fs ? MARGINS{0, 0, 0, 0} : MARGINS{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
#endif
}

void WindowChromeController::setMaximized(bool maximized)
{
    if (m_maximized == maximized) {
        return;
    }
    m_maximized = maximized;
    emit maximizedChanged();
}

void WindowChromeController::setMinimized(bool minimized)
{
    if (m_minimized == minimized) {
        return;
    }
    m_minimized = minimized;
    emit minimizedChanged();
}

void WindowChromeController::setFullscreen(bool fullscreen)
{
    if (m_fullscreen == fullscreen) {
        return;
    }
    m_fullscreen = fullscreen;
    emit fullscreenChanged();
}

bool WindowChromeController::isFullscreenActive() const
{
    return m_fullscreen
        || (!m_window.isNull() && ((m_window->windowStates() & Qt::WindowFullScreen) != 0));
}

void WindowChromeController::setCursorAtTopEdge(bool atEdge)
{
    if (m_cursorAtTopEdge == atEdge) {
        return;
    }
    m_cursorAtTopEdge = atEdge;
    emit cursorAtTopEdgeChanged();
}

void WindowChromeController::setCursorOverFullscreenOverlay(bool over)
{
    if (m_cursorOverFullscreenOverlay == over) {
        return;
    }
    m_cursorOverFullscreenOverlay = over;
    emit cursorOverFullscreenOverlayChanged();
}

void WindowChromeController::pollFullscreenCursor()
{
    if (!m_trackFullscreenTopEdge || m_window.isNull()) {
        setCursorAtTopEdge(false);
        setCursorOverFullscreenOverlay(false);
        return;
    }
#if defined(_WIN32)
    HWND mainHwnd = reinterpret_cast<HWND>(m_hwnd != 0 ? m_hwnd : static_cast<quintptr>(m_window->winId()));
    if (mainHwnd == nullptr || !IsWindowVisible(mainHwnd)) {
        setCursorAtTopEdge(false);
        setCursorOverFullscreenOverlay(false);
        return;
    }
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        return;
    }
    RECT winRect{};
    if (!GetWindowRect(mainHwnd, &winRect)) {
        return;
    }
    HWND overlayHwnd = (!m_fullscreenOverlayWindow.isNull() && m_fullscreenOverlayWindow->isVisible())
        ? reinterpret_cast<HWND>(m_fullscreenOverlayWindow->winId())
        : nullptr;

    auto belongsToSessionWindow = [&](HWND rootHwnd) -> bool {
        if (rootHwnd == nullptr) {
            return false;
        }
        if (rootHwnd == mainHwnd || (overlayHwnd != nullptr && rootHwnd == overlayHwnd)) {
            return true;
        }
        HWND owner = GetWindow(rootHwnd, GW_OWNER);
        return owner == mainHwnd || (overlayHwnd != nullptr && owner == overlayHwnd);
    };

    HWND under = WindowFromPoint(pt);
    HWND rootUnder = under != nullptr ? GetAncestor(under, GA_ROOT) : nullptr;
    const bool overOurApp = belongsToSessionWindow(rootUnder);

    const qreal dpr = std::max<qreal>(1.0, m_window->devicePixelRatio());
    const int topTriggerPx = std::max(2, static_cast<int>(std::lround(3.0 * dpr)));
    const bool inHoriz = (pt.x >= winRect.left && pt.x < winRect.right);
    const bool atTop = overOurApp && inHoriz && (pt.y >= winRect.top && pt.y <= winRect.top + topTriggerPx);

    bool overOverlay = false;
    if (overlayHwnd != nullptr && IsWindowVisible(overlayHwnd)) {
        RECT ovRect{};
        if (GetWindowRect(overlayHwnd, &ovRect)) {
            overOverlay = (pt.x >= ovRect.left && pt.x < ovRect.right
                           && pt.y >= ovRect.top && pt.y < ovRect.bottom);
        }
    }
    setCursorAtTopEdge(atTop);
    setCursorOverFullscreenOverlay(overOverlay);
#endif
}

void WindowChromeController::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    emit activeChanged();
}

void WindowChromeController::setMaximizeHovered(bool hovered)
{
    if (m_maximizeHovered == hovered) {
        return;
    }
    m_maximizeHovered = hovered;
    emit maximizeHoveredChanged();
}

void WindowChromeController::setMaximizePressed(bool pressed)
{
    if (m_maximizePressed == pressed) {
        return;
    }
    m_maximizePressed = pressed;
    emit maximizePressedChanged();
}

bool WindowChromeController::hitTestItem(QQuickItem *item, const QPointF &scenePos) const
{
    if (item == nullptr || !item->isVisible() || item->opacity() <= 0.0) {
        return false;
    }
    if (item->width() <= 0.0 || item->height() <= 0.0) {
        return false;
    }
    const QRectF rect = item->mapRectToScene(QRectF(0.0, 0.0, item->width(), item->height()));
    return rect.contains(scenePos);
}

bool WindowChromeController::isPointOnInteractiveArea(const QPointF &scenePos) const
{
    for (const auto &item : m_interactiveItems) {
        if (!item.isNull() && hitTestItem(item, scenePos)) {
            return true;
        }
    }
    for (const auto &container : m_interactiveContainers) {
        if (!container.isNull() && hitTestInteractiveTree(container, scenePos)) {
            return true;
        }
    }
    return false;
}

void WindowChromeController::popupSystemMenuAtScreenPos(int screenX, int screenY)
{
#if defined(_WIN32)
    if (m_hwnd == 0) {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd);
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (menu == nullptr) {
        return;
    }

    const bool zoomed = IsZoomed(hwnd) != FALSE;
    EnableMenuItem(menu, SC_RESTORE, MF_BYCOMMAND | (zoomed ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, SC_MOVE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_SIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_MINIMIZE, MF_BYCOMMAND | MF_ENABLED);
    EnableMenuItem(menu, SC_MAXIMIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    SetMenuDefaultItem(menu, zoomed ? SC_RESTORE : SC_MAXIMIZE, FALSE);

    const UINT cmd = static_cast<UINT>(
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, hwnd, nullptr));
    if (cmd != 0) {
        PostMessageW(hwnd, WM_SYSCOMMAND, cmd, 0);
    }
#else
    Q_UNUSED(screenX)
    Q_UNUSED(screenY)
#endif
}

void WindowChromeController::releaseResourcesForTray()
{
    if (m_window.isNull() || m_window->isVisible()) {
        return;
    }
    // 窗口隐藏到托盘且无活跃远程会话时释放 Qt Quick SceneGraph / D3D11 RHI 纹理图集与 SwapChain，
    // 并提示操作系统回收空闲工作集；窗口重新 show() 时 Qt 自动按需重建并刷新全部 QQuickShape。
    m_window->setPersistentSceneGraph(false);
    m_window->setPersistentGraphics(false);
    m_window->releaseResources();
    m_releasedForTray = true;
    reclaimMemoryAfterSession();
#if defined(_WIN32)
    // 仅在窗口真正隐藏到托盘进入后台闲置时裁剪工作集，避免在前台可见状态下强清热页。
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0);
#endif
}

void WindowChromeController::reclaimMemoryAfterSession()
{
    // 1. 释放所有已隐藏的辅助 / 弹窗 QQuickWindow（ToolTip、Popup.Window 等）的 D3D11 渲染资源。
    for (QWindow *w : QGuiApplication::allWindows()) {
        if (auto *qw = qobject_cast<QQuickWindow *>(w); qw != nullptr && qw != m_window && !qw->isVisible()) {
            qw->setPersistentSceneGraph(false);
            qw->setPersistentGraphics(false);
            qw->releaseResources();
            qw->setProperty("_pfShapesNeedRefresh", true);
        }
    }
    // 2. 触发 QML JS 垃圾回收与组件缓存裁剪，回收已卸载的 RemoteToolbar / 确认窗 / 设置页对象。
    if (QQmlEngine *engine = qmlEngine(this)) {
        engine->collectGarbage();
        engine->trimComponentCache();
    }
    QPixmapCache::clear();
#if defined(_WIN32)
    _heapmin();
    HeapCompact(GetProcessHeap(), 0);
#endif
}

#if defined(_WIN32)
qintptr __stdcall WindowChromeController::subclassProc(void *hwndPtr, unsigned int msg, quintptr wParam,
                                                       qintptr lParam, quintptr subclassId, quintptr refData)
{
    HWND hwnd = reinterpret_cast<HWND>(hwndPtr);
    auto *self = reinterpret_cast<WindowChromeController *>(refData);

    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, reinterpret_cast<SUBCLASSPROC>(&WindowChromeController::subclassProc), subclassId);
        if (self != nullptr && self->m_hwnd == reinterpret_cast<quintptr>(hwnd)) {
            self->m_subclassInstalled = false;
            self->m_hwnd = 0;
        }
        return DefSubclassProc(hwnd, msg, static_cast<WPARAM>(wParam), static_cast<LPARAM>(lParam));
    }

    if (self != nullptr) {
        qintptr result = 0;
        if (self->handleWin32Message(hwndPtr, msg, wParam, lParam, result)) {
            return result;
        }
    }

    return DefSubclassProc(hwnd, msg, static_cast<WPARAM>(wParam), static_cast<LPARAM>(lParam));
}

void WindowChromeController::refreshWindowsAccent()
{
    // 直接读 DWM 注册表获取系统强调色，避免拉入整个 WinRT (Windows.UI.dll / runtimeobject) 运行时。
    DWORD val = 0;
    DWORD cb = sizeof(val);
    QColor accent;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD,
                     nullptr, &val, &cb)
        == ERROR_SUCCESS) {
        // DWM AccentColor 存储顺序为 0xAABBGGRR。
        accent = QColor(static_cast<int>(val & 0xFFu), static_cast<int>((val >> 8) & 0xFFu),
                        static_cast<int>((val >> 16) & 0xFFu));
    } else {
        cb = sizeof(val);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor",
                         RRF_RT_REG_DWORD, nullptr, &val, &cb)
            == ERROR_SUCCESS) {
            // ColorizationColor 存储顺序为 0xAARRGGBB。
            accent = QColor(static_cast<int>((val >> 16) & 0xFFu), static_cast<int>((val >> 8) & 0xFFu),
                            static_cast<int>(val & 0xFFu));
        }
    }
    if (accent.isValid() && accent != m_windowsAccent) {
        m_windowsAccent = accent;
        emit windowsAccentChanged();
    }
}

bool WindowChromeController::handleWin32Message(void *hwndPtr, unsigned int msg, quintptr wParam,
                                                qintptr lParam, qintptr &outResult)
{
    if (m_window.isNull()) {
        return false;
    }

    HWND targetHwnd = reinterpret_cast<HWND>(hwndPtr);

    switch (msg) {
    case WM_NCCALCSIZE: {
        if (wParam == TRUE) {
            auto *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(lParam);
            if (!isFullscreenActive() && IsZoomed(targetHwnd)) {
                const UINT dpi = GetDpiForWindow(targetHwnd);
                const int frameX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi)
                                 + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                const int frameY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                                 + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                params->rgrc[0].left += frameX;
                params->rgrc[0].right -= frameX;
                params->rgrc[0].top += frameY;
                params->rgrc[0].bottom -= frameY;
                adjustMaximizedRectForAutoHideTaskbar(targetHwnd, params->rgrc[0]);
            }
            outResult = 0;
            return true;
        }
        break;
    }

    case WM_NCHITTEST: {
        if (isFullscreenActive()) {
            outResult = HTCLIENT;
            return true;
        }
        const int screenX = GET_X_LPARAM(lParam);
        const int screenY = GET_Y_LPARAM(lParam);

        RECT winRect{};
        GetWindowRect(targetHwnd, &winRect);

        const qreal dpr = std::max<qreal>(1.0, m_window->devicePixelRatio());

        // 1. 非最大化状态下优先检测 8 向缩放热区（顶部热区稍窄，避免遮挡右上角按钮顶部）。
        if (!IsZoomed(targetHwnd)) {
            const UINT dpi = GetDpiForWindow(targetHwnd);
            const int sideBorder = std::max(6, GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi)
                                             + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi));
            const int bottomBorder = std::max(6, GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                                               + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi));
            const int topBorder = std::max(4, static_cast<int>(std::lround(4.0 * dpr)));

            const bool onLeft = screenX >= winRect.left && screenX < winRect.left + sideBorder;
            const bool onRight = screenX < winRect.right && screenX >= winRect.right - sideBorder;
            const bool onTop = screenY >= winRect.top && screenY < winRect.top + topBorder;
            const bool onBottom = screenY < winRect.bottom && screenY >= winRect.bottom - bottomBorder;

            if (onTop && onLeft) {
                outResult = HTTOPLEFT;
                return true;
            }
            if (onTop && onRight) {
                outResult = HTTOPRIGHT;
                return true;
            }
            if (onBottom && onLeft) {
                outResult = HTBOTTOMLEFT;
                return true;
            }
            if (onBottom && onRight) {
                outResult = HTBOTTOMRIGHT;
                return true;
            }
            if (onTop) {
                outResult = HTTOP;
                return true;
            }
            if (onBottom) {
                outResult = HTBOTTOM;
                return true;
            }
            if (onLeft) {
                outResult = HTLEFT;
                return true;
            }
            if (onRight) {
                outResult = HTRIGHT;
                return true;
            }
        }

        // 2. 换算为 Qt Quick 逻辑场景坐标（适配任意显示器 DPI 缩放）。
        POINT clientPt{screenX, screenY};
        ScreenToClient(targetHwnd, &clientPt);
        const QPointF scenePos(clientPt.x / dpr, clientPt.y / dpr);

        // 3. 最大化按钮返回 HTMAXBUTTON，以原生触发 Windows 11 Snap Layouts 悬浮布局面板。
        if (hitTestItem(m_maximizeButton, scenePos)) {
            outResult = HTMAXBUTTON;
            return true;
        }

        // 4. 标题栏内：交互控件返回 HTCLIENT，空白区返回 HTCAPTION（拖拽/双击最大化/Aero Snap）。
        if (hitTestItem(m_titleBarItem, scenePos)) {
            if (isPointOnInteractiveArea(scenePos)) {
                outResult = HTCLIENT;
                return true;
            }
            outResult = HTCAPTION;
            return true;
        }

        outResult = HTCLIENT;
        return true;
    }

    case WM_NCMOUSEMOVE: {
        if (wParam == HTMAXBUTTON) {
            setMaximizeHovered(true);
            if (!m_trackingNcLeave) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
                tme.hwndTrack = targetHwnd;
                if (TrackMouseEvent(&tme) != FALSE) {
                    m_trackingNcLeave = true;
                }
            }
            outResult = 0;
            return true;
        }
        setMaximizeHovered(false);
        break;
    }

    case WM_MOUSEMOVE: {
        setMaximizeHovered(false);
        break;
    }

    case WM_NCMOUSELEAVE: {
        m_trackingNcLeave = false;
        setMaximizeHovered(false);
        setMaximizePressed(false);
        break;
    }

    case WM_NCLBUTTONDOWN: {
        if (wParam == HTMAXBUTTON) {
            setMaximizePressed(true);
            outResult = 0;
            return true;
        }
        break;
    }

    case WM_NCLBUTTONUP: {
        if (wParam == HTMAXBUTTON) {
            const bool wasPressed = m_maximizePressed;
            setMaximizePressed(false);
            if (wasPressed) {
                toggleMaximize();
            }
            outResult = 0;
            return true;
        }
        setMaximizePressed(false);
        break;
    }

    case WM_NCLBUTTONDBLCLK: {
        if (wParam == HTMAXBUTTON) {
            outResult = 0;
            return true;
        }
        break;
    }

    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED: {
        setMaximizePressed(false);
        break;
    }

    case WM_NCRBUTTONUP: {
        if (wParam == HTCAPTION) {
            popupSystemMenuAtScreenPos(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            outResult = 0;
            return true;
        }
        break;
    }

    case WM_SYSCOMMAND: {
        if ((wParam & 0xFFF0u) == SC_MINIMIZE) {
            transferForegroundBeforeDeactivate(false);
        }
        break;
    }

    case WM_SIZE: {
        const bool iconic = (wParam == SIZE_MINIMIZED) || (IsIconic(targetHwnd) != FALSE);
        setMinimized(iconic);
        setMaximized(!iconic && IsZoomed(targetHwnd) != FALSE);
        setMaximizeHovered(false);
        setMaximizePressed(false);
        break;
    }

    case WM_ACTIVATE: {
        const bool isActive = LOWORD(wParam) != WA_INACTIVE;
        setActive(isActive);
        if (!isActive) {
            setMaximizeHovered(false);
            setMaximizePressed(false);
        }
        break;
    }

    case WM_STYLECHANGING: {
        // Qt 在 FramelessWindowHint 下有时会重写 GWL_STYLE，这里保住 Windows 11 原生样式位，
        // 既让 Qt 侧 frameMargins 恒为 0（零黑边），又保留 Snap Layouts / Aero Snap / 原生动画与圆角；
        // 全屏模式下仅保留 WS_CLIPCHILDREN，不强制加回边框与标题栏位。
        if (wParam == static_cast<quintptr>(GWL_STYLE) && lParam != 0) {
            auto *ss = reinterpret_cast<STYLESTRUCT *>(lParam);
            if (isFullscreenActive()) {
                ss->styleNew |= WS_CLIPCHILDREN;
            } else {
                ss->styleNew |= (WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN);
            }
        }
        break;
    }

    case WM_ERASEBKGND: {
        // GDI 背景擦除沿用 QML 配色；交换链的内容由 Qt Quick 绘制。
        HDC hdc = reinterpret_cast<HDC>(wParam);
        if (hdc != nullptr) {
            RECT rc{};
            GetClientRect(targetHwnd, &rc);
            const qreal dpr = std::max<qreal>(1.0, m_window->devicePixelRatio());
            const int titleBarPx = (!m_titleBarItem.isNull() && m_titleBarItem->isVisible())
                ? static_cast<int>(std::lround(m_titleBarItem->height() * dpr))
                : 0;

            if (titleBarPx > 0 && titleBarPx < rc.bottom && m_titleBarColor.alpha() != 0) {
                RECT topRc = rc;
                topRc.bottom = titleBarPx;
                HBRUSH topBrush = CreateSolidBrush(RGB(m_titleBarColor.red(), m_titleBarColor.green(),
                                                       m_titleBarColor.blue()));
                if (topBrush != nullptr) {
                    FillRect(hdc, &topRc, topBrush);
                    DeleteObject(topBrush);
                }
                RECT bodyRc = rc;
                bodyRc.top = titleBarPx;
                HBRUSH bodyBrush = CreateSolidBrush(RGB(m_backgroundColor.red(), m_backgroundColor.green(),
                                                        m_backgroundColor.blue()));
                if (bodyBrush != nullptr) {
                    FillRect(hdc, &bodyRc, bodyBrush);
                    DeleteObject(bodyBrush);
                }
            } else {
                HBRUSH bodyBrush = CreateSolidBrush(RGB(m_backgroundColor.red(), m_backgroundColor.green(),
                                                        m_backgroundColor.blue()));
                if (bodyBrush != nullptr) {
                    FillRect(hdc, &rc, bodyBrush);
                    DeleteObject(bodyBrush);
                }
            }
            outResult = 1;
            return true;
        }
        break;
    }

    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        QMetaObject::invokeMethod(this, &WindowChromeController::refreshWindowsAccent, Qt::QueuedConnection);
        break;

    case WM_DWMCOMPOSITIONCHANGED: {
        applyDwmAttributes();
        break;
    }

    default:
        break;
    }

    return false;
}
#endif
