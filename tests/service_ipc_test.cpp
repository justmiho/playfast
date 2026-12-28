// M3 第 5 步单元测试：
//   1. service.conf 原子持久化读写与默认值；
//   2. IPC 值转义（含空格/中文/控制字符/'='/'%'）与 ServiceStatusSnapshot 编码/解码往返；
//   3. query_windows_service_state 普通权限只读探测；
//   4. ServicePipeServer + send_pipe_request 多客户端往返与毫秒级优雅退出；
//   5. 真实启动 `playfast.exe service --worker` 进程，通过 Named Pipe 测 STATUS / SET_CONFIG / SET_IDENTITY /
//      DISCONNECT 与全局命名停止事件优雅退出。

#include "service_config.h"
#include "service_ipc.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace pf::svc;

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

std::string wide_to_utf8(const std::wstring &w)
{
    if (w.empty()) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string &u)
{
    if (u.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), out.data(), n);
    return out;
}

std::filesystem::path current_exe_dir()
{
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

std::filesystem::path make_temp_dir(const wchar_t *tag)
{
    const auto base = std::filesystem::temp_directory_path()
        / (std::wstring(L"playfast_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()) + L"_"
           + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(base);
    return base;
}

void test_service_config()
{
    const auto dir = make_temp_dir(L"svc_cfg");
    const std::string dir_utf8 = wide_to_utf8(dir.wstring());

    ServiceConfig cfg{};
    std::string err;
    CHECK(load_service_config(dir_utf8, cfg, err));
    CHECK(cfg.enabled);
    CHECK(cfg.inject_input);
    CHECK(cfg.enable_audio);
    CHECK(cfg.enable_clipboard);
    CHECK(cfg.port == PF_DEFAULT_PORT);

    cfg.enabled = false;
    cfg.inject_input = false;
    cfg.enable_audio = false;
    cfg.enable_clipboard = false;
    cfg.port = 15888;
    cfg.bind_address = "127.0.0.1";
    cfg.bitrate_kbps = 24000;
    cfg.capture_output = 2;
    cfg.local_hold_ms = 3500;
    CHECK(save_service_config(dir_utf8, cfg, err));

    ServiceConfig loaded{};
    CHECK(load_service_config(dir_utf8, loaded, err));
    CHECK(!loaded.enabled);
    CHECK(!loaded.inject_input);
    CHECK(!loaded.enable_audio);
    CHECK(!loaded.enable_clipboard);
    CHECK(loaded.port == 15888);
    CHECK(loaded.bind_address == "127.0.0.1");
    CHECK(loaded.bitrate_kbps == 24000);
    CHECK(loaded.capture_output == 2);
    CHECK(loaded.local_hold_ms == 3500);

    const auto path = dir / L"service.conf";
    const auto read_config = [&] {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto write_config = [&](const std::string &text) {
        std::ofstream file(path, std::ios::binary);
        file << text;
        CHECK(file.good());
    };
    cfg.server_address = "127.0.0.1:38900";
    cfg.server_key = "TestServiceKey=1234";
    CHECK(save_service_config(dir_utf8, cfg, err));
    const auto protected_config = read_config();
    CHECK(protected_config.find(cfg.server_key) == std::string::npos);
    CHECK(protected_config.find("server_key_dpapi=") != std::string::npos);
    CHECK(load_service_config(dir_utf8, loaded, err));
    CHECK(loaded.server_key == cfg.server_key && loaded.server_address == cfg.server_address);

    ServiceConfig invalid = cfg;
    invalid.server_address = cfg.server_key + "@" + cfg.server_address;
    CHECK(!save_service_config(dir_utf8, invalid, err));
    invalid.server_address = cfg.server_address;
    invalid.server_key = "pfk_bad!";
    CHECK(!save_service_config(dir_utf8, invalid, err));
    CHECK(read_config() == protected_config);

    for (bool embedded : {false, true}) {
        const auto endpoint = (embedded ? cfg.server_key + "@" : "") + cfg.server_address;
        write_config("enabled=0\nserver_address=" + endpoint + "\nserver_key=" + (embedded ? "" : cfg.server_key) + "\n");
        CHECK(load_service_config(dir_utf8, loaded, err));
        CHECK(!loaded.enabled && loaded.server_key == cfg.server_key && loaded.server_address == cfg.server_address);
        CHECK(read_config().find(cfg.server_key) == std::string::npos);
        CHECK(read_config().find("server_key_dpapi=") != std::string::npos);
        CHECK(load_service_config(dir_utf8, loaded, err));
        CHECK(loaded.server_key == cfg.server_key);
    }

    std::string changed_endpoint = protected_config;
    const auto at = changed_endpoint.find(cfg.server_address);
    if (at != std::string::npos) {
        changed_endpoint[at] = '2';
        write_config(changed_endpoint);
        CHECK(!load_service_config(dir_utf8, loaded, err));
        CHECK(err.find("DPAPI") != std::string::npos);
    }
    const std::string corrupt = "server_key_dpapi=AAAA\n";
    write_config(corrupt);
    CHECK(!load_service_config(dir_utf8, loaded, err));
    CHECK(err.find("DPAPI") != std::string::npos);
    const auto mixed = corrupt + "server_key=" + cfg.server_key + "\n";
    write_config(mixed);
    CHECK(!load_service_config(dir_utf8, loaded, err));
    CHECK(loaded.server_key.empty() && read_config() == mixed);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_ipc_codec()
{
    const std::string nasty = "hello world=100% 中文\r\nline2\t!";
    const std::string esc = escape_ipc_value(nasty);
    CHECK(esc.find(' ') == std::string::npos);
    CHECK(esc.find('=') == std::string::npos);
    CHECK(esc.find('\n') == std::string::npos);
    CHECK(unescape_ipc_value(esc) == nasty);

    ServiceStatusSnapshot in{};
    in.service_running = true;
    in.enabled = true;
    in.host_ready = true;
    in.connected = true;
    in.inject_input = false;
    in.enable_audio = true;
    in.enable_clipboard = false;
    in.local_input_blocked = true;
    in.signaling_online = true;
    in.port = 14800;
    in.active_display_index = 1;
    in.display_count = 3;
    in.local_input_remaining_ms = 4200;
    in.session_id = 2;
    in.fps = 59.8;
    in.kbps = 12345.6;
    in.inputs_received = 9988;
    in.inputs_suppressed = 42;
    in.peer = "192.168.1.99:54321";
    in.codec = "HEVC";
    in.device_id = "123 456 789";
    in.access_code = "abc123";
    in.cert_fingerprint = "AA:BB:CC:DD";
    in.desktop_name = "Winlogon";
    in.error_text = "no error = 0%";

    const std::string encoded = format_status_response(in);
    ServiceStatusSnapshot out{};
    std::string err_reason;
    CHECK(parse_status_response(encoded, out, err_reason));
    CHECK(out.service_running == in.service_running);
    CHECK(out.enabled == in.enabled);
    CHECK(out.host_ready == in.host_ready);
    CHECK(out.connected == in.connected);
    CHECK(out.inject_input == in.inject_input);
    CHECK(out.enable_audio == in.enable_audio);
    CHECK(out.enable_clipboard == in.enable_clipboard);
    CHECK(out.local_input_blocked == in.local_input_blocked);
    CHECK(out.signaling_online == in.signaling_online);
    CHECK(out.port == in.port);
    CHECK(out.active_display_index == in.active_display_index);
    CHECK(out.display_count == in.display_count);
    CHECK(out.local_input_remaining_ms == in.local_input_remaining_ms);
    CHECK(out.session_id == in.session_id);
    CHECK(std::fabs(out.fps - in.fps) < 0.2);
    CHECK(std::fabs(out.kbps - in.kbps) < 1.0);
    CHECK(out.inputs_received == in.inputs_received);
    CHECK(out.inputs_suppressed == in.inputs_suppressed);
    CHECK(out.peer == in.peer);
    CHECK(out.codec == in.codec);
    CHECK(out.device_id == in.device_id);
    CHECK(out.access_code == in.access_code);
    CHECK(out.cert_fingerprint == in.cert_fingerprint);
    CHECK(out.desktop_name == in.desktop_name);
    CHECK(out.error_text == in.error_text);

    ServiceStatusSnapshot err_out{};
    std::string reason;
    CHECK(!parse_status_response("ERR reason=access%20denied", err_out, reason));
    CHECK(reason == "access denied");
}

void test_scm_readonly_probe()
{
    const auto st = query_windows_service_state(L"PlayfastNonExistentService_TestOnly_999");
    CHECK(st == ServiceInstallState::not_installed);
}

void test_pipe_server_roundtrip()
{
    const std::wstring pipe_name = L"\\\\.\\pipe\\playfast_unit_pipe_" + std::to_wstring(GetCurrentProcessId())
        + L"_" + std::to_wstring(GetTickCount64());

    std::atomic<int> count{0};
    ServicePipeServer server;
    std::string err;
    CHECK(server.start(
        pipe_name,
        [&](std::string_view req) -> std::string {
            const int n = ++count;
            if (req == "PING") {
                return "OK pong=" + std::to_string(n);
            }
            return "ERR reason=" + escape_ipc_value("bad cmd");
        },
        false, err));
    CHECK(server.running());

    // 多个客户端线程并发发请求
    std::atomic<int> ok_clients{0};
    std::vector<std::thread> clients;
    for (int i = 0; i < 6; ++i) {
        clients.emplace_back([&]() {
            std::string reply;
            std::string req_err;
            if (send_pipe_request(pipe_name, "PING", reply, 3000, req_err) && reply.rfind("OK pong=", 0) == 0) {
                ++ok_clients;
            }
        });
    }
    for (auto &t : clients) {
        t.join();
    }
    CHECK(ok_clients.load() == 6);

    std::string bad_reply;
    CHECK(send_pipe_request(pipe_name, "NOPE", bad_reply, 2000, err));
    CHECK(bad_reply == "ERR reason=bad%20cmd");

    const auto t0 = std::chrono::steady_clock::now();
    server.stop();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    CHECK(!server.running());
    CHECK(elapsed_ms < 1500);
}

void test_worker_process_e2e()
{
    const auto exe_path = current_exe_dir() / L"playfast.exe";
    CHECK(std::filesystem::exists(exe_path));
    if (!std::filesystem::exists(exe_path)) {
        return;
    }

    const auto temp_dir = make_temp_dir(L"svc_worker");
    const std::string dir_utf8 = wide_to_utf8(temp_dir.wstring());

    // 预设非默认测试端口，避免与本机运行中的默认 36880 服务端口冲突。
    ServiceConfig init_cfg{};
    init_cfg.port = 36991;
    init_cfg.bind_address = "127.0.0.1";
    std::string cfg_err;
    CHECK(save_service_config(dir_utf8, init_cfg, cfg_err));

    const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    const std::wstring pipe_name = L"\\\\.\\pipe\\playfast_worker_test_" + suffix;
    const std::wstring stop_name = L"Local\\PlayfastWorkerTestStop_" + suffix;
    HANDLE stop_evt = CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str());
    CHECK(stop_evt != nullptr);

    std::wstring cmdline = L"\"" + exe_path.wstring() + L"\" service --worker --data-dir \"" + temp_dir.wstring()
        + L"\" --pipe \"" + pipe_name + L"\" --stop-event \"" + stop_name
        + L"\" --no-follow-desktop --no-builtin-server";
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe_path.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                   nullptr, exe_path.parent_path().c_str(), &si, &pi);
    CHECK(ok != FALSE);
    if (!ok) {
        CloseHandle(stop_evt);
        std::error_code ec;
        std::filesystem::remove_all(temp_dir, ec);
        return;
    }

    // 等待 Worker 管道上线并且 host 就绪
    ServiceStatusSnapshot snap{};
    std::string ipc_err;
    bool online = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (ipc_query_status(pipe_name, snap, 500, ipc_err) && snap.host_ready) {
            online = true;
            break;
        }
        Sleep(100);
    }
    CHECK(online);
    if (online) {
        CHECK(snap.service_running);
        CHECK(snap.enabled);
        CHECK(snap.port != 0);
        CHECK(!snap.device_id.empty());
        CHECK(!snap.access_code.empty());
        CHECK(!snap.cert_fingerprint.empty());
        CHECK(snap.inject_input);
        CHECK(snap.enable_audio);
        CHECK(snap.enable_clipboard);

        // 通过 Named Pipe 动态修改配置
        ServiceStatusSnapshot updated{};
        CHECK(ipc_set_config(pipe_name, true, false, false, false, updated, 4000, ipc_err));
        CHECK(updated.enabled);
        CHECK(!updated.inject_input);
        CHECK(!updated.enable_audio);
        CHECK(!updated.enable_clipboard);

        // 验证已同步持久化到 service.conf
        ServiceConfig persisted{};
        CHECK(load_service_config(dir_utf8, persisted, cfg_err));
        CHECK(!persisted.inject_input);
        CHECK(!persisted.enable_audio);
        CHECK(!persisted.enable_clipboard);

        // 动态修改设备 ID（纯数字 6..32 位）和 8 位校验码
        ServiceStatusSnapshot id_snap{};
        CHECK(ipc_set_identity(pipe_name, "987654321", "abcd1234", id_snap, 4000, ipc_err));
        CHECK(id_snap.device_id == "987654321");
        CHECK(id_snap.access_code == "abcd1234");

        // 断开当前连接命令（即使无连接也应返回 OK）
        CHECK(ipc_disconnect_client(pipe_name, 3000, ipc_err));
    }

    // 触发命名停止事件，验证 Worker 优雅退出
    SetEvent(stop_evt);
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, 8000);
    CHECK(wait_rc == WAIT_OBJECT_0);
    if (wait_rc != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
    } else {
        DWORD exit_code = 999;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CHECK(exit_code == 0);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(stop_evt);

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
}

} // namespace

int main()
{
    test_service_config();
    test_ipc_codec();
    test_scm_readonly_probe();
    test_pipe_server_roundtrip();
    test_worker_process_e2e();

    if (g_failures == 0) {
        std::printf("[PASS] service_ipc_test (all checks passed)\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] service_ipc_test (%d failure(s))\n", g_failures);
    return 1;
}
