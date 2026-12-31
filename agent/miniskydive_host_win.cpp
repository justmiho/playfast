#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <userenv.h>
#include <wtsapi32.h>

#include "miniskydive_host_win.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <vector>

namespace pf::agent {
namespace {

namespace fs = std::filesystem;

bool file_exists(const fs::path &p)
{
    std::error_code ec;
    return !p.empty() && fs::is_regular_file(p, ec);
}

bool dir_exists(const fs::path &p)
{
    std::error_code ec;
    return !p.empty() && fs::is_directory(p, ec);
}

std::wstring exe_directory()
{
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size() - 1) {
            buf.resize(n);
            return fs::path(buf).parent_path().wstring();
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring search_path_python()
{
    wchar_t found[MAX_PATH]{};
    const DWORD n = SearchPathW(nullptr, L"python.exe", nullptr, MAX_PATH, found, nullptr);
    if (n > 0 && n < MAX_PATH) {
        return std::wstring(found, n);
    }
    return {};
}

std::wstring quote_arg(const std::wstring &arg)
{
    std::wstring out = L"\"";
    for (wchar_t ch : arg) {
        if (ch == L'"') out += L"\\\"";
        else out += ch;
    }
    out += L"\"";
    return out;
}

bool write_all(HANDLE h, const uint8_t *data, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 65536));
        if (!WriteFile(h, data + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool read_all(HANDLE h, uint8_t *data, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 65536));
        if (!ReadFile(h, data + offset, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        offset += got;
    }
    return true;
}

std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

bool is_running_as_local_system()
{
    BOOL is_system = FALSE;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID system_sid = nullptr;
    if (AllocateAndInitializeSid(&nt_auth, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &system_sid)) {
        CheckTokenMembership(nullptr, system_sid, &is_system);
        FreeSid(system_sid);
    }
    return is_system != FALSE;
}

// Obtain a primary token for the interactive logged-in user, preferring their UAC-linked
// elevated administrator token when the logged-in account belongs to Administrators.
HANDLE duplicate_best_interactive_user_token(HANDLE user_token, DWORD session_id)
{
    if (user_token == nullptr) {
        return nullptr;
    }
    TOKEN_ELEVATION elevation{};
    DWORD ret_len = 0;
    const bool already_elevated =
        GetTokenInformation(user_token, TokenElevation, &elevation, sizeof(elevation), &ret_len)
        && elevation.TokenIsElevated != 0;

    if (!already_elevated) {
        TOKEN_ELEVATION_TYPE elev_type = TokenElevationTypeDefault;
        if (GetTokenInformation(user_token, TokenElevationType, &elev_type, sizeof(elev_type), &ret_len)
            && elev_type == TokenElevationTypeLimited) {
            TOKEN_LINKED_TOKEN linked{};
            if (GetTokenInformation(user_token, TokenLinkedToken, &linked, sizeof(linked), &ret_len)
                && linked.LinkedToken != nullptr) {
                HANDLE elevated_primary = nullptr;
                const BOOL dup_ok = DuplicateTokenEx(linked.LinkedToken, MAXIMUM_ALLOWED, nullptr,
                                                     SecurityImpersonation, TokenPrimary, &elevated_primary);
                CloseHandle(linked.LinkedToken);
                if (dup_ok && elevated_primary != nullptr) {
                    SetTokenInformation(elevated_primary, TokenSessionId, &session_id, sizeof(session_id));
                    return elevated_primary;
                }
            }
        }
    }

    HANDLE primary_token = nullptr;
    if (DuplicateTokenEx(user_token, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &primary_token)
        && primary_token != nullptr) {
        return primary_token;
    }
    return nullptr;
}

// Matches pf::win::kInjectedInputTag ("PFIN") so Playfast's LocalInputMonitor never treats
// host-proxied MiniSkydive SendInput events as local physical user input.
constexpr ULONG_PTR kPlayfastInjectedInputTag = 0x5046494Eu;

std::string desktop_name_from_handle(HDESK desk)
{
    if (desk == nullptr) {
        return {};
    }
    char name[256] = {};
    DWORD needed = 0;
    if (!GetUserObjectInformationA(desk, UOI_NAME, name, static_cast<DWORD>(sizeof(name) - 1), &needed)) {
        return {};
    }
    name[sizeof(name) - 1] = '\0';
    return std::string(name);
}

void sync_thread_to_active_input_desktop()
{
    constexpr ACCESS_MASK kDesktopAccess = DESKTOP_CREATEMENU | DESKTOP_CREATEWINDOW | DESKTOP_ENUMERATE
        | DESKTOP_HOOKCONTROL | DESKTOP_JOURNALPLAYBACK | DESKTOP_JOURNALRECORD | DESKTOP_READOBJECTS
        | DESKTOP_SWITCHDESKTOP | DESKTOP_WRITEOBJECTS;

    HDESK input = OpenInputDesktop(0, FALSE, kDesktopAccess);
    if (input == nullptr) {
        input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP);
        if (input == nullptr) {
            return;
        }
    }

    const std::string input_name = desktop_name_from_handle(input);
    const std::string current_name = desktop_name_from_handle(GetThreadDesktop(GetCurrentThreadId()));
    if (input_name.empty() || _stricmp(input_name.c_str(), current_name.c_str()) != 0) {
        SetThreadDesktop(input);
    }
    CloseDesktop(input);
}

void ensure_thread_pmv2_dpi_aware()
{
    using SetThreadDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI *)(DPI_AWARENESS_CONTEXT);
    static const SetThreadDpiAwarenessContextFn fn = []() -> SetThreadDpiAwarenessContextFn {
        if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
            return reinterpret_cast<SetThreadDpiAwarenessContextFn>(
                GetProcAddress(user32, "SetThreadDpiAwarenessContext"));
        }
        return nullptr;
    }();
    if (fn != nullptr) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

HostInputResult execute_host_input_batch(const HostInputBatch &batch, bool follow_input_desktop)
{
    HostInputResult res{};
    res.request_id = batch.request_id;
    if (batch.items.empty()) {
        return res;
    }
    if (follow_input_desktop) {
        sync_thread_to_active_input_desktop();
    }

    std::vector<INPUT> inputs;
    inputs.reserve(batch.items.size());
    for (const auto &item : batch.items) {
        INPUT in{};
        if (item.type == host_input_type_mouse) {
            in.type = INPUT_MOUSE;
            in.mi.dx = static_cast<LONG>(item.a);
            in.mi.dy = static_cast<LONG>(item.b);
            in.mi.mouseData = static_cast<DWORD>(item.data);
            in.mi.dwFlags = static_cast<DWORD>(item.flags);
            in.mi.time = 0;
            in.mi.dwExtraInfo = kPlayfastInjectedInputTag;
            inputs.push_back(in);
        } else if (item.type == host_input_type_keyboard) {
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = static_cast<WORD>(item.a & 0xFFFF);
            in.ki.wScan = static_cast<WORD>(item.b & 0xFFFF);
            in.ki.dwFlags = static_cast<DWORD>(item.flags);
            in.ki.time = 0;
            in.ki.dwExtraInfo = kPlayfastInjectedInputTag;
            inputs.push_back(in);
        }
    }
    if (inputs.empty()) {
        res.win32_error = ERROR_INVALID_PARAMETER;
        return res;
    }

    SetLastError(0);
    const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    res.sent = static_cast<uint32_t>(sent);
    if (sent == 0) {
        res.win32_error = GetLastError();
    }
    return res;
}

fs::path env_directory(const wchar_t *name)
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) {
        return {};
    }
    return fs::path(std::wstring(buf, n));
}

std::vector<fs::path> package_root_candidates(const fs::path &exe_dir)
{
    std::vector<fs::path> roots;
    if (!exe_dir.empty()) {
        roots.push_back(exe_dir / L"packages");
    }
    if (const fs::path prog_data = env_directory(L"ProgramData"); !prog_data.empty()) {
        roots.push_back(prog_data / L"playfast" / L"packages");
    }
    if (const fs::path local_app = env_directory(L"LOCALAPPDATA"); !local_app.empty()) {
        roots.push_back(local_app / L"playfast" / L"packages");
    }
    return roots;
}

std::wstring locate_bridge_script(const fs::path &exe_dir)
{
    // 1) Main package bundled bridge (32 KB, stays in lockstep with host binary protocol)
    const fs::path main_bridge = exe_dir / L"bridge" / L"host_bridge.py";
    if (file_exists(main_bridge)) {
        return main_bridge.wstring();
    }
    // 2) Legacy bundled component layout: components/miniskydive/bridge/host_bridge.py
    const fs::path legacy_bridge = exe_dir / L"components" / L"miniskydive" / L"bridge" / L"host_bridge.py";
    if (file_exists(legacy_bridge)) {
        return legacy_bridge.wstring();
    }
    // 3) Development/source checkout walk-up
    fs::path cur = exe_dir;
    for (int depth = 0; depth <= 4 && !cur.empty(); ++depth) {
        const fs::path dev_bridge = cur / L"integrations" / L"miniskydive" / L"host_bridge.py";
        if (file_exists(dev_bridge)) {
            return dev_bridge.wstring();
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return {};
}

std::wstring locate_voice_pack_dir(const std::vector<fs::path> &roots)
{
    for (const auto &root : roots) {
        const fs::path vp = root / L"voice-pack";
        if (dir_exists(vp) && (dir_exists(vp / L"site-packages") || dir_exists(vp / L"models") || file_exists(vp / L"voice.json"))) {
            return vp.wstring();
        }
    }
    return {};
}

} // namespace

MiniSkydivePaths locate_miniskydive_runtime()
{
    MiniSkydivePaths res;
    const fs::path exe_dir = exe_directory();
    if (exe_dir.empty()) return res;

    const auto roots = package_root_candidates(exe_dir);
    res.voice_pack_dir = locate_voice_pack_dir(roots);
    const std::wstring resolved_bridge = locate_bridge_script(exe_dir);

    // 1) Decoupled AI Core data pack: <root>/ai-core/{python,upstream/src}
    //    Checks portable (<exe_dir>/packages), system (%ProgramData%/playfast/packages),
    //    and per-user (%LOCALAPPDATA%/playfast/packages) roots.
    for (const auto &root : roots) {
        const fs::path core = root / L"ai-core";
        if (!dir_exists(core)) continue;
        const fs::path py = core / L"python" / L"python.exe";
        const fs::path up = core / L"upstream" / L"src";
        const fs::path core_bridge = core / L"bridge" / L"host_bridge.py";
        const std::wstring bridge = !resolved_bridge.empty()
            ? resolved_bridge
            : (file_exists(core_bridge) ? core_bridge.wstring() : std::wstring{});
        if (file_exists(py) && !bridge.empty() && dir_exists(up / L"skydive_agent")) {
            res.python_exe = py.wstring();
            res.bridge_script = bridge;
            res.upstream_src = up.wstring();
            return res;
        }
    }

    // 2) Legacy bundled component layout next to playfast.exe: components/miniskydive/
    const fs::path comp = exe_dir / L"components" / L"miniskydive";
    if (dir_exists(comp)) {
        const fs::path py = comp / L"python" / L"python.exe";
        const fs::path comp_bridge = comp / L"bridge" / L"host_bridge.py";
        const fs::path up = comp / L"upstream" / L"src";
        const std::wstring bridge = !resolved_bridge.empty()
            ? resolved_bridge
            : (file_exists(comp_bridge) ? comp_bridge.wstring() : std::wstring{});
        if (file_exists(py) && !bridge.empty() && dir_exists(up / L"skydive_agent")) {
            res.python_exe = py.wstring();
            res.bridge_script = bridge;
            res.upstream_src = up.wstring();
            return res;
        }
    }

    // 3) Walk up to 4 parent directories for development/source layouts.
    fs::path cur = exe_dir;
    for (int depth = 0; depth <= 4 && !cur.empty(); ++depth) {
        const fs::path bridge = cur / L"integrations" / L"miniskydive" / L"host_bridge.py";
        const fs::path up = cur / L"third_party" / L"miniskydive" / L"src";
        if (file_exists(bridge) && dir_exists(up / L"skydive_agent")) {
            res.bridge_script = bridge.wstring();
            res.upstream_src = up.wstring();
            // Prefer packaged/venv Python first, then PATH python.exe.
            const std::array<fs::path, 4> py_candidates = {
                exe_dir / L"components" / L"miniskydive" / L"python" / L"python.exe",
                cur / L"third_party" / L"miniskydive" / L".venv" / L"Scripts" / L"python.exe",
                cur / L"components" / L"miniskydive" / L"python" / L"python.exe",
                cur / L".venv" / L"Scripts" / L"python.exe",
            };
            for (const auto &cand : py_candidates) {
                if (file_exists(cand)) {
                    res.python_exe = cand.wstring();
                    return res;
                }
            }
            res.python_exe = search_path_python();
            return res;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }

    return res;
}

MiniSkydiveHostProcess::MiniSkydiveHostProcess(OnMessage on_message)
    : on_message_(std::move(on_message)), paths_(locate_miniskydive_runtime())
{
}

MiniSkydiveHostProcess::~MiniSkydiveHostProcess()
{
    stop();
}

bool MiniSkydiveHostProcess::is_available() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!paths_.valid()) {
        paths_ = locate_miniskydive_runtime();
    }
    return paths_.valid();
}

bool MiniSkydiveHostProcess::is_running() const
{
    return running_.load(std::memory_order_acquire);
}

void MiniSkydiveHostProcess::set_active_display(const std::string &device_name)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_display_ == device_name) return;
    active_display_ = device_name;
    if (running_.load(std::memory_order_acquire) && stdin_write_ != nullptr) {
        const std::string payload = "{\"device\":\"" + json_escape(active_display_) + "\"}";
        write_frame_locked(msg_host_display_sync,
                           std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payload.data()), payload.size()));
    }
}

void MiniSkydiveHostProcess::set_input_injection_allowed(bool allowed)
{
    input_injection_allowed_.store(allowed, std::memory_order_release);
}

bool MiniSkydiveHostProcess::send(uint8_t kind, std::span<const uint8_t> payload)
{
    if (payload.size() > max_payload_bytes) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_started_locked()) return false;
    if (!write_frame_locked(kind, payload)) {
        stop_locked();
        return false;
    }
    return true;
}

void MiniSkydiveHostProcess::stop()
{
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_locked();
        if (reader_thread_.joinable()) {
            to_join = std::move(reader_thread_);
        }
    }
    if (to_join.joinable()) {
        to_join.join();
    }
}

bool MiniSkydiveHostProcess::write_frame_locked(uint8_t kind, std::span<const uint8_t> payload)
{
    if (!stdin_write_) return false;
    const uint32_t len = static_cast<uint32_t>(payload.size());
    uint8_t header[5] = {
        kind,
        static_cast<uint8_t>((len >> 24) & 0xFFu),
        static_cast<uint8_t>((len >> 16) & 0xFFu),
        static_cast<uint8_t>((len >> 8) & 0xFFu),
        static_cast<uint8_t>(len & 0xFFu),
    };
    HANDLE h = static_cast<HANDLE>(stdin_write_);
    if (!write_all(h, header, sizeof(header))) return false;
    if (!payload.empty() && !write_all(h, payload.data(), payload.size())) return false;
    return true;
}

bool MiniSkydiveHostProcess::ensure_started_locked()
{
    if (running_.load(std::memory_order_acquire) && stdin_write_ != nullptr) {
        return true;
    }
    if (reader_thread_.joinable()) {
        reader_thread_.join();
    }
    // Always refresh paths before launching so newly downloaded AI Core / Voice Pack take effect immediately.
    paths_ = locate_miniskydive_runtime();
    if (!paths_.valid()) {
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE stdin_read = nullptr, stdin_write = nullptr;
    HANDLE stdout_read = nullptr, stdout_write = nullptr;
    if (!CreatePipe(&stdin_read, &stdin_write, &sa, 262144) ||
        !CreatePipe(&stdout_read, &stdout_write, &sa, 262144)) {
        if (stdin_read) CloseHandle(stdin_read);
        if (stdin_write) CloseHandle(stdin_write);
        if (stdout_read) CloseHandle(stdout_read);
        if (stdout_write) CloseHandle(stdout_write);
        return false;
    }
    SetHandleInformation(stdin_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput = stdin_read;
    si.StartupInfo.hStdOutput = stdout_write;
    si.StartupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<uint8_t> attr_buf(attr_size);
    auto *attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    bool has_attr = false;
    HANDLE inherit_list[3] = {stdin_read, stdout_write, si.StartupInfo.hStdError};
    DWORD inherit_count = (si.StartupInfo.hStdError && si.StartupInfo.hStdError != INVALID_HANDLE_VALUE) ? 3u : 2u;
    if (InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
        if (UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      inherit_list, sizeof(HANDLE) * inherit_count, nullptr, nullptr)) {
            si.lpAttributeList = attr_list;
            has_attr = true;
        }
    }

    const bool running_as_system = is_running_as_local_system();
    const bool use_host_input_proxy = running_as_system;

    std::wstring cmd = quote_arg(paths_.python_exe) + L" -u " + quote_arg(paths_.bridge_script) +
                       L" --upstream " + quote_arg(paths_.upstream_src);
    if (!paths_.voice_pack_dir.empty()) {
        cmd += L" --voice-pack " + quote_arg(paths_.voice_pack_dir);
    }
    if (use_host_input_proxy) {
        cmd += L" --host-input-proxy";
    }
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');

    PROCESS_INFORMATION pi{};
    DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (has_attr ? EXTENDED_STARTUPINFO_PRESENT : 0);
    BOOL ok = FALSE;
    const std::wstring exe_dir_w = exe_directory();
    const wchar_t *work_dir = exe_dir_w.empty() ? nullptr : exe_dir_w.c_str();
    if (running_as_system) {
        // When hosted inside playfast's SYSTEM service worker, launch MiniSkydive under the active
        // interactive logged-in user's desktop session on winsta0\default (preferring their UAC-linked
        // elevated administrator token when available so neither UIPI nor UAC restricts user tools).
        DWORD session_id = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id) || session_id == 0) {
            session_id = WTSGetActiveConsoleSessionId();
        }
        HANDLE user_token = nullptr;
        HANDLE primary_token = nullptr;
        void *user_env = nullptr;
        if (session_id != 0xFFFFFFFFu && WTSQueryUserToken(session_id, &user_token) && user_token != nullptr) {
            primary_token = duplicate_best_interactive_user_token(user_token, session_id);
            if (primary_token != nullptr) {
                if (CreateEnvironmentBlock(&user_env, primary_token, FALSE) && user_env != nullptr) {
                    flags |= CREATE_UNICODE_ENVIRONMENT;
                }
                wchar_t desktop_name[] = L"winsta0\\default";
                si.StartupInfo.lpDesktop = desktop_name;
                ok = CreateProcessAsUserW(primary_token, paths_.python_exe.c_str(), cmd_mut.data(), nullptr, nullptr,
                                          TRUE, flags, user_env, work_dir, &si.StartupInfo, &pi);
            }
        }
        if (user_env) DestroyEnvironmentBlock(user_env);
        if (primary_token) CloseHandle(primary_token);
        if (user_token) CloseHandle(user_token);
    } else {
        ok = CreateProcessW(paths_.python_exe.c_str(), cmd_mut.data(), nullptr, nullptr, TRUE, flags,
                            nullptr, work_dir, &si.StartupInfo, &pi);
    }

    if (has_attr) DeleteProcThreadAttributeList(attr_list);
    CloseHandle(stdin_read);
    CloseHandle(stdout_write);

    if (!ok) {
        CloseHandle(stdin_write);
        CloseHandle(stdout_read);
        return false;
    }

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    stdin_write_ = stdin_write;
    process_handle_ = pi.hProcess;
    host_input_proxy_active_.store(use_host_input_proxy, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    if (!active_display_.empty()) {
        const std::string payload = "{\"device\":\"" + json_escape(active_display_) + "\"}";
        write_frame_locked(msg_host_display_sync,
                           std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payload.data()), payload.size()));
    }

    reader_thread_ = std::thread([this, stdout_read]() { reader_loop(stdout_read); });
    return true;
}

void MiniSkydiveHostProcess::stop_locked()
{
    running_.store(false, std::memory_order_release);
    host_input_proxy_active_.store(false, std::memory_order_release);
    if (stdin_write_) {
        CloseHandle(static_cast<HANDLE>(stdin_write_));
        stdin_write_ = nullptr;
    }
    if (process_handle_) {
        HANDLE proc = static_cast<HANDLE>(process_handle_);
        if (WaitForSingleObject(proc, 1500) == WAIT_TIMEOUT) {
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 1000);
        }
        CloseHandle(proc);
        process_handle_ = nullptr;
    }
}

void MiniSkydiveHostProcess::handle_host_input_inject(std::span<const uint8_t> payload)
{
    HostInputBatch batch{};
    HostInputResult res{};
    if (!decode_host_input_batch(payload, batch)) {
        if (payload.size() < 4) {
            return;
        }
        res.request_id = (static_cast<uint32_t>(payload[0]) << 24) | (static_cast<uint32_t>(payload[1]) << 16) |
                         (static_cast<uint32_t>(payload[2]) << 8) | static_cast<uint32_t>(payload[3]);
        res.sent = 0;
        res.win32_error = ERROR_INVALID_PARAMETER;
    } else if (!host_input_proxy_active_.load(std::memory_order_acquire) ||
               !input_injection_allowed_.load(std::memory_order_acquire)) {
        res.request_id = batch.request_id;
        res.sent = 0;
        res.win32_error = ERROR_ACCESS_DENIED;
    } else {
        res = execute_host_input_batch(batch, true);
    }

    const auto reply = encode_host_input_result(res);
    std::lock_guard<std::mutex> lock(mutex_);
    if (stdin_write_ != nullptr && !reply.empty()) {
        write_frame_locked(msg_host_input_result, reply);
    }
}

void MiniSkydiveHostProcess::reader_loop(void *stdout_read_handle)
{
    ensure_thread_pmv2_dpi_aware();
    HANDLE h = static_cast<HANDLE>(stdout_read_handle);
    uint8_t header[5]{};
    while (read_all(h, header, sizeof(header))) {
        const uint8_t kind = header[0];
        const uint32_t len = (static_cast<uint32_t>(header[1]) << 24) |
                             (static_cast<uint32_t>(header[2]) << 16) |
                             (static_cast<uint32_t>(header[3]) << 8) |
                             static_cast<uint32_t>(header[4]);
        if (len > max_payload_bytes) {
            break;
        }
        std::vector<uint8_t> payload(len);
        if (len > 0 && !read_all(h, payload.data(), len)) {
            break;
        }
        if (kind == msg_host_input_inject) {
            handle_host_input_inject(payload);
        } else if (on_message_ && kind >= msg_ws_json && kind <= msg_host_status) {
            on_message_(kind, std::move(payload));
        }
    }
    CloseHandle(h);
    running_.store(false, std::memory_order_release);
}

} // namespace pf::agent
