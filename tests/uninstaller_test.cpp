// 卸载程序（playfast_uninstaller）端到端测试：
//   1. 验证无边框窗口尺寸与“卸载”按钮、“删除用户文件”勾选框、“安装位置”路径框无重叠（--verify-window）。
//   2. 验证默认（未勾选“删除用户文件”）静默与 GUI 卸载：清理清单内程序文件与自身克隆，保留用户数据与自建文件。
//   3. 验证勾选“删除用户文件”（GUI 鼠标点击勾选框 + 静默 --delete-user-files）：清理程序文件及用户身份/证书/缓存（含只读文件）。

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

std::wstring current_exe_dir()
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return {};
    }
    return fs::path(buf).parent_path().wstring();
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

bool write_text_file(const fs::path &p, const char *content, bool make_readonly = false)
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
    if (!out) {
        return false;
    }
    if (make_readonly) {
        const DWORD attrs = GetFileAttributesW(p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            SetFileAttributesW(p.c_str(), attrs | FILE_ATTRIBUTE_READONLY);
        }
    }
    return true;
}

void cleanup_tree_force(const fs::path &root)
{
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        return;
    }
    for (const fs::directory_entry &de : fs::recursive_directory_iterator(root, ec)) {
        const DWORD attrs = GetFileAttributesW(de.path().c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(de.path().c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
    }
    fs::remove_all(root, ec);
}

int run_process_wait(const fs::path &exe, const std::wstring &args, DWORD timeout_ms = 20000)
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

struct FindWndCtx {
    DWORD pid = 0;
    HWND hwnd = nullptr;
};

BOOL CALLBACK enum_uninstaller_wnd_proc(HWND hwnd, LPARAM lp)
{
    auto *ctx = reinterpret_cast<FindWndCtx *>(lp);
    DWORD wnd_pid = 0;
    GetWindowThreadProcessId(hwnd, &wnd_pid);
    if (wnd_pid != ctx->pid) {
        return TRUE;
    }
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0
        && std::wcscmp(cls, L"PlayfastNativeUninstallerWnd") == 0) {
        ctx->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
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

struct SandboxLayout {
    fs::path root;
    fs::path install_dir;
    fs::path local_user_dir;
    fs::path service_data_dir;
    fs::path desktop_dir;
    fs::path programs_dir;
};

bool create_test_shortcut(const fs::path &lnk_path, const fs::path &target_exe, const fs::path &working_dir)
{
    using Microsoft::WRL::ComPtr;
    std::error_code ec;
    if (lnk_path.has_parent_path()) {
        fs::create_directories(lnk_path.parent_path(), ec);
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return false;
    }
    link->SetPath(target_exe.c_str());
    link->SetWorkingDirectory(working_dir.c_str());
    link->SetDescription(L"playfast 远程桌面");
    ComPtr<IPersistFile> persist;
    if (FAILED(link.As(&persist))) {
        return false;
    }
    return SUCCEEDED(persist->Save(lnk_path.c_str(), TRUE));
}

bool prepare_fake_installation(const fs::path &uninstaller_src, const wchar_t *tag, SandboxLayout &out)
{
    wchar_t temp_buf[MAX_PATH + 1]{};
    if (GetTempPathW(MAX_PATH, temp_buf) == 0) {
        return false;
    }
    out.root = fs::path(temp_buf)
        / (std::wstring(L"pf_uninst_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()) + L"_"
           + std::to_wstring(GetTickCount64()));
    cleanup_tree_force(out.root);

    out.install_dir = out.root / L"Programs" / L"playfast";
    out.local_user_dir = out.root / L"LocalAppData" / L"playfast";
    out.service_data_dir = out.root / L"ProgramData" / L"playfast";
    out.desktop_dir = out.root / L"Desktop";
    out.programs_dir = out.root / L"StartMenuPrograms";

    std::error_code ec;
    fs::create_directories(out.install_dir / L"sub", ec);
    if (ec) {
        return false;
    }

    if (!CopyFileW(uninstaller_src.c_str(), (out.install_dir / L"uninstall.exe").c_str(), FALSE)) {
        return false;
    }
    if (!write_text_file(out.install_dir / L"playfast.exe", "stub-exe")
        || !write_text_file(out.install_dir / L"sub" / L"module.dll", "stub-dll")
        || !write_text_file(out.install_dir / L".playfast_manifest", "playfast.exe\nsub/module.dll\n")
        || !write_text_file(out.install_dir / L"user_custom.txt", "user-note-in-install-dir")) {
        return false;
    }

    if (!create_test_shortcut(out.desktop_dir / L"playfast.lnk", out.install_dir / L"playfast.exe", out.install_dir)
        || !create_test_shortcut(out.programs_dir / L"playfast.lnk", out.install_dir / L"playfast.exe", out.install_dir)) {
        return false;
    }

    if (!write_text_file(out.local_user_dir / L"identity.conf", "version=1\ndevice_id=123456789\naccess_code=ABCD2345\n")
        || !write_text_file(out.local_user_dir / L"host_key.pem", "PRIVATE-KEY", /*make_readonly=*/true)
        || !write_text_file(out.local_user_dir / L"cache" / L"qmlcache" / L"main.qmlc", "cached-qml")
        || !write_text_file(out.service_data_dir / L"service.conf", "enabled=1\n")
        || !write_text_file(out.service_data_dir / L"service.log", "log-entry\n")) {
        return false;
    }
    return true;
}

bool test_gui_uninstall_flow(const fs::path &uninstaller_src, bool check_delete_user_files)
{
    SandboxLayout sb{};
    if (!prepare_fake_installation(uninstaller_src, check_delete_user_files ? L"gui_del" : L"gui_keep", sb)) {
        std::fprintf(stderr, "prepare_fake_installation failed\n");
        return false;
    }

    std::wstring cmd = quote_arg(uninstaller_src.wstring())
        + L" --no-registry --uninstall-target " + quote_arg(sb.install_dir.wstring())
        + L" --user-data-dir " + quote_arg(sb.local_user_dir.wstring())
        + L" --user-data-dir " + quote_arg(sb.service_data_dir.wstring())
        + L" --shortcut-dir " + quote_arg(sb.desktop_dir.wstring())
        + L" --shortcut-dir " + quote_arg(sb.programs_dir.wstring());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(uninstaller_src.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "Failed to start GUI uninstaller: %lu\n", static_cast<unsigned long>(GetLastError()));
        cleanup_tree_force(sb.root);
        return false;
    }
    CloseHandle(pi.hThread);

    HWND hwnd = nullptr;
    for (int i = 0; i < 100 && hwnd == nullptr; ++i) {
        FindWndCtx ctx{pi.dwProcessId, nullptr};
        EnumWindows(&enum_uninstaller_wnd_proc, reinterpret_cast<LPARAM>(&ctx));
        hwnd = ctx.hwnd;
        if (hwnd == nullptr) {
            Sleep(30);
        }
    }
    if (hwnd == nullptr) {
        TerminateProcess(pi.hProcess, 98);
        CloseHandle(pi.hProcess);
        cleanup_tree_force(sb.root);
        std::fprintf(stderr, "Failed to locate PlayfastNativeUninstallerWnd\n");
        return false;
    }

    // 触发初始未勾选态渲染
    SendMessageW(hwnd, WM_PAINT, 0, 0);

    if (check_delete_user_files) {
        // 点击正中央“删除用户文件”勾选框（center_x = 250 DIP, center_y = 225 DIP）并渲染勾选态
        send_dip_click(hwnd, 250.0f, 225.0f);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
    } else {
        // 验证空格键可切换再切换回未勾选态
        SendMessageW(hwnd, WM_KEYDOWN, VK_SPACE, 0);
        SendMessageW(hwnd, WM_KEYDOWN, VK_SPACE, 0);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
    }

    // 点击“卸载”主按钮（Confirm 态按钮位于 150..350 x 154..202 DIP，中心为 250, 178）
    send_dip_click(hwnd, 250.0f, 178.0f);

    // 等待后台卸载与进度动画走完至 Finished 状态，然后发送回车关闭“完成”界面
    bool exited = false;
    for (int i = 0; i < 150; ++i) {
        if (WaitForSingleObject(pi.hProcess, 80) == WAIT_OBJECT_0) {
            exited = true;
            break;
        }
        if (IsWindow(hwnd)) {
            PostMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
        }
    }

    if (!exited) {
        TerminateProcess(pi.hProcess, 97);
        CloseHandle(pi.hProcess);
        cleanup_tree_force(sb.root);
        std::fprintf(stderr, "GUI uninstaller did not finish in time\n");
        return false;
    }

    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);

    std::error_code ec;
    const bool manifest_files_removed = !fs::exists(sb.install_dir / L"playfast.exe", ec)
        && !fs::exists(sb.install_dir / L"sub" / L"module.dll", ec)
        && !fs::exists(sb.install_dir / L"uninstall.exe", ec)
        && !fs::exists(sb.install_dir / L".playfast_manifest", ec);

    const bool shortcuts_removed = !fs::exists(sb.desktop_dir / L"playfast.lnk", ec)
        && !fs::exists(sb.programs_dir / L"playfast.lnk", ec);
    if (!shortcuts_removed) {
        std::fprintf(stderr, "Desktop or Start Menu shortcut was NOT deleted during GUI uninstall\n");
    }

    bool ok = (exit_code == 0) && manifest_files_removed && shortcuts_removed;
    if (check_delete_user_files) {
        if (fs::exists(sb.local_user_dir, ec) || fs::exists(sb.service_data_dir, ec)
            || fs::exists(sb.install_dir, ec)) {
            std::fprintf(stderr, "Expected user files and playfast install dir to be deleted when checked\n");
            ok = false;
        }
    } else {
        if (!fs::is_regular_file(sb.local_user_dir / L"identity.conf", ec)
            || !fs::is_regular_file(sb.local_user_dir / L"host_key.pem", ec)
            || !fs::is_regular_file(sb.service_data_dir / L"service.conf", ec)
            || !fs::is_regular_file(sb.install_dir / L"user_custom.txt", ec)) {
            std::fprintf(stderr, "Expected user files to be preserved when checkbox is unchecked\n");
            ok = false;
        }
    }

    cleanup_tree_force(sb.root);
    return ok;
}

bool test_silent_temp_clone_flow(const fs::path &uninstaller_src, bool delete_user_files)
{
    SandboxLayout sb{};
    if (!prepare_fake_installation(uninstaller_src, delete_user_files ? L"cli_del" : L"cli_keep", sb)) {
        return false;
    }

    // 直接运行安装目录内的 uninstall.exe，以覆盖自动克隆至 %TEMP% 并传递参数的真实链路
    const fs::path installed_uninst = sb.install_dir / L"uninstall.exe";
    std::wstring args = L"--silent --no-registry --user-data-dir " + quote_arg(sb.local_user_dir.wstring())
        + L" --user-data-dir " + quote_arg(sb.service_data_dir.wstring())
        + L" --shortcut-dir " + quote_arg(sb.desktop_dir.wstring())
        + L" --shortcut-dir " + quote_arg(sb.programs_dir.wstring());
    if (delete_user_files) {
        args += L" --delete-user-files";
    }

    const int rc = run_process_wait(installed_uninst, args);
    std::error_code ec;
    bool ok = (rc == 0)
        && !fs::exists(sb.install_dir / L"playfast.exe", ec)
        && !fs::exists(sb.install_dir / L"uninstall.exe", ec)
        && !fs::exists(sb.desktop_dir / L"playfast.lnk", ec)
        && !fs::exists(sb.programs_dir / L"playfast.lnk", ec);

    if (delete_user_files) {
        if (fs::exists(sb.local_user_dir, ec) || fs::exists(sb.service_data_dir, ec)
            || fs::exists(sb.install_dir, ec)) {
            std::fprintf(stderr, "Silent --delete-user-files left behind user data\n");
            ok = false;
        }
    } else {
        if (!fs::is_regular_file(sb.local_user_dir / L"identity.conf", ec)
            || !fs::is_regular_file(sb.service_data_dir / L"service.conf", ec)
            || !fs::is_regular_file(sb.install_dir / L"user_custom.txt", ec)) {
            std::fprintf(stderr, "Silent default uninstall deleted user data unexpectedly\n");
            ok = false;
        }
    }

    cleanup_tree_force(sb.root);
    return ok;
}

} // namespace

int main()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    const fs::path bin_dir(current_exe_dir());
    const fs::path uninstaller_exe = bin_dir / L"playfast_uninstaller.exe";
    std::error_code ec;
    if (!fs::is_regular_file(uninstaller_exe, ec)) {
        std::fprintf(stderr, "playfast_uninstaller.exe not found in %s\n", bin_dir.string().c_str());
        if (SUCCEEDED(co_hr)) {
            CoUninitialize();
        }
        return 1;
    }

    int rc = 0;
    if (run_process_wait(uninstaller_exe, L"--verify-window") != 0) {
        std::fprintf(stderr, "playfast_uninstaller --verify-window failed\n");
        rc = 2;
    } else if (!test_gui_uninstall_flow(uninstaller_exe, /*check_delete_user_files=*/false)) {
        rc = 3;
    } else if (!test_gui_uninstall_flow(uninstaller_exe, /*check_delete_user_files=*/true)) {
        rc = 4;
    } else if (!test_silent_temp_clone_flow(uninstaller_exe, /*delete_user_files=*/false)) {
        rc = 5;
    } else if (!test_silent_temp_clone_flow(uninstaller_exe, /*delete_user_files=*/true)) {
        rc = 6;
    }

    if (SUCCEEDED(co_hr)) {
        CoUninitialize();
    }
    if (rc == 0) {
        std::printf("uninstaller_test passed.\n");
    }
    return rc;
}
