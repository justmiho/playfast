// 跨平台客户端服务器账号登录/注册、邮箱验证码发送、被控端托管绑定与同账号实时在线设备长轮询客户端（Windows UI 与 Android JNI 共用）。
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pf::net {

struct ServerAccountAuthResult {
    bool ok = false;

    bool use_tls = true;
    std::string server_host;
    uint16_t https_port = 443;
    uint16_t udp_port = 36881;
    std::string https_address;      // 规范化网关地址（如 "pf.example.com" 或 "http://127.0.0.1:36882"）
    std::string udp_server_address; // "<host>:<udp_port>"

    uint64_t user_id = 0;
    std::string username;
    std::string role;
    std::string session_token;        // Bearer pfs_...
    std::string signal_token;         // 控制端 UDP SignalFrame v3 凭据 pfc_...
    std::string account_e2ee_key_hex; // 64 位小写 hex（32B 客户端本地零知识密钥，仅用 DPAPI/Keystore 加密保存在本地）
    uint32_t effective_max_kbps = 0;

    std::string error_code;
    std::string error_message;
};

struct ServerAccountEnrollInput {
    std::string server_address; // "pf.example.com" 或 "http://127.0.0.1:36882"
    std::string session_token;
    std::string account_e2ee_key_hex;

    std::string device_id;
    std::string host_name;
    std::string os_platform;
    std::string cert_fp_hex;
    std::string owner_secret;
    std::string pubkey_p256_hex;
    std::string enrollment_sig_hex;
    uint64_t timestamp_ms = 0;
};

struct ServerAccountEnrollOutput {
    bool ok = false;
    bool id_reassigned = false;
    std::string assigned_device_id;
    std::string device_signal_token; // 持久被控设备信令凭据 pfc_...
    uint16_t udp_port = 36881;
    std::string udp_server_address;
    std::string error_code;
    std::string error_message;
};

struct ServerAccountDeviceItem {
    std::string device_id;
    std::string host_name;
    std::string os_platform;
    std::string cert_fp_hex;
    std::string unsealed_owner_secret; // 客户端本地用 account_e2ee_key 解封出的 pfo_... 免配对密钥
    bool online = false;
    bool busy = false;
    std::string last_ip;
    uint64_t last_seen_epoch_sec = 0;
};

struct ServerAccountDevicesPollResult {
    bool ok = false;
    bool unauthorized = false;
    uint64_t revision = 0;
    std::vector<ServerAccountDeviceItem> devices;
    std::string error_code;
    std::string error_message;
};

struct ServerPublicInfoResult {
    bool ok = false;
    bool use_tls = true;
    std::string server_host;
    uint16_t https_port = 443;
    uint16_t udp_port = 36881;
    std::string https_address;
    std::string server_version;
    std::string registration_mode; // "invite_only" | "open" | "closed"
    bool email_verification_enabled = false;
    std::string bundle_invite_code;
    std::string error_code;
    std::string error_message;
};

struct ServerSendCodeResult {
    bool ok = false;
    uint32_t cooldown_sec = 60;
    std::string error_code;
    std::string error_message;
};

struct ServerBasicActionResult {
    bool ok = false;
    std::string error_code;
    std::string error_message;
};

ServerPublicInfoResult server_account_probe_public_info(std::string_view raw_server_input);

ServerSendCodeResult server_account_send_email_code(std::string_view raw_server_input, std::string_view email,
                                                    std::string_view invite_code = "");

// 执行登录（is_register=false）或邮箱注册（is_register=true）。
ServerAccountAuthResult server_account_authenticate(std::string_view raw_server_input, bool is_register,
                                                    std::string_view username_or_email, std::string_view password,
                                                    std::string_view invite_code, std::string_view email_code = "");

// 校验已保存的登录会话是否仍然有效，并获取最新的控制端 signal_token 与 UDP 端口。
ServerAccountAuthResult server_account_verify_session(std::string_view server_address, std::string_view session_token,
                                                      std::string_view saved_e2ee_key_hex);

// 绑定当前主机至同账号，并获取无人值守设备信令凭据（pfc_...）。
ServerAccountEnrollOutput server_account_enroll_host(const ServerAccountEnrollInput &in);

// 长轮询获取当前账号下的设备列表与实时在线状态（自动在本地解封 owner_e2ee_seal -> unsealed_owner_secret）。
ServerAccountDevicesPollResult server_account_poll_devices(std::string_view server_address,
                                                           std::string_view session_token,
                                                           std::string_view account_e2ee_key_hex,
                                                           uint64_t since_revision, uint32_t wait_ms);

// 退出登录（可选先解绑本机被控设备 ID）。
void server_account_logout(std::string_view server_address, std::string_view session_token,
                           std::string_view unbind_local_device_id = "");

// 解绑同账号下的指定设备 ID。
bool server_account_unbind_device(std::string_view server_address, std::string_view session_token,
                                  std::string_view device_id);

// 验证当前密码后永久注销当前普通用户账号（管理员账号不可自助注销）。
ServerBasicActionResult server_account_delete_self(std::string_view server_address, std::string_view session_token,
                                                   std::string_view username, std::string_view current_password);

// 将上述结构序列化为 UTF-8 JSON（供 Android JNI jbyteArray 无损跨边界传输）。
std::string server_account_auth_result_to_json(const ServerAccountAuthResult &res);
std::string server_account_poll_result_to_json(const ServerAccountDevicesPollResult &res);
std::string server_public_info_result_to_json(const ServerPublicInfoResult &res);
std::string server_send_code_result_to_json(const ServerSendCodeResult &res);
std::string server_basic_action_result_to_json(const ServerBasicActionResult &res);

} // namespace pf::net
