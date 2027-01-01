// playfast-server 注册式账密、邀请码策略、同账号设备绑定与信令凭据存储引擎。
//
// 安全与架构要点：
//   1. 零外部数据库依赖：内存互斥表 + condition_variable 实时设备状态唤醒 + 原子落盘（data/auth_store.json，权限 0600/DACL）；
//   2. 零知识 E2EE 底线：服务端仅接收客户端 PBKDF2 正交派生的 login_verifier_hex 并再做随机盐 EVP_PBE_scrypt 落盘，
//      永不接触明文密码或 account_e2ee_key；owner_e2ee_seal 在服务端仅为不透明密文块；
//   3. 区分两类 UDP 信令凭据（pfc_<16hex>_<32alnum>）：
//      - controller_session：随控制端登录会话签发，登出/禁用即刻失效；
//      - host_device       ：随被控端设备绑定独立签发，专供无人值守 PlayfastService 在开机锁屏/重启后持久在线。
#pragma once

#include "client/json_lite.h"
#include "net/wan_protocol.h"
#include "smtp_mailer.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pf::srv {

struct AuthPolicy {
    std::string registration_mode = "invite_only"; // "invite_only" | "open" | "closed"
    bool email_verification_enabled = false;       // 是否开启注册邮箱 6 位验证码（可选）
    uint32_t default_max_session_kbps = 20000;     // 0 = 不限速
    uint32_t default_max_devices_per_user = 16;
    uint32_t default_max_concurrent_sessions = 4;
};

struct BootstrapAdminInfo {
    bool created_or_reset = false;
    bool was_reset = false;
    std::string username = "admin";
    std::string plaintext_password; // 仅在首次创建或 --reset-admin-password 时填充用于单次启动横幅打印
    std::string store_file_path;
};

struct InviteRecord {
    std::string code;
    uint32_t max_uses = 1; // 0 = 不限次数
    uint32_t used_count = 0;
    uint64_t expires_at_epoch_sec = 0; // 0 = 永不过期
    uint64_t created_at_epoch_sec = 0;
    std::string created_by;
    std::string note;
    bool revoked = false;
};

struct UserSummary {
    uint64_t user_id = 0;
    std::string username;
    std::string role = "user"; // "admin" | "user"
    bool enabled = true;
    uint32_t max_session_kbps = 0; // 0 = 继承全局 policy.default_max_session_kbps
    uint32_t max_devices = 16;
    uint32_t max_concurrent_sessions = 4;
    uint64_t created_at_epoch_sec = 0;
    uint64_t last_login_epoch_sec = 0;
    uint32_t enrolled_device_count = 0;
    uint32_t online_device_count = 0;
};

struct EnrolledDeviceView {
    std::string device_id;
    uint64_t owner_user_id = 0;
    std::string owner_username;
    std::string host_name;
    std::string os_platform;
    std::string pubkey_p256_hex;
    std::string cert_fp_hex;
    std::string owner_e2ee_seal;
    bool online = false;
    bool busy = false;
    std::string last_ip;
    uint64_t enrolled_at_epoch_sec = 0;
    uint64_t last_seen_epoch_sec = 0;
};

struct AuthSessionResult {
    uint64_t user_id = 0;
    std::string username;
    std::string role;
    std::string session_token;      // HTTPS API Bearer 令牌 (pfs_...)
    std::string signal_token;       // 控制端拨号 UDP SignalFrame v3 凭据 (pfc_<16hex>_<32alnum>)
    uint64_t expires_at_epoch_sec = 0;
    uint32_t effective_max_kbps = 0;
};

struct HostEnrollRequest {
    std::string device_id;
    std::string host_name;
    std::string os_platform;
    std::string pubkey_p256_hex;
    std::string cert_fp_hex;
    uint64_t timestamp_ms = 0;
    std::string enrollment_sig_hex;
    std::string owner_e2ee_seal;
};

struct HostEnrollResult {
    std::string assigned_device_id;
    bool id_reassigned = false;
    std::string device_signal_token; // 被控端持久 UDP SignalFrame v3 凭据 (pfc_<16hex>_<32alnum>)
    uint64_t devices_revision = 0;
};

enum class SignalCredKind : uint8_t {
    controller_session = 1,
    host_device = 2,
};

struct SignalCredAuthInfo {
    uint64_t cred_id = 0;
    SignalCredKind kind = SignalCredKind::controller_session;
    uint64_t user_id = 0;
    std::string username;
    uint32_t effective_max_kbps = 0;
    uint32_t max_concurrent_sessions = 4;
    std::string bound_device_id; // kind == host_device 时非空
    std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> bound_pubkey_p256{};
    pf::net::ServerAuthKeys keys{};
};

class AuthStore {
public:
    using RevokeHook = std::function<void(uint64_t user_id, const std::string &device_id_or_empty)>;
    using ExternalIdClaimedFn = std::function<bool(
        std::string_view device_id, const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256)>;

    AuthStore() = default;

    bool init(const std::string &data_dir, uint32_t initial_default_kbps, bool reset_admin_password,
              const std::string &override_admin_password, BootstrapAdminInfo &out_bootstrap, std::string &error);

    void set_revoke_hook(RevokeHook hook);
    void set_external_id_claimed_check(ExternalIdClaimedFn fn);
    void begin_shutdown();

    // ---- 公共信息、策略与 SMTP 配置 ----
    AuthPolicy get_policy() const;
    bool update_policy(const AuthPolicy &new_policy, std::string &error);

    SmtpSettings get_smtp_settings() const;
    bool update_smtp_settings(const SmtpSettings &new_smtp, bool keep_existing_password, std::string &error);

    // 生成并暂存 6 位邮箱注册验证码（含 60s 冷却与 IP 限频），返回 SMTP 快照供外部无锁发送邮件。
    bool prepare_email_verification_code(std::string_view client_ip, std::string_view raw_email,
                                         std::string_view invite_code, std::string &out_canonical_email,
                                         std::string &out_code6, SmtpSettings &out_smtp, uint32_t &out_cooldown_sec,
                                         std::string &out_err_code, std::string &out_err_msg);
    void rollback_email_verification_code(std::string_view canonical_email);

    // ---- 注册 / 登录 / 会话鉴权 / 改密 ----
    bool register_user(std::string_view client_ip, std::string_view raw_email, std::string_view login_verifier_hex,
                       std::string_view invite_code, std::string_view email_code, AuthSessionResult &out_res,
                       std::string &out_err_code, std::string &out_err_msg);

    bool login_user(std::string_view client_ip, std::string_view raw_username, std::string_view login_verifier_hex,
                    AuthSessionResult &out_res, std::string &out_err_code, std::string &out_err_msg);

    bool authenticate_bearer(std::string_view bearer_token, UserSummary &out_user, std::string &out_signal_token) const;
    bool logout_bearer(std::string_view bearer_token);

    bool change_own_password(uint64_t user_id, std::string_view old_login_verifier_hex,
                             std::string_view new_login_verifier_hex,
                             const std::unordered_map<std::string, std::string> &re_sealed_devices,
                             std::string_view keep_bearer_token, std::string &out_err_code, std::string &out_err_msg);

    bool delete_own_account(uint64_t user_id, std::string_view login_verifier_hex, std::string &out_err_code,
                            std::string &out_err_msg);

    // ---- 同账号设备绑定、长轮询实时监听与解绑 ----
    bool enroll_host_device(uint64_t user_id, const HostEnrollRequest &req, HostEnrollResult &out_res,
                            std::string &out_err_code, std::string &out_err_msg);

    void wait_user_devices_snapshot(uint64_t user_id, uint64_t since_rev, uint32_t wait_ms, uint64_t &out_rev,
                                    std::vector<EnrolledDeviceView> &out_devices) const;

    bool unbind_device(uint64_t requester_user_id, bool requester_is_admin, std::string_view device_id,
                       std::string &out_err_code, std::string &out_err_msg);

    // ---- 信令线程（UDP 0x0E v3）高速鉴权与在线状态回写 ----
    bool lookup_signal_credential(uint64_t cred_id, SignalCredAuthInfo &out_info) const;

    // 检查某个 device_id 是否已被其他公钥绑定（供 SignalingService 或注册分配防碰撞）。
    bool is_device_id_claimed_by_other_pubkey(
        std::string_view device_id,
        const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const;

    // 被控端在 SignalingService 上线、心跳、忙闲变化或超时下线时同步状态并唤醒同账号控制端长轮询！
    void notify_host_online_state(std::string_view device_id, bool online, bool busy, std::string_view observed_ip);

    // ---- 管理后台 CRUD ----
    bool create_invites(const std::string &creator_username, uint32_t count, uint32_t max_uses,
                        uint64_t valid_seconds, const std::string &note, std::vector<InviteRecord> &out_created,
                        std::string &error);
    std::vector<InviteRecord> list_invites() const;
    bool revoke_invite(std::string_view code, std::string &error);
    bool delete_invite(std::string_view code, std::string &error);

    std::vector<UserSummary> list_users() const;
    bool admin_create_user(std::string_view raw_username, std::string_view plaintext_or_empty,
                           std::string_view login_verifier_hex_or_empty, std::string_view role,
                           uint32_t max_session_kbps, uint32_t max_devices, UserSummary &out_user,
                           std::string &out_generated_password, std::string &error);
    bool admin_update_user(uint64_t target_user_id, uint64_t acting_admin_id, const bool *enabled_opt,
                           const std::string *role_opt, const uint32_t *max_kbps_opt, const uint32_t *max_devices_opt,
                           const uint32_t *max_sessions_opt, const std::string *reset_plaintext_pw_opt,
                           std::string &error);
    bool admin_delete_user(uint64_t target_user_id, uint64_t acting_admin_id, std::string &error);
    std::vector<EnrolledDeviceView> list_all_devices() const;

private:
    struct UserRecord {
        uint64_t user_id = 0;
        std::string username;
        std::string role = "user";
        bool enabled = true;
        std::string verifier_salt_hex;
        std::string verifier_scrypt_hex;
        uint32_t max_session_kbps = 0;
        uint32_t max_devices = 16;
        uint32_t max_concurrent_sessions = 4;
        uint64_t created_at_epoch_sec = 0;
        uint64_t last_login_epoch_sec = 0;
        uint64_t devices_rev = 1;
    };

    struct EnrolledDeviceRecord {
        std::string device_id;
        uint64_t owner_user_id = 0;
        std::string host_name;
        std::string os_platform;
        std::string pubkey_p256_hex;
        std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> pubkey_p256{};
        std::string cert_fp_hex;
        std::string owner_e2ee_seal;
        uint64_t device_cred_id = 0;
        uint64_t enrolled_at_epoch_sec = 0;
        uint64_t last_seen_epoch_sec = 0;
        // 以下为运行时内存态（不落盘）
        bool online = false;
        bool busy = false;
        std::string last_ip;
    };

    struct SignalCredentialRecord {
        uint64_t cred_id = 0;
        std::string secret32;
        SignalCredKind kind = SignalCredKind::controller_session;
        uint64_t user_id = 0;
        std::string bound_device_id;
        uint64_t expires_at_epoch_sec = 0; // 0 = 持久设备凭据
        pf::net::ServerAuthKeys cached_keys{};
    };

    struct WebSessionRecord {
        std::string token; // pfs_...
        uint64_t user_id = 0;
        uint64_t signal_cred_id = 0;
        uint64_t created_at_epoch_sec = 0;
        uint64_t expires_at_epoch_sec = 0;
    };

    struct AuthFailBucket {
        uint64_t window_minute = 0;
        uint32_t fails = 0;
    };

    struct PendingEmailCode {
        std::string code6;
        uint64_t expires_at_epoch_sec = 0;
        uint64_t last_sent_epoch_sec = 0;
        uint32_t failed_attempts = 0;
    };

    bool load_locked(std::string &error);
    bool save_locked(std::string &error);
    bool check_auth_rate_limit_locked(std::string_view key, uint64_t epoch_now);
    void record_auth_failure_locked(std::string_view key, uint64_t epoch_now);
    void prune_expired_sessions_locked(uint64_t epoch_now);
    uint64_t allocate_cred_id_locked();
    bool is_id_taken_locked(std::string_view id,
                            const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const;
    std::string allocate_free_device_id_locked(
        const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const;
    bool issue_session_locked(const UserRecord &u, uint64_t epoch_now, AuthSessionResult &out_res);
    void purge_user_locked(uint64_t target_user_id);
    uint32_t effective_kbps_locked(const UserRecord &u) const;
    UserSummary make_user_summary_locked(const UserRecord &u) const;
    EnrolledDeviceView make_device_view_locked(const EnrolledDeviceRecord &d) const;

    mutable std::mutex mu_;
    mutable std::condition_variable devices_cv_;
    bool shutting_down_ = false;

    std::string store_path_;
    AuthPolicy policy_{};
    SmtpSettings smtp_{};
    uint64_t next_user_id_ = 1;

    std::unordered_map<uint64_t, UserRecord> users_by_id_;
    std::unordered_map<std::string, uint64_t> user_id_by_name_;
    std::unordered_map<std::string, InviteRecord> invites_;
    std::unordered_map<std::string, EnrolledDeviceRecord> devices_by_id_;
    std::unordered_map<uint64_t, SignalCredentialRecord> creds_by_id_;
    std::unordered_map<std::string, WebSessionRecord> sessions_by_token_;
    std::unordered_map<std::string, PendingEmailCode> pending_email_codes_;
    mutable std::unordered_map<std::string, AuthFailBucket> auth_fail_buckets_;

    RevokeHook revoke_hook_;
    ExternalIdClaimedFn external_id_claimed_fn_;
};

void log_bootstrap_admin_banner(const BootstrapAdminInfo &info, const std::string &http_bind_ip, uint16_t http_port);

} // namespace pf::srv
