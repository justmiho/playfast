// 安装程序（playfast_installer）运行态检测与关闭提示端到端测试：
//   1. 验证无边框窗口尺寸与输入框布局（--verify-window）。
//   2. 目标进程正在运行时点击“安装” -> 弹出“检测到 playfast 正在运行”提示 -> 点击“否”：
//      安装程序立即退出，目标进程保持运行，不执行解压安装。
//   3. 目标进程正在运行时点击“安装” -> 弹出提示 -> 点击“是”：
//      目标进程被关闭退出，安装程序继续解压直至安装完成。
//   4. 目标进程未运行时点击“安装”：
//      不弹出提示，直接完成解压安装。

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

std::wstring current_exe_path()
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return {};
    }
    return buf;
}

std::wstring quote_arg(const std::wstring &arg)
{
    std::wstring out = L"\"";
    out += arg;
    if (!out.empty() && out.back() == L'\\') {
        out.push_back(L'\\');
    }
    out.push_back(L'"');
    return out;
}

bool write_text_file(const fs::path &p, const char *content)
{
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(content, static_cast<std::streamsize>(std::strlen(content)));
    out.close();
    return static_cast<bool>(out);
}

int run_process_wait(const fs::path &exe, const std::wstring &args, DWORD timeout_ms = 30000)
{
    std::wstring cmd = quote_arg(exe.wstring());
    if (!args.empty()) {
        cmd += L" ";
        cmd += args;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "CreateProcessW failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        return -1;
    }
    CloseHandle(pi.hThread);
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, timeout_ms);
    if (wait_rc != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 99);
        CloseHandle(pi.hProcess);
        std::fprintf(stderr, "Process timed out\n");
        return -2;
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exit_code);
}

void enable_impersonate_privilege()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        return;
    }
    LUID luid{};
    if (LookupPrivilegeValueW(nullptr, SE_IMPERSONATE_NAME, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    }
    CloseHandle(tok);
}

int run_process_with_token_wait(HANDLE tok, const fs::path &exe, const std::wstring &args, DWORD timeout_ms = 15000)
{
    std::wstring cmd = quote_arg(exe.wstring());
    if (!args.empty()) {
        cmd += L" ";
        cmd += args;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessWithTokenW(
            tok, 0, exe.c_str(), cmd.data(), CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "CreateProcessWithTokenW failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        return -1;
    }
    CloseHandle(pi.hThread);
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, timeout_ms);
    if (wait_rc != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 99);
        CloseHandle(pi.hProcess);
        std::fprintf(stderr, "Token process timed out\n");
        return -2;
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exit_code);
}

int run_verify_elevation_with_integrity(HANDLE self_tok, const fs::path &installer_stub, const wchar_t *sid_str)
{
    HANDLE dup_tok = nullptr;
    if (!DuplicateTokenEx(self_tok, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &dup_tok)) {
        std::fprintf(stderr, "DuplicateTokenEx failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        return -1;
    }
    PSID il_sid = nullptr;
    if (!ConvertStringSidToSidW(sid_str, &il_sid)) {
        CloseHandle(dup_tok);
        std::fprintf(stderr, "ConvertStringSidToSidW failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        return -1;
    }
    TOKEN_MANDATORY_LABEL tml{};
    tml.Label.Sid = il_sid;
    tml.Label.Attributes = SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED;
    const DWORD len = static_cast<DWORD>(sizeof(tml) + GetLengthSid(il_sid));
    const BOOL set_ok = SetTokenInformation(dup_tok, TokenIntegrityLevel, &tml, len);
    const DWORD set_err = set_ok ? ERROR_SUCCESS : GetLastError();
    LocalFree(il_sid);
    if (!set_ok) {
        CloseHandle(dup_tok);
        std::fprintf(stderr, "SetTokenInformation(TokenIntegrityLevel) failed: %lu\n", static_cast<unsigned long>(set_err));
        return -1;
    }
    const int rc = run_process_with_token_wait(dup_tok, installer_stub, L"--verify-elevation");
    CloseHandle(dup_tok);
    return rc;
}

struct FindWndCtx {
    DWORD pid = 0;
    HWND hwnd = nullptr;
};

BOOL CALLBACK enum_installer_wnd_proc(HWND hwnd, LPARAM lp)
{
    auto *ctx = reinterpret_cast<FindWndCtx *>(lp);
    DWORD wnd_pid = 0;
    GetWindowThreadProcessId(hwnd, &wnd_pid);
    if (wnd_pid != ctx->pid) {
        return TRUE;
    }
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0
        && std::wcscmp(cls, L"PlayfastNativeInstallerWnd") == 0) {
        ctx->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

HWND wait_for_installer_window(DWORD pid)
{
    for (int i = 0; i < 100; ++i) {
        FindWndCtx ctx{pid, nullptr};
        EnumWindows(&enum_installer_wnd_proc, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.hwnd != nullptr) {
            return ctx.hwnd;
        }
        Sleep(30);
    }
    return nullptr;
}

void send_dip_click(HWND hwnd, float dip_x, float dip_y)
{
    UINT dpi = GetDpiForWindow(hwnd);
    if (dpi == 0) {
        dpi = 96;
    }
    const int px_x = static_cast<int>(std::lround(dip_x * static_cast<float>(dpi) / 96.0f));
    const int px_y = static_cast<int>(std::lround(dip_y * static_cast<float>(dpi) / 96.0f));
    const LPARAM lparam = MAKELPARAM(px_x, px_y);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, lparam);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, lparam);
}

// 模拟正在运行的客户端进程（创建一个隐藏顶层窗口响应 WM_CLOSE 优雅退出）
int run_dummy_watch_target()
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg == WM_CLOSE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (msg == WM_DESTROY) {
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PfDummyRunningTargetWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"PfDummyRunningTarget", 0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    if (hwnd == nullptr) {
        return 1;
    }
    SetTimer(hwnd, 1, 30000, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_TIMER) {
            DestroyWindow(hwnd);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (std::wcscmp(argv[i], L"--dummy-running-target") == 0) {
            return run_dummy_watch_target();
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const fs::path self_exe(current_exe_path());
    const fs::path bin_dir = self_exe.parent_path();
    const fs::path installer_stub = bin_dir / L"playfast_installer.exe";
    const fs::path packer_exe = bin_dir / L"playfast_packer.exe";

    std::error_code ec;
    if (!fs::is_regular_file(installer_stub, ec) || !fs::is_regular_file(packer_exe, ec)) {
        std::fprintf(stderr, "playfast_installer.exe or playfast_packer.exe not found in %s\n",
                     bin_dir.string().c_str());
        return 1;
    }

    // 1. 验证无边框窗口尺寸
    if (run_process_wait(installer_stub, L"--verify-window") != 0) {
        std::fprintf(stderr, "playfast_installer --verify-window failed\n");
        return 2;
    }

    wchar_t temp_buf[MAX_PATH + 1]{};
    if (GetTempPathW(MAX_PATH, temp_buf) == 0) {
        return 3;
    }
    const fs::path sb_root = fs::path(temp_buf)
        / (L"pf_inst_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
    fs::remove_all(sb_root, ec);
    fs::create_directories(sb_root, ec);

    struct CleanupGuard {
        fs::path dir;
        HANDLE proc = nullptr;
        ~CleanupGuard()
        {
            if (proc != nullptr) {
                TerminateProcess(proc, 0);
                WaitForSingleObject(proc, 2000);
                CloseHandle(proc);
            }
            std::error_code ignore;
            fs::remove_all(dir, ignore);
        }
    } guard{sb_root, nullptr};

    // 构建一个迷你自解压安装包供端到端 GUI 测试
    const fs::path stage_dir = sb_root / L"stage";
    const fs::path mini_setup = sb_root / L"mini_playfast_setup.exe";
    if (!write_text_file(stage_dir / L"playfast.exe", "dummy-playfast-binary")
        || !write_text_file(stage_dir / L"readme.txt", "hello-playfast")) {
        return 4;
    }
    const std::wstring pack_args = L"--stub " + quote_arg(installer_stub.wstring()) + L" --input-dir "
        + quote_arg(stage_dir.wstring()) + L" --output " + quote_arg(mini_setup.wstring());
    if (run_process_wait(packer_exe, pack_args) != 0 || !fs::is_regular_file(mini_setup, ec)) {
        std::fprintf(stderr, "Failed to build mini setup exe\n");
        return 5;
    }

    // 复制自身为独立的被监测运行进程名，避免干扰开发者本机可能正在运行的真实 playfast.exe
    const std::wstring dummy_proc_name =
        L"pf_dummy_running_" + std::to_wstring(GetCurrentProcessId()) + L".exe";
    const fs::path dummy_proc_exe = sb_root / dummy_proc_name;
    if (!CopyFileW(self_exe.c_str(), dummy_proc_exe.c_str(), FALSE)) {
        return 6;
    }

    std::wstring dummy_cmd = quote_arg(dummy_proc_exe.wstring()) + L" --dummy-running-target";
    STARTUPINFOW dummy_si{};
    dummy_si.cb = sizeof(dummy_si);
    dummy_si.dwFlags = STARTF_USESHOWWINDOW;
    dummy_si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION dummy_pi{};
    if (!CreateProcessW(
            dummy_proc_exe.c_str(), dummy_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &dummy_si, &dummy_pi)) {
        return 7;
    }
    CloseHandle(dummy_pi.hThread);
    guard.proc = dummy_pi.hProcess;
    Sleep(120); // 确保被监测进程窗口已创建

    // -----------------------------------------------------------------------
    // 2. 目标进程正在运行 -> 点击“安装” -> 弹出确认提示 -> 点击“否”：退出安装程序且不关闭目标进程
    // -----------------------------------------------------------------------
    const fs::path dst_no = sb_root / L"install_no" / L"playfast";
    {
        std::wstring cmd = quote_arg(mini_setup.wstring()) + L" --no-registry --no-shortcuts --dir "
            + quote_arg(dst_no.wstring()) + L" --watch-process-name " + quote_arg(dummy_proc_name);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(mini_setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            return 8;
        }
        CloseHandle(pi.hThread);

        HWND hwnd = wait_for_installer_window(pi.dwProcessId);
        if (hwnd == nullptr) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            return 9;
        }

        SendMessageW(hwnd, WM_PAINT, 0, 0);
        // 点击“安装”按钮（150..350 x 166..214 DIP，中心 250, 190）
        send_dip_click(hwnd, 250.0f, 190.0f);
        SendMessageW(hwnd, WM_PAINT, 0, 0);

        // 此时应停留在提示弹窗而未解压目录
        Sleep(100);
        if (fs::exists(dst_no / L"playfast.exe", ec)) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            std::fprintf(stderr, "Installer extracted files without waiting for close confirmation!\n");
            return 10;
        }

        // 点击提示框“否”按钮（258..370 x 193..233 DIP，中心 314, 213）
        send_dip_click(hwnd, 314.0f, 213.0f);

        if (WaitForSingleObject(pi.hProcess, 5000) != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            std::fprintf(stderr, "Installer did not exit after clicking No\n");
            return 11;
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        if (code != 0) {
            std::fprintf(stderr, "Installer exited with non-zero code %lu after clicking No\n",
                         static_cast<unsigned long>(code));
            return 12;
        }

        DWORD dummy_code = 0;
        if (!GetExitCodeProcess(dummy_pi.hProcess, &dummy_code) || dummy_code != STILL_ACTIVE) {
            std::fprintf(stderr, "Target running process exited even though user clicked No!\n");
            return 13;
        }
        if (fs::exists(dst_no / L"playfast.exe", ec)) {
            std::fprintf(stderr, "Files were installed even though user clicked No!\n");
            return 14;
        }
    }

    // -----------------------------------------------------------------------
    // 3. 目标进程仍在运行 -> 点击“安装” -> 弹出确认提示 -> 点击“是”：关闭目标进程并完成安装
    // -----------------------------------------------------------------------
    const fs::path dst_yes = sb_root / L"install_yes" / L"playfast";
    {
        std::wstring cmd = quote_arg(mini_setup.wstring()) + L" --no-registry --no-shortcuts --dir "
            + quote_arg(dst_yes.wstring()) + L" --watch-process-name " + quote_arg(dummy_proc_name);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(mini_setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            return 15;
        }
        CloseHandle(pi.hThread);

        HWND hwnd = wait_for_installer_window(pi.dwProcessId);
        if (hwnd == nullptr) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            return 16;
        }

        // 点击“安装”按钮 -> 触发确认弹窗
        send_dip_click(hwnd, 250.0f, 190.0f);
        SendMessageW(hwnd, WM_PAINT, 0, 0);

        // 点击提示框“是”按钮（130..242 x 193..233 DIP，中心 186, 213）
        send_dip_click(hwnd, 186.0f, 213.0f);

        // 目标进程应当被退出
        if (WaitForSingleObject(dummy_pi.hProcess, 5000) != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            std::fprintf(stderr, "Target running process was NOT closed after clicking Yes!\n");
            return 17;
        }
        CloseHandle(dummy_pi.hProcess);
        guard.proc = nullptr;

        // 等待安装完成并按回车点击“完成”退出
        bool finished_exit = false;
        for (int i = 0; i < 150; ++i) {
            if (WaitForSingleObject(pi.hProcess, 80) == WAIT_OBJECT_0) {
                finished_exit = true;
                break;
            }
            if (IsWindow(hwnd)) {
                PostMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
            }
        }
        if (!finished_exit) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            std::fprintf(stderr, "Installer did not finish installation after clicking Yes\n");
            return 18;
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);

        if (code != 0 || !fs::is_regular_file(dst_yes / L"playfast.exe", ec)
            || !fs::is_regular_file(dst_yes / L".playfast_manifest", ec)) {
            std::fprintf(stderr, "Files were not installed properly after clicking Yes\n");
            return 19;
        }
    }

    // -----------------------------------------------------------------------
    // 4. 目标进程未运行 -> 点击“安装”：无需弹窗直接完成安装
    // -----------------------------------------------------------------------
    const fs::path dst_direct = sb_root / L"install_direct" / L"playfast";
    {
        std::wstring cmd = quote_arg(mini_setup.wstring()) + L" --no-registry --no-shortcuts --dir "
            + quote_arg(dst_direct.wstring()) + L" --watch-process-name " + quote_arg(dummy_proc_name);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(mini_setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            return 20;
        }
        CloseHandle(pi.hThread);

        HWND hwnd = wait_for_installer_window(pi.dwProcessId);
        if (hwnd == nullptr) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            return 21;
        }

        // 仅点击一次“安装”（不点“是”），应直接走完进度条到达 Finished
        send_dip_click(hwnd, 250.0f, 190.0f);

        bool finished_exit = false;
        for (int i = 0; i < 150; ++i) {
            if (WaitForSingleObject(pi.hProcess, 80) == WAIT_OBJECT_0) {
                finished_exit = true;
                break;
            }
            // 用空格不影响，等待进入 Finished 后点击主按钮(250,190)关闭；
            // 注意不要在 Ready 阶段重复发 Enter，等 250ms 进入 Installing/Finished 后再发完成指令
            if (i >= 4 && IsWindow(hwnd)) {
                send_dip_click(hwnd, 250.0f, 190.0f);
            }
        }
        if (!finished_exit) {
            TerminateProcess(pi.hProcess, 99);
            CloseHandle(pi.hProcess);
            std::fprintf(stderr, "Direct install (when not running) timed out\n");
            return 22;
        }
        CloseHandle(pi.hProcess);

        if (!fs::is_regular_file(dst_direct / L"playfast.exe", ec)) {
            std::fprintf(stderr, "Direct install failed to extract playfast.exe\n");
            return 23;
        }
    }

    // -----------------------------------------------------------------------
    // 5. 静默覆盖升级测试（--silent --update --cleanup-dir）：
    //    - 清理旧版本 .playfast_manifest 中已被新版废弃移除的文件与空子目录；
    //    - 100% 保留用户个人配置文件与 packages/ 数据包；
    //    - 升级程序退出后自动把临时更新目录（含临时 setup.exe 自身）彻底删干净。
    // -----------------------------------------------------------------------
    {
        const fs::path stage_v1 = sb_root / L"stage_v1";
        const fs::path setup_v1 = sb_root / L"setup_v1.exe";
        if (!write_text_file(stage_v1 / L"playfast.exe", "playfast-v1")
            || !write_text_file(stage_v1 / L"obsolete_v1.dll", "legacy-dll")
            || !write_text_file(stage_v1 / L"legacy_qml" / L"OldView.qml", "Item {}")) {
            return 24;
        }
        const std::wstring pack_v1 = L"--stub " + quote_arg(installer_stub.wstring()) + L" --input-dir "
            + quote_arg(stage_v1.wstring()) + L" --output " + quote_arg(setup_v1.wstring());
        if (run_process_wait(packer_exe, pack_v1) != 0) {
            std::fprintf(stderr, "Failed to pack setup_v1\n");
            return 25;
        }

        const fs::path dst_upd = sb_root / L"install_upgrade" / L"playfast";
        const std::wstring install_v1_args = L"--silent --no-registry --no-shortcuts --dir "
            + quote_arg(dst_upd.wstring()) + L" --watch-process-name " + quote_arg(dummy_proc_name);
        if (run_process_wait(setup_v1, install_v1_args) != 0) {
            std::fprintf(stderr, "Silent install v1 failed\n");
            return 26;
        }

        // 模拟用户私放配置与按需下载的 AI 数据包（升级严禁误删）
        if (!write_text_file(dst_upd / L"user_custom.ini", "keep=1")
            || !write_text_file(dst_upd / L"packages" / L"ai-core" / L"keep.bin", "ai-data")) {
            return 27;
        }

        // 构建 v2 安装包（移除 obsolete_v1.dll 与 legacy_qml/OldView.qml，新增 new_v2.dll）
        const fs::path stage_v2 = sb_root / L"stage_v2";
        const fs::path temp_upd_staging = sb_root / L"playfast_update_stage_test";
        fs::create_directories(temp_upd_staging, ec);
        const fs::path staged_setup_v2 = temp_upd_staging / L"playfast-v2-setup.exe";
        if (!write_text_file(stage_v2 / L"playfast.exe", "playfast-v2-upgraded")
            || !write_text_file(stage_v2 / L"new_v2.dll", "new-v2-module")
            || !write_text_file(temp_upd_staging / L"extra_temp.tmp", "temp-junk")) {
            return 28;
        }
        const std::wstring pack_v2 = L"--stub " + quote_arg(installer_stub.wstring()) + L" --input-dir "
            + quote_arg(stage_v2.wstring()) + L" --output " + quote_arg(staged_setup_v2.wstring());
        if (run_process_wait(packer_exe, pack_v2) != 0) {
            std::fprintf(stderr, "Failed to pack setup_v2\n");
            return 29;
        }

        const std::wstring upgrade_args = L"--silent --update --no-registry --no-shortcuts --dir "
            + quote_arg(dst_upd.wstring()) + L" --cleanup-dir " + quote_arg(temp_upd_staging.wstring())
            + L" --watch-process-name " + quote_arg(dummy_proc_name);
        if (run_process_wait(staged_setup_v2, upgrade_args) != 0) {
            std::fprintf(stderr, "Silent upgrade to v2 failed\n");
            return 30;
        }

        // 验证新文件生效、旧版废弃文件与空子目录彻底清理、用户配置与 packages/ 完整保留
        if (!fs::is_regular_file(dst_upd / L"new_v2.dll", ec)
            || fs::exists(dst_upd / L"obsolete_v1.dll", ec)
            || fs::exists(dst_upd / L"legacy_qml" / L"OldView.qml", ec)
            || fs::exists(dst_upd / L"legacy_qml", ec)) {
            std::fprintf(stderr, "Silent upgrade did not prune obsolete v1 files/dirs cleanly\n");
            return 31;
        }
        if (!fs::is_regular_file(dst_upd / L"user_custom.ini", ec)
            || !fs::is_regular_file(dst_upd / L"packages" / L"ai-core" / L"keep.bin", ec)) {
            std::fprintf(stderr, "Silent upgrade unexpectedly touched user files or packages/\n");
            return 32;
        }

        // 等待后台自删除命令清理完临时更新目录（含 staged_setup_v2 自身）
        bool staging_deleted = false;
        for (int i = 0; i < 40; ++i) {
            if (!fs::exists(temp_upd_staging, ec)) {
                staging_deleted = true;
                break;
            }
            Sleep(150);
        }
        if (!staging_deleted) {
            std::fprintf(stderr, "Temporary update staging directory was not cleaned up after silent upgrade\n");
            return 33;
        }
    }

    // -----------------------------------------------------------------------
    // 6. 提权判定回归测试：覆盖 Edge 下载直开（TokenIsElevated=1 + Low-IL）、
    //    Medium-IL 与禁用 BUILTIN\Administrators 组的受限令牌场景
    // -----------------------------------------------------------------------
    {
        const int self_elev = run_process_wait(installer_stub, L"--verify-elevation");
        if (self_elev == 10) {
            // 普通非管理员运行环境：直接确认未误判为已提权
        } else if (self_elev == 0) {
            enable_impersonate_privilege();
            HANDLE self_tok = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(),
                                  TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID
                                      | TOKEN_ASSIGN_PRIMARY,
                                  &self_tok)) {
                std::fprintf(stderr, "OpenProcessToken failed: %lu\n", static_cast<unsigned long>(GetLastError()));
                return 34;
            }
            const int low_rc = run_verify_elevation_with_integrity(self_tok, installer_stub, L"S-1-16-4096");
            if (low_rc != 10) {
                CloseHandle(self_tok);
                std::fprintf(stderr, "Low-IL token (Edge download scenario) misclassified as elevated (rc=%d)\n",
                             low_rc);
                return 35;
            }
            const int med_rc = run_verify_elevation_with_integrity(self_tok, installer_stub, L"S-1-16-8192");
            if (med_rc != 10) {
                CloseHandle(self_tok);
                std::fprintf(stderr, "Medium-IL token misclassified as elevated (rc=%d)\n", med_rc);
                return 36;
            }

            SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
            PSID admin_sid = nullptr;
            if (!AllocateAndInitializeSid(&nt_authority,
                                          2,
                                          SECURITY_BUILTIN_DOMAIN_RID,
                                          DOMAIN_ALIAS_RID_ADMINS,
                                          0,
                                          0,
                                          0,
                                          0,
                                          0,
                                          0,
                                          &admin_sid)) {
                CloseHandle(self_tok);
                std::fprintf(stderr, "AllocateAndInitializeSid failed: %lu\n", static_cast<unsigned long>(GetLastError()));
                return 37;
            }
            SID_AND_ATTRIBUTES admin_deny{};
            admin_deny.Sid = admin_sid;
            admin_deny.Attributes = 0;
            HANDLE restricted_tok = nullptr;
            const BOOL r_ok =
                CreateRestrictedToken(self_tok, DISABLE_MAX_PRIVILEGE, 1, &admin_deny, 0, nullptr, 0, nullptr, &restricted_tok);
            const DWORD r_err = r_ok ? ERROR_SUCCESS : GetLastError();
            FreeSid(admin_sid);
            CloseHandle(self_tok);
            if (!r_ok) {
                std::fprintf(stderr, "CreateRestrictedToken failed: %lu\n", static_cast<unsigned long>(r_err));
                return 38;
            }
            const int restr_rc = run_process_with_token_wait(restricted_tok, installer_stub, L"--verify-elevation");
            CloseHandle(restricted_tok);
            if (restr_rc != 10) {
                std::fprintf(stderr, "Restricted token (Admins deny-only) misclassified as elevated (rc=%d)\n",
                             restr_rc);
                return 39;
            }
        } else {
            std::fprintf(stderr, "Unexpected --verify-elevation exit code: %d\n", self_elev);
            return 40;
        }
    }

    std::printf("installer_test passed.\n");
    return 0;
}
