// Windows 输入桌面检测与线程桌面跟随工具。
//
// 当被控端以 SYSTEM 权限运行在交互会话（WinSta0）时，锁屏、登录界面（Winlogon）与 UAC 弹窗
// 会切换到独立的安全桌面。调用 sync_thread_to_input_desktop() 可以把当前线程切换到系统最新的
// 输入桌面，使 DXGI Desktop Duplication 与 SendInput 在锁屏/UAC 桌面下持续工作。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "playfast/core.h"

#include <cstdint>
#include <functional>
#include <string>

namespace pf::win {

// 将当前线程的桌面同步到系统当前活动输入桌面。
//   - 若当前线程已在活动输入桌面，返回 false（无变化）。
//   - 若成功切换到新桌面，返回 true，并在 out_desktop_name（若非空）写入新桌面名（例如 "Default" / "Winlogon"）。
//   - 权限不足（普通用户尝试切换至 Winlogon 安全桌面）时静默返回 false，不破坏当前桌面。
bool sync_thread_to_input_desktop(std::string *out_desktop_name = nullptr);

// 获取当前输入桌面的名称（失败返回空串）。
std::string current_input_desktop_name();

// 获取调用线程当前所处桌面的名称（失败返回空串）。
std::string current_thread_desktop_name();

// 判断给定窗口是否为 Windows 桌面或任务栏宿主窗口（Progman / WorkerW / Shell_TrayWnd / Shell_SecondaryTrayWnd）。
bool is_shell_desktop_window(HWND hwnd);

// 将当前调用线程设为 Per-Monitor V2 DPI 感知，确保 DXGI 输出坐标、虚拟桌面边界、光标查询与 SendInput 严格处于同一物理像素坐标系。
void ensure_thread_per_monitor_dpi_aware();

// 查询当前虚拟桌面的实时物理像素边界矩形（优先汇总所有活动显示器的物理矩形，规避运行期改 DPI/热插拔后 GetSystemMetrics 的系统 DPI 缓存偏差）。
RECT query_virtual_desktop_rect();

// 返回当前进程的完整性级别 RID（例如 SECURITY_MANDATORY_MEDIUM_RID / HIGH_RID / SYSTEM_RID）。
uint32_t current_process_integrity_rid();

// 判断给定窗口所属进程的完整性级别是否高于当前进程且当前进程无 UIAccess 跨权注入能力。
bool is_window_elevated_above_self(HWND hwnd);

// 判断当前活动输入桌面或当前前台窗口是否因 Windows UIPI / 安全桌面隔离而无法由本进程调用 SendInput 注入输入。
bool is_foreground_uipi_blocked();

// 远程会话连入或桌面暂不可访问时唤醒息屏显示器，并在无密码保护的屏保桌面（Screen-saver）下自动退出屏保。
void wake_display_for_remote_session();

// 查询当前交互会话是否处于真正的 Windows 锁屏态（WTS_SESSIONSTATE_LOCK，严格区分于 UAC 提权弹窗与普通桌面）。
bool is_current_session_locked();

// 通过系统 sas.dll 发送 Ctrl+Alt+Del（SAS），仅 SYSTEM 服务权限下生效。
bool send_sas_to_session();

struct LockScreenUnlockOutcome {
    pf_unlock_status status = PF_UNLOCK_STATUS_FAILED;
    std::string detail;
};

// 在独立锁屏上下文中执行一次性安全解锁：
//   - 二次校验当前确为锁屏态，否则立即拒绝并擦除 secret_utf8；
//   - 使用 SendInput(KEYEVENTF_UNICODE) 注入字符（免疫 CapsLock / 输入法 / 键盘布局，不污染剪贴板）；
//   - 无论成功或失败，返回前必将 secret_utf8 与临时 UTF-16 缓冲清零。
LockScreenUnlockOutcome perform_lock_screen_unlock(pf_unlock_kind kind, std::string &secret_utf8, bool send_sas,
                                                   const std::function<bool()> &should_cancel = {});

// 远程会话活跃期在持久线程（如采集线程）保持显示器常亮并阻止系统进入息屏或屏保；析构或 release() 时恢复默认策略。
class DisplayAwakeGuard {
public:
    DisplayAwakeGuard() = default;
    ~DisplayAwakeGuard() { release(); }
    DisplayAwakeGuard(const DisplayAwakeGuard &) = delete;
    DisplayAwakeGuard &operator=(const DisplayAwakeGuard &) = delete;

    void acquire()
    {
        if (!active_) {
            SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            active_ = true;
        }
    }

    void release()
    {
        if (active_) {
            SetThreadExecutionState(ES_CONTINUOUS);
            active_ = false;
        }
    }

private:
    bool active_ = false;
};

} // namespace pf::win
