// playfast Windows 服务本地 Named Pipe 控制通道协议与客户端/服务端实现。
//
// 安全模型：
//   - 始终启用 PIPE_REJECT_REMOTE_CLIENTS，绝不接受跨机 SMB 连接；
//   - 默认 DACL 仅允许 LocalSystem (SY)、Administrators (BA) 与本机交互登录用户 (IU) 访问；
//   - 纯单行 UTF-8 key=value 请求-响应，单条上限 4096 字节，带超时保护。
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>

namespace pf::svc {

inline constexpr wchar_t kServiceNameW[] = L"PlayfastService";
inline constexpr wchar_t kServiceDisplayNameW[] = L"Playfast Remote Desktop Service";
inline constexpr wchar_t kServicePipeNameW[] = L"\\\\.\\pipe\\playfast_service_v1";
inline constexpr wchar_t kLocalAgentPipeNameW[] = L"\\\\.\\pipe\\playfast_local_agent_v1";
inline constexpr size_t kMaxIpcLineBytes = 4096;

enum class ServiceInstallState : uint8_t {
    unknown = 0,
    not_installed = 1,
    stopped = 2,
    running = 3,
    start_pending = 4,
    stop_pending = 5,
};

struct ServiceStatusSnapshot {
    bool service_running = false;
    bool enabled = true;
    bool host_ready = false;
    bool connected = false;
    bool inject_input = true;
    bool enable_audio = true;
    bool enable_clipboard = true;
    bool local_input_blocked = false;
    bool signaling_online = false;
    uint16_t port = 0;
    uint32_t active_display_index = 0; // 0-based
    uint32_t display_count = 0;
    uint32_t local_hold_ms = 0;
    uint32_t local_input_remaining_ms = 0;
    uint32_t session_id = 0;
    double fps = 0.0;
    double kbps = 0.0;
    uint64_t inputs_received = 0;
    uint64_t inputs_suppressed = 0;
    std::string peer;
    std::string codec;
    std::string device_id;
    std::string access_code;
    std::string cert_fingerprint;
    std::string desktop_name;
    std::string error_text;
};

// 简单安全的单行值转义（将空白、控制字符、'='、'%' 转为 %XX），避免破坏 key=value 帧。
std::string escape_ipc_value(std::string_view raw);
std::string unescape_ipc_value(std::string_view escaped);

// 状态快照编码/解码（OK ... 格式）。
std::string format_status_response(const ServiceStatusSnapshot &status);
bool parse_status_response(std::string_view line, ServiceStatusSnapshot &out, std::string &err_reason);

// 查询本机 SCM 中 PlayfastService 的安装/运行状态（普通用户只读权限即可调用，无需提权）。
ServiceInstallState query_windows_service_state(const wchar_t *service_name = kServiceNameW);

// 发送单条 Named Pipe 请求并同步读取响应（不含结尾 \n）。
bool send_pipe_request(const std::wstring &pipe_name, std::string_view request_line, std::string &response_line,
                       uint32_t timeout_ms, std::string &error);

// 便捷封装：查询状态 / 更新开关配置 / 修改身份 / 断开当前远端控制者。
bool ipc_query_status(const std::wstring &pipe_name, ServiceStatusSnapshot &out, uint32_t timeout_ms,
                      std::string &error);
bool ipc_set_config(const std::wstring &pipe_name, bool enabled, bool inject_input, bool enable_audio,
                    bool enable_clipboard, ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error,
                    uint32_t local_hold_ms = 0);
bool ipc_set_server(const std::wstring &pipe_name, std::string_view server_address, std::string_view server_key,
                    ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error);
bool ipc_set_identity(const std::wstring &pipe_name, std::string_view device_id, std::string_view access_code,
                      ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error);
bool ipc_disconnect_client(const std::wstring &pipe_name, uint32_t timeout_ms, std::string &error);

struct ServiceEnrollmentPrep {
    std::string device_id;
    std::string cert_fingerprint;
    std::string owner_secret;
    std::string pubkey_p256_hex;
    std::string enrollment_sig_hex;
};

bool ipc_prepare_enrollment(const std::wstring &pipe_name, std::string_view username, uint64_t timestamp_ms,
                            ServiceEnrollmentPrep &out, uint32_t timeout_ms, std::string &error);

// 异步 Overlapped Named Pipe 服务端（单后台线程串行处理请求，stop() 毫秒级响应）。
class ServicePipeServer {
public:
    using Handler = std::function<std::string(std::string_view request_line)>;

    ServicePipeServer() = default;
    ~ServicePipeServer();

    ServicePipeServer(const ServicePipeServer &) = delete;
    ServicePipeServer &operator=(const ServicePipeServer &) = delete;

    // restricted_dacl 为 true 时使用 SYSTEM + Administrators + InteractiveUsers DACL；
    // 测试环境下可设为 false（使用当前进程默认安全描述符）。
    bool start(std::wstring pipe_name, Handler handler, bool restricted_dacl, std::string &error);
    void stop();

    bool running() const { return running_.load(std::memory_order_acquire); }

private:
    void thread_main();

    std::wstring pipe_name_;
    Handler handler_;
    bool restricted_dacl_ = true;
    void *stop_event_ = nullptr; // HANDLE
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace pf::svc
