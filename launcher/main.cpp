// playfast 跨平台统一单入口启动器。
//
// 用户面向的唯一可执行文件：
//   playfast                  打开主界面（自动进入本机可被控模式，并可连接控制远端）
//   playfast host [args...]   以独立被控端角色运行（仅加载 playfast_host，不加载 Qt/SDL）
//   playfast session [args..] 以独立控制会话角色运行（仅加载 playfast_session，不加载 Qt）
//   playfast service [args..] 管理或运行 Windows SYSTEM 服务
//   playfast server [args...] 启动独立的信令与 UDP 中继服务器

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
#else
#  include <dlfcn.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#endif

namespace {

using RoleEntryFn = int (*)(int argc, char *argv[]);

enum class Role {
    Ui,
    Host,
    Session,
    Service,
    Server,
    Help,
    Version,
    Unknown,
};

void print_help()
{
    std::fprintf(stderr,
                 "playfast %s - low-latency hardware-accelerated remote desktop\n"
                 "\n"
                 "usage:\n"
                 "  playfast                    Launch desktop UI (auto-starts local host + remote control)\n"
                 "  playfast host [options]     Run as remote desktop host (no Qt/SDL loaded)\n"
                 "  playfast session [options]  Open a remote control session window (SDL3 + hardware decode)\n"
                 "  playfast service [options]  Manage / run Windows SYSTEM background service\n"
                 "  playfast server [options]   Run standalone signaling & 4B UDP relay server (playfast-server)\n"
                 "  playfast --version          Show version\n"
                 "  playfast --help             Show this help\n"
                 "\n"
                 "Run 'playfast host --help', 'playfast session --help', 'playfast service --help', or 'playfast server --help' for details.\n",
                 PF_VERSION_STRING);
    std::fflush(stderr);
}

#if defined(_WIN32)

std::string wide_to_utf8(const wchar_t *wide)
{
    if (wide == nullptr || *wide == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string &utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (needed <= 1) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, out.data(), needed);
    return out;
}

void enable_per_monitor_dpi_awareness()
{
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI *)(DPI_AWARENESS_CONTEXT);
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
        const auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn != nullptr) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
    }
}

bool std_handle_attached(DWORD std_id)
{
    const HANDLE handle = GetStdHandle(std_id);
    return handle != nullptr && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

void attach_parent_console_if_needed(bool share_console)
{
    const bool has_out = std_handle_attached(STD_OUTPUT_HANDLE);
    const bool has_err = std_handle_attached(STD_ERROR_HANDLE);
    const bool has_in = std_handle_attached(STD_INPUT_HANDLE);
    if (has_out && has_err && !share_console) {
        return;
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
        return;
    }
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    FILE *dummy = nullptr;
    if (!has_out) {
        freopen_s(&dummy, "CONOUT$", "w", stdout);
    }
    if (!has_err) {
        freopen_s(&dummy, "CONOUT$", "w", stderr);
    }
    if (!has_in) {
        freopen_s(&dummy, "CONIN$", "r", stdin);
    }
}

std::filesystem::path executable_dir()
{
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

std::string format_win32_error(DWORD code)
{
    wchar_t *msg = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::string text;
    if (len > 0 && msg != nullptr) {
        text = wide_to_utf8(msg);
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
            text.pop_back();
        }
    }
    if (msg != nullptr) {
        LocalFree(msg);
    }
    return text.empty() ? ("Win32 error " + std::to_string(code)) : text;
}

RoleEntryFn load_role_entry(const char *module_base, const char *symbol_name, std::string &error)
{
    const std::filesystem::path dir = executable_dir();
    const std::filesystem::path dll_path = dir / (std::string(module_base) + ".dll");
    const HMODULE mod = LoadLibraryW(dll_path.c_str());
    if (mod == nullptr) {
        const DWORD err = GetLastError();
        error = "failed to load " + wide_to_utf8(dll_path.c_str()) + ": " + format_win32_error(err);
        return nullptr;
    }
    const auto fn = reinterpret_cast<RoleEntryFn>(GetProcAddress(mod, symbol_name));
    if (fn == nullptr) {
        const DWORD err = GetLastError();
        error = "missing entry " + std::string(symbol_name) + " in " + wide_to_utf8(dll_path.c_str()) + ": "
            + format_win32_error(err);
        return nullptr;
    }
    return fn;
}

void report_launch_failure(Role role, const std::string &message)
{
    std::fprintf(stderr, "playfast: %s\n", message.c_str());
    std::fflush(stderr);
    if (role == Role::Ui && !std_handle_attached(STD_ERROR_HANDLE)) {
        const std::wstring wmsg = utf8_to_wide(message);
        MessageBoxW(nullptr, wmsg.c_str(), L"playfast", MB_OK | MB_ICONERROR);
    }
}

void append_quoted_argument(std::wstring &line, std::wstring_view arg)
{
    line += L" \"";
    size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        // Backslashes only need doubling before a quote (including the closing one).
        line.append(c == L'"' ? 2 * backslashes + 1 : backslashes, L'\\');
        line += c;
        backslashes = 0;
    }
    line.append(2 * backslashes, L'\\');
    line += L'"';
}

BOOL WINAPI wait_for_server_on_ctrl_c(DWORD event)
{
    // The server receives the same Ctrl+C and handles SIGINT for a clean shutdown.
    return event == CTRL_C_EVENT;
}

int launch_server(int argc, char *argv[])
{
    const auto fail = [](const char *message) {
        const DWORD error = GetLastError();
        report_launch_failure(Role::Server, std::string(message) + ": " + format_win32_error(error));
        return 1;
    };
    const std::filesystem::path exe_path = executable_dir() / L"playfast-server.exe";
    std::wstring cmdline = L"\"" + exe_path.wstring() + L"\"";
    for (int i = 2; i < argc; ++i) {
        append_quoted_argument(cmdline, utf8_to_wide(argv[i]));
    }

    // Assign atomically at process creation so even a killed launcher leaves no orphan.
    std::unique_ptr<void, decltype(&CloseHandle)> job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return fail("failed to configure server job");
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!size || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
        return fail("failed to initialize server attributes");
    }
    const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
        attributes(si.lpAttributeList, DeleteProcThreadAttributeList);
    HANDLE job_handle = job.get();
    if (!UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                   &job_handle, sizeof(job_handle), nullptr, nullptr)) {
        return fail("failed to attach server job");
    }

    DWORD flags = EXTENDED_STARTUPINFO_PRESENT;
    if (std_handle_attached(STD_OUTPUT_HANDLE) || std_handle_attached(STD_ERROR_HANDLE)) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.StartupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.StartupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        if (GetConsoleCP() == 0) {
            flags |= CREATE_NO_WINDOW;
        }
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe_path.c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr,
                        &si.StartupInfo, &pi)) {
        return fail("failed to launch playfast-server.exe");
    }
    CloseHandle(pi.hThread);
    SetConsoleCtrlHandler(wait_for_server_on_ctrl_c, TRUE);
    DWORD exit_code = 1;
    const bool ok = WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0
        && GetExitCodeProcess(pi.hProcess, &exit_code);
    const int result = ok ? static_cast<int>(exit_code) : fail("failed to wait for playfast-server.exe");
    SetConsoleCtrlHandler(wait_for_server_on_ctrl_c, FALSE);
    CloseHandle(pi.hProcess);
    return result;
}

#else

std::filesystem::path executable_dir()
{
#  if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) {
        return {};
    }
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        return {};
    }
    std::error_code ec;
    const auto canonical = std::filesystem::canonical(buf.c_str(), ec);
    return (ec ? std::filesystem::path(buf.c_str()) : canonical).parent_path();
#  else
    std::vector<char> buf(4096, '\0');
    const ssize_t len = readlink("/proc/self/exe", buf.data(), buf.size() - 1);
    if (len <= 0) {
        return {};
    }
    buf[static_cast<size_t>(len)] = '\0';
    return std::filesystem::path(buf.data()).parent_path();
#  endif
}

RoleEntryFn load_role_entry(const char *module_base, const char *symbol_name, std::string &error)
{
    const std::filesystem::path dir = executable_dir();
#  if defined(__APPLE__)
    const std::string lib_name = std::string("lib") + module_base + ".dylib";
    const std::vector<std::filesystem::path> candidates = {
        dir / ".." / "Frameworks" / lib_name,
        dir / lib_name,
    };
#  else
    const std::string lib_name = std::string("lib") + module_base + ".so";
    const std::vector<std::filesystem::path> candidates = {
        dir / lib_name,
        dir / ".." / "lib" / "playfast" / lib_name,
    };
#  endif

    void *handle = nullptr;
    std::string last_err;
    for (const auto &candidate : candidates) {
        handle = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            break;
        }
        const char *e = dlerror();
        last_err = (e != nullptr) ? e : "unknown dlopen error";
    }
    if (handle == nullptr) {
        error = "failed to load " + lib_name + ": " + last_err;
        return nullptr;
    }

    dlerror();
    void *sym = dlsym(handle, symbol_name);
    const char *e = dlerror();
    if (sym == nullptr || e != nullptr) {
        error = "missing entry " + std::string(symbol_name) + " in " + lib_name + ": "
            + (e != nullptr ? e : "not found");
        return nullptr;
    }
    return reinterpret_cast<RoleEntryFn>(sym);
}

void report_launch_failure(Role, const std::string &message)
{
    std::fprintf(stderr, "playfast: %s\n", message.c_str());
    std::fflush(stderr);
}

#endif

Role detect_role(int argc, char *argv[])
{
    if (argc < 2 || argv[1] == nullptr) {
        return Role::Ui;
    }
    const std::string_view cmd = argv[1];
    if (cmd == "host") {
        return Role::Host;
    }
    if (cmd == "session") {
        return Role::Session;
    }
    if (cmd == "service") {
        return Role::Service;
    }
    if (cmd == "server") {
        return Role::Server;
    }
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        return Role::Help;
    }
    if (cmd == "--version" || cmd == "-v") {
        return Role::Version;
    }
    // Leave single-dash Qt options such as -platform and -style to QGuiApplication.
    return cmd.starts_with('-') && !cmd.starts_with("--") ? Role::Ui : Role::Unknown;
}

int dispatch(int argc, char *argv[])
{
    const Role role = detect_role(argc, argv);

#if defined(_WIN32)
    if (role != Role::Ui) {
        attach_parent_console_if_needed(role == Role::Server);
    }
#endif

    if (role == Role::Unknown) {
        std::fprintf(stderr, "playfast: unknown subcommand: %s\n", argv[1]);
        print_help();
        return 2;
    }
    if (role == Role::Help) {
        print_help();
        return 0;
    }
    if (role == Role::Version) {
        std::fprintf(stdout, "playfast %s\n", PF_VERSION_STRING);
        std::fflush(stdout);
        return 0;
    }
    if (role == Role::Server) {
#if defined(_WIN32)
        return launch_server(argc, argv);
#else
        const std::filesystem::path exe_path = executable_dir() / "playfast-server";
        std::vector<char *> exec_argv;
        std::string prog = exe_path.string();
        exec_argv.push_back(prog.data());
        for (int i = 2; i < argc; ++i) {
            exec_argv.push_back(argv[i]);
        }
        exec_argv.push_back(nullptr);
        execv(prog.c_str(), exec_argv.data());
        report_launch_failure(role, "failed to exec " + prog);
        return 1;
#endif
    }
    const char *module_base = nullptr;
    const char *symbol_name = nullptr;
    bool strip_subcommand = false;

    switch (role) {
    case Role::Ui:
        module_base = "playfast_ui";
        symbol_name = "pf_run_ui";
        strip_subcommand = false;
        break;
    case Role::Host:
        module_base = "playfast_host";
        symbol_name = "pf_run_host";
        strip_subcommand = true;
        break;
    case Role::Session:
        module_base = "playfast_session";
        symbol_name = "pf_run_session";
        strip_subcommand = true;
        break;
    case Role::Service:
#if defined(_WIN32)
        if (argc >= 3 && argv[2] != nullptr && std::string_view(argv[2]) == "--worker") {
            module_base = "playfast_service_worker";
            symbol_name = "pf_run_service_worker";
        } else {
            module_base = "playfast_service";
            symbol_name = "pf_run_service";
        }
        strip_subcommand = true;
        break;
#else
        std::fprintf(stderr, "playfast service: system daemon mode on this platform is not implemented yet.\n");
        std::fflush(stderr);
        return 2;
#endif
    default:
        return 2;
    }

    std::string error;
    const RoleEntryFn entry = load_role_entry(module_base, symbol_name, error);
    if (entry == nullptr) {
        report_launch_failure(role, error);
        return 1;
    }

    if (!strip_subcommand) {
        return entry(argc, argv);
    }

    std::vector<char *> sub_argv;
    sub_argv.reserve(static_cast<size_t>(argc));
    sub_argv.push_back(argv[0]);
    for (int i = 2; i < argc; ++i) {
        sub_argv.push_back(argv[i]);
    }
    sub_argv.push_back(nullptr);
    return entry(static_cast<int>(sub_argv.size() - 1), sub_argv.data());
}

} // namespace

#if defined(_WIN32)

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    enable_per_monitor_dpi_awareness();

    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr || wargc <= 0) {
        return 1;
    }

    std::vector<std::string> storage;
    storage.reserve(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        storage.push_back(wide_to_utf8(wargv[i]));
    }
    LocalFree(wargv);

    std::vector<char *> argv;
    argv.reserve(storage.size() + 1);
    for (std::string &arg : storage) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    return dispatch(static_cast<int>(storage.size()), argv.data());
}

#else

int main(int argc, char *argv[])
{
    return dispatch(argc, argv);
}

#endif
