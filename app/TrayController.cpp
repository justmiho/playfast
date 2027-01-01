#include "TrayController.h"

#include <QCoreApplication>
#include <QMetaObject>

#if defined(_WIN32)

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <cmath>
#include <cstdint>
#include <cwchar>
#include <string>

namespace {

constexpr UINT kTrayIconId = 1;
constexpr UINT kTrayCallbackMsg = WM_APP + 101;
constexpr int kHotkeyToggleAgentBar = 0x5046;
constexpr wchar_t kTrayWindowClass[] = L"PlayfastTrayMessageWindowClass";
constexpr WORD kResIdAppIconColor = 101;
constexpr WORD kResIdAppIconGray = 102;

enum TrayMenuCommand : UINT {
    kCmdShowWindow = 1001,
    kCmdQuit = 1002,
    kCmdEnableService = 1003,
    kCmdToggleAgentBar = 1004,
};

HMODULE currentUiModuleHandle()
{
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&currentUiModuleHandle), &mod);
    return mod != nullptr ? mod : GetModuleHandleW(nullptr);
}

// 从嵌入的多尺寸 ICO 资源加载系统托盘图标：中转/信令服务器已连接时使用彩色图标，未连接时使用灰度图标。
HICON loadTrayAppIcon(bool relayConnected)
{
    const int cx = std::max(16, GetSystemMetrics(SM_CXSMICON));
    const int cy = std::max(16, GetSystemMetrics(SM_CYSMICON));
    const WORD resId = relayConnected ? kResIdAppIconColor : kResIdAppIconGray;

    const HMODULE uiMod = currentUiModuleHandle();
    HICON icon = static_cast<HICON>(
        LoadImageW(uiMod, MAKEINTRESOURCEW(resId), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
    if (icon == nullptr) {
        const HMODULE exeMod = GetModuleHandleW(nullptr);
        if (exeMod != nullptr && exeMod != uiMod) {
            icon = static_cast<HICON>(
                LoadImageW(exeMod, MAKEINTRESOURCEW(resId), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
        }
    }
    return icon;
}

std::wstring toStdWString(const QString &s)
{
    return s.toStdWString();
}

} // namespace

struct TrayController::Win32State {
    HWND hwnd = nullptr;
    HICON icon = nullptr;
    UINT taskbarCreatedMsg = 0;
    bool iconAdded = false;
    bool hotkeyRegistered = false;
    bool menuOpen = false;
    bool quitting = false;
    ULONGLONG lastMenuCloseTick = 0;
    QString iconStateKey;

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        auto *self = reinterpret_cast<TrayController *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            self = static_cast<TrayController *>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return TRUE;
        }
        if (self == nullptr || self->m_win == nullptr) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        if (msg == WM_CLOSE) {
            if (!self->m_win->quitting) {
                self->m_win->quitting = true;
                QMetaObject::invokeMethod(self, [self] { emit self->quitRequested(); }, Qt::QueuedConnection);
            }
            return 0;
        }
        if (self->m_win->taskbarCreatedMsg != 0 && msg == self->m_win->taskbarCreatedMsg) {
            if (!self->m_win->quitting) {
                self->m_win->iconAdded = false;
                self->updateWin32TrayIcon();
            }
            return 0;
        }
        if (msg == WM_HOTKEY && static_cast<int>(wParam) == kHotkeyToggleAgentBar) {
            if (!self->m_win->quitting && self->m_agentSupported
                && self->m_hostState != QStringLiteral("connected")) {
                QMetaObject::invokeMethod(self, [self] { emit self->toggleAgentBarRequested(); }, Qt::QueuedConnection);
            }
            return 0;
        }
        if (msg == kTrayCallbackMsg) {
            if (self->m_win->quitting) {
                return 0;
            }
            const UINT eventMsg = LOWORD(lParam);
            if (eventMsg == WM_LBUTTONUP || eventMsg == WM_LBUTTONDBLCLK || eventMsg == NIN_SELECT) {
                QMetaObject::invokeMethod(self, [self] { emit self->showWindowRequested(); }, Qt::QueuedConnection);
            } else if (eventMsg == WM_RBUTTONUP || eventMsg == WM_CONTEXTMENU) {
                if (self->m_win->menuOpen) {
                    return 0;
                }
                if (eventMsg == WM_CONTEXTMENU && (GetTickCount64() - self->m_win->lastMenuCloseTick) < 250) {
                    return 0;
                }
                self->showWin32ContextMenu();
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

TrayController::TrayController(QObject *parent)
    : QObject(parent)
{
    createWin32Tray();
    if (auto *app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, [this] { destroyWin32Tray(); });
    }
}

TrayController::~TrayController()
{
    destroyWin32Tray();
}

void TrayController::createWin32Tray()
{
    m_win = new Win32State();
    m_win->taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    const HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Win32State::wndProc;
    wc.hInstance = hinst;
    wc.lpszClassName = kTrayWindowClass;
    RegisterClassExW(&wc); // 已注册时返回 0 同样无妨

    // 使用普通隐藏顶层窗口而非 HWND_MESSAGE，确保能收到 explorer.exe 广播的 TaskbarCreated 消息。
    m_win->hwnd = CreateWindowExW(0, kTrayWindowClass, L"PlayfastTrayWindow", 0, 0, 0, 0, 0, nullptr, nullptr, hinst,
                                  this);
    if (m_win->hwnd == nullptr) {
        delete m_win;
        m_win = nullptr;
        return;
    }

    updateWin32TrayIcon();
    syncWin32AgentHotkey();
    m_available = m_win->iconAdded;
}

void TrayController::syncWin32AgentHotkey()
{
    if (m_win == nullptr || m_win->hwnd == nullptr || m_win->quitting) {
        return;
    }
    const bool shouldRegister = m_agentSupported && (m_hostState != QStringLiteral("connected"));
    if (shouldRegister && !m_win->hotkeyRegistered) {
        if (RegisterHotKey(m_win->hwnd, kHotkeyToggleAgentBar,
                           MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE) != FALSE) {
            m_win->hotkeyRegistered = true;
        }
    } else if (!shouldRegister && m_win->hotkeyRegistered) {
        UnregisterHotKey(m_win->hwnd, kHotkeyToggleAgentBar);
        m_win->hotkeyRegistered = false;
    }
}

void TrayController::destroyWin32Tray()
{
    if (m_win == nullptr) {
        return;
    }
    if (m_win->hotkeyRegistered && m_win->hwnd != nullptr) {
        UnregisterHotKey(m_win->hwnd, kHotkeyToggleAgentBar);
        m_win->hotkeyRegistered = false;
    }
    if (m_win->iconAdded && m_win->hwnd != nullptr) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = m_win->hwnd;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        m_win->iconAdded = false;
    }
    if (m_win->icon != nullptr) {
        DestroyIcon(m_win->icon);
        m_win->icon = nullptr;
    }
    if (m_win->hwnd != nullptr) {
        SetWindowLongPtrW(m_win->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(m_win->hwnd);
        m_win->hwnd = nullptr;
    }
    delete m_win;
    m_win = nullptr;
    m_available = false;
}

void TrayController::updateWin32TrayIcon()
{
    if (m_win == nullptr || m_win->hwnd == nullptr) {
        return;
    }

    const int cx = std::max(16, GetSystemMetrics(SM_CXSMICON));
    const QString key = QStringLiteral("%1_%2").arg(m_relayConnected ? 1 : 0).arg(cx);
    if (m_win->icon == nullptr || m_win->iconStateKey != key) {
        HICON next = loadTrayAppIcon(m_relayConnected);
        if (next != nullptr) {
            if (m_win->icon != nullptr) {
                DestroyIcon(m_win->icon);
            }
            m_win->icon = next;
            m_win->iconStateKey = key;
        }
    }

    QString tip = QStringLiteral("playfast");
    if (m_hostState == QStringLiteral("connected")) {
        tip = tr("playfast · 正在被控 (%1)").arg(m_hostPeer.isEmpty() ? tr("远端") : m_hostPeer);
    } else if (m_hostState == QStringLiteral("ready")) {
        tip = m_serviceManaged ? tr("playfast · 可被控（SYSTEM 服务）") : tr("playfast · 可被控");
    } else if (m_hostState == QStringLiteral("starting")) {
        tip = tr("playfast · 被控端启动中…");
    } else if (m_hostState == QStringLiteral("error")) {
        tip = tr("playfast · 被控端不可用");
    } else {
        tip = tr("playfast · 已暂停被控");
    }
    if (m_relayConnected) {
        tip += QStringLiteral("\n") + tr("中转服务器：已连接");
    } else if (m_serverConfigured || !m_serverAddress.isEmpty()) {
        tip += QStringLiteral("\n") + tr("中转服务器：未连接");
    } else {
        tip += QStringLiteral("\n") + tr("中转服务器：未配置");
    }
    if (!m_primaryAddress.isEmpty()) {
        tip += QStringLiteral("\n") + m_primaryAddress;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = m_win->hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMsg;
    nid.hIcon = m_win->icon;
    const std::wstring wtip = toStdWString(tip);
    wcsncpy_s(nid.szTip, wtip.c_str(), _TRUNCATE);

    if (!m_win->iconAdded) {
        if (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE) {
            m_win->iconAdded = true;
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
        }
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void TrayController::showWin32Balloon(const QString &title, const QString &message)
{
    if (m_win == nullptr || !m_win->iconAdded || m_win->hwnd == nullptr) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = m_win->hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    const std::wstring wtitle = toStdWString(title);
    const std::wstring wmsg = toStdWString(message);
    wcsncpy_s(nid.szInfoTitle, wtitle.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, wmsg.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayController::showWin32ContextMenu()
{
    if (m_win == nullptr || m_win->hwnd == nullptr) {
        return;
    }

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    AppendMenuW(menu, MF_STRING, kCmdShowWindow, toStdWString(tr("打开")).c_str());
    SetMenuDefaultItem(menu, kCmdShowWindow, FALSE);
    if (m_agentSupported) {
        const bool suppressed = (m_hostState == QStringLiteral("connected"));
        const UINT itemFlags = MF_STRING | (suppressed ? MF_GRAYED : (m_agentBarEnabled ? MF_CHECKED : 0));
        const QString itemLabel = suppressed
            ? tr("AI 悬浮条（被远控中已隐藏）")
            : tr("AI 悬浮条 (Ctrl+Alt+Space)");
        AppendMenuW(menu, itemFlags, kCmdToggleAgentBar, toStdWString(itemLabel).c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (m_serviceManaged) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_CHECKED, kCmdEnableService,
                    toStdWString(tr("系统服务已启用（管理员/锁屏控制）")).c_str());
    } else {
        AppendMenuW(menu, MF_STRING, kCmdEnableService,
                    toStdWString(tr("启用系统服务（管理员/锁屏控制）")).c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdQuit, toStdWString(tr("退出")).c_str());

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(m_win->hwnd);
    m_win->menuOpen = true;
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, m_win->hwnd, nullptr));
    PostMessageW(m_win->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (m_win == nullptr) {
        return;
    }
    m_win->menuOpen = false;
    m_win->lastMenuCloseTick = GetTickCount64();

    if (cmd != 0) {
        if (cmd == kCmdQuit) {
            m_win->quitting = true;
        }
        QMetaObject::invokeMethod(this, [this, cmd] { handleCommandId(cmd); }, Qt::QueuedConnection);
    }
}

void TrayController::handleCommandId(unsigned int cmdId)
{
    switch (cmdId) {
    case kCmdShowWindow:
        emit showWindowRequested();
        break;
    case kCmdToggleAgentBar:
        emit toggleAgentBarRequested();
        break;
    case kCmdEnableService:
        emit enableServiceRequested();
        break;
    case kCmdQuit:
        emit quitRequested();
        break;
    default:
        break;
    }
}

#else

TrayController::TrayController(QObject *parent)
    : QObject(parent)
{
}

TrayController::~TrayController() = default;

#endif

void TrayController::setHostState(const QString &state)
{
    if (m_hostState == state) {
        return;
    }
    m_hostState = state;
#if defined(_WIN32)
    updateWin32TrayIcon();
    syncWin32AgentHotkey();
#endif
    emit stateChanged();
}

void TrayController::setHostPeer(const QString &peer)
{
    if (m_hostPeer == peer) {
        return;
    }
    m_hostPeer = peer;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setPrimaryAddress(const QString &address)
{
    if (m_primaryAddress == address) {
        return;
    }
    m_primaryAddress = address;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setServiceManaged(bool managed)
{
    if (m_serviceManaged == managed) {
        return;
    }
    m_serviceManaged = managed;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setRelayConnected(bool connected)
{
    if (m_relayConnected == connected) {
        return;
    }
    m_relayConnected = connected;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setServerAddress(const QString &address)
{
    if (m_serverAddress == address) {
        return;
    }
    m_serverAddress = address;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setServerConfigured(bool configured)
{
    if (m_serverConfigured == configured) {
        return;
    }
    m_serverConfigured = configured;
#if defined(_WIN32)
    updateWin32TrayIcon();
#endif
    emit stateChanged();
}

void TrayController::setAgentSupported(bool supported)
{
    if (m_agentSupported == supported) {
        return;
    }
    m_agentSupported = supported;
#if defined(_WIN32)
    syncWin32AgentHotkey();
#endif
    emit stateChanged();
}

void TrayController::setAgentBarEnabled(bool enabled)
{
    if (m_agentBarEnabled == enabled) {
        return;
    }
    m_agentBarEnabled = enabled;
    emit stateChanged();
}

void TrayController::notifyMinimizedOnce()
{
    if (m_minimizedHintShown || !m_available) {
        return;
    }
    m_minimizedHintShown = true;
#if defined(_WIN32)
    const QString msg = m_serviceManaged
        ? tr("主窗口已隐藏到系统托盘，SYSTEM 服务仍在后台运行。左键点击图标可重新打开。")
        : tr("playfast 已最小化到系统托盘继续在后台提供被控服务。左键点击图标可重新打开，右键可退出。");
    showWin32Balloon(tr("playfast 已在后台运行"), msg);
#endif
}
