#include "auth_store.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <aclapi.h>
#else
#  include <sys/stat.h>
#endif

namespace pf::srv {

namespace {

constexpr uint64_t kWebSessionTtlSec = 30ull * 24ull * 3600ull; // 30 天
constexpr uint32_t kMaxAuthFailuresPerMinute = 12;
constexpr uint64_t kEnrollTimestampWindowMs = 300'000ull; // ±5 分钟

uint64_t now_epoch_sec()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    return secs > 0 ? static_cast<uint64_t>(secs) : 0ull;
}

uint64_t now_epoch_ms()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    return ms > 0 ? static_cast<uint64_t>(ms) : 0ull;
}

std::string bytes_to_hex_lower(const uint8_t *data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

bool hex_to_bytes_exact(std::string_view hex, uint8_t *out, size_t expected_len)
{
    if (hex.size() != expected_len * 2) {
        return false;
    }
    auto nib = [](char c, uint8_t &v) -> bool {
        if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0');
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            v = static_cast<uint8_t>(c - 'a' + 10);
            return true;
        }
        if (c >= 'A' && c <= 'F') {
            v = static_cast<uint8_t>(c - 'A' + 10);
            return true;
        }
        return false;
    };
    for (size_t i = 0; i < expected_len; ++i) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        if (!nib(hex[i * 2], hi) || !nib(hex[i * 2 + 1], lo)) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool is_lower_hex_64(std::string_view s)
{
    if (s.size() != 64) {
        return false;
    }
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string ascii_upper_trim(std::string_view s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    std::string out(s.substr(b, e - b));
    for (char &c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

std::string ascii_lower_copy(std::string_view s)
{
    std::string out(s);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool random_base62(size_t count, std::string &out)
{
    static constexpr char kAlpha[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    static constexpr uint8_t kReject = 248; // 62 * 4
    out.clear();
    out.reserve(count);
    uint8_t buf[64];
    while (out.size() < count) {
        if (!pf::net::random_bytes_csprng(buf, sizeof(buf))) {
            return false;
        }
        for (uint8_t b : buf) {
            if (b < kReject) {
                out.push_back(kAlpha[b % 62]);
                if (out.size() == count) {
                    break;
                }
            }
        }
    }
    return true;
}

bool generate_invite_code(std::string &out)
{
    static constexpr char kInviteAlpha[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"; // 32 chars，无 0/O/1/I 易混字符
    uint8_t rnd[8];
    if (!pf::net::random_bytes_csprng(rnd, sizeof(rnd))) {
        return false;
    }
    out = "PFI-";
    for (int i = 0; i < 4; ++i) {
        out.push_back(kInviteAlpha[rnd[i] & 0x1Fu]);
    }
    out.push_back('-');
    for (int i = 4; i < 8; ++i) {
        out.push_back(kInviteAlpha[rnd[i] & 0x1Fu]);
    }
    return true;
}

bool scrypt_hash_verifier(std::string_view login_verifier_hex, std::string_view salt_hex, std::string &out_hash_hex)
{
    const std::string lower_v = ascii_lower_copy(login_verifier_hex);
    uint8_t salt[16]{};
    if (!hex_to_bytes_exact(salt_hex, salt, sizeof(salt))) {
        return false;
    }
    uint8_t derived[32]{};
    if (::EVP_PBE_scrypt(lower_v.data(), lower_v.size(), salt, sizeof(salt), 16384u, 8u, 1u, 64u * 1024u * 1024u,
                         derived, sizeof(derived))
        != 1) {
        return false;
    }
    out_hash_hex = bytes_to_hex_lower(derived, sizeof(derived));
    ::OPENSSL_cleanse(derived, sizeof(derived));
    return true;
}

bool make_scrypt_record(std::string_view login_verifier_hex, std::string &out_salt_hex, std::string &out_hash_hex)
{
    uint8_t salt[16]{};
    if (!pf::net::random_bytes_csprng(salt, sizeof(salt))) {
        return false;
    }
    out_salt_hex = bytes_to_hex_lower(salt, sizeof(salt));
    return scrypt_hash_verifier(login_verifier_hex, out_salt_hex, out_hash_hex);
}

bool verify_scrypt_record(std::string_view login_verifier_hex, std::string_view salt_hex,
                          std::string_view expected_hash_hex)
{
    uint8_t expected[32]{};
    if (!hex_to_bytes_exact(expected_hash_hex, expected, sizeof(expected))) {
        return false;
    }
    std::string computed_hex;
    if (!scrypt_hash_verifier(login_verifier_hex, salt_hex, computed_hex)) {
        return false;
    }
    uint8_t computed[32]{};
    if (!hex_to_bytes_exact(computed_hex, computed, sizeof(computed))) {
        return false;
    }
    const bool match = (::CRYPTO_memcmp(computed, expected, sizeof(expected)) == 0);
    ::OPENSSL_cleanse(computed, sizeof(computed));
    return match;
}

void restrict_store_permissions(const std::filesystem::path &path)
{
#if defined(_WIN32)
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) {
        CloseHandle(token);
        return;
    }
    std::vector<uint8_t> buf(size);
    if (!GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
        CloseHandle(token);
        return;
    }
    CloseHandle(token);

    auto *user = reinterpret_cast<TOKEN_USER *>(buf.data());
    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = GENERIC_ALL;
    ea.grfAccessMode = SET_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = static_cast<LPWCH>(user->User.Sid);

    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &ea, nullptr, &acl) == ERROR_SUCCESS && acl != nullptr) {
        std::wstring wpath = path.wstring();
        SetNamedSecurityInfoW(wpath.data(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl,
                              nullptr);
        LocalFree(acl);
    }
#else
    ::chmod(path.c_str(), 0600);
#endif
}

bool atomic_write_store(const std::filesystem::path &path, const std::string &content, std::string &error)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "failed to create auth_store directory: " + ec.message();
            return false;
        }
    }
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "failed to open temp auth_store file: " + tmp.string();
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            error = "failed to flush temp auth_store file";
            return false;
        }
    }
    restrict_store_permissions(tmp);
#if defined(_WIN32)
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        error = "failed to atomically replace auth_store.json";
        return false;
    }
#else
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        error = "failed to atomically replace auth_store.json: " + ec.message();
        return false;
    }
#endif
    restrict_store_permissions(path);
    return true;
}

bool is_valid_digit_device_id(std::string_view id)
{
    if (id.size() < 9 || id.size() > 12 || id[0] == '0') {
        return false;
    }
    for (char c : id) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

uint64_t json_u64(const pf::json::Value &obj, std::string_view key, uint64_t def = 0)
{
    const auto *v = obj.find(key);
    if (v == nullptr || !v->is_number()) {
        return def;
    }
    const int64_t iv = v->as_int64(static_cast<int64_t>(def));
    return iv >= 0 ? static_cast<uint64_t>(iv) : def;
}

uint32_t json_u32(const pf::json::Value &obj, std::string_view key, uint32_t def = 0)
{
    const uint64_t v = json_u64(obj, key, def);
    return v > 0xFFFFFFFFull ? def : static_cast<uint32_t>(v);
}

std::string json_str(const pf::json::Value &obj, std::string_view key, std::string_view def = "")
{
    const auto *v = obj.find(key);
    return (v != nullptr && v->is_string()) ? v->as_string() : std::string(def);
}

bool json_bool(const pf::json::Value &obj, std::string_view key, bool def = false)
{
    const auto *v = obj.find(key);
    return (v != nullptr && v->is_bool()) ? v->as_bool(def) : def;
}

} // namespace

bool AuthStore::init(const std::string &data_dir, uint32_t initial_default_kbps, bool reset_admin_password,
                     const std::string &override_admin_password, BootstrapAdminInfo &out_bootstrap, std::string &error)
{
    std::lock_guard<std::mutex> lock(mu_);
    shutting_down_ = false;
    out_bootstrap = {};

    const std::filesystem::path dir =
        data_dir.empty() ? std::filesystem::path("data") : std::filesystem::path(data_dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    store_path_ = (dir / "auth_store.json").string();
    out_bootstrap.store_file_path = store_path_;

    policy_ = {};
    policy_.default_max_session_kbps = initial_default_kbps;
    smtp_ = {};
    users_by_id_.clear();
    user_id_by_name_.clear();
    invites_.clear();
    devices_by_id_.clear();
    creds_by_id_.clear();
    sessions_by_token_.clear();
    pending_email_codes_.clear();
    auth_fail_buckets_.clear();
    next_user_id_ = 1;

    if (std::filesystem::exists(store_path_, ec)) {
        if (!load_locked(error)) {
            return false;
        }
    }

    const uint64_t epoch_now = now_epoch_sec();
    prune_expired_sessions_locked(epoch_now);

    uint64_t admin_uid = 0;
    for (const auto &kv : users_by_id_) {
        if (kv.second.username == "admin" || kv.second.role == "admin") {
            admin_uid = kv.first;
            if (kv.second.username == "admin") {
                break;
            }
        }
    }

    if (admin_uid == 0 || reset_admin_password) {
        std::string plain_pw;
        if (!override_admin_password.empty()) {
            if (!pf::net::is_valid_account_password(override_admin_password)) {
                error = "override admin password must be 8..128 bytes without control chars";
                return false;
            }
            plain_pw = override_admin_password;
        } else {
            std::string rnd_tail;
            if (!random_base62(16, rnd_tail)) {
                error = "CSPRNG failed while generating bootstrap admin password";
                return false;
            }
            plain_pw = "pfa_" + rnd_tail;
        }

        std::string verifier_hex;
        std::array<uint8_t, 32> unused_e2ee{};
        if (!pf::net::derive_account_client_keys("admin", plain_pw, verifier_hex, unused_e2ee)) {
            error = "failed to derive bootstrap admin verifier";
            return false;
        }
        ::OPENSSL_cleanse(unused_e2ee.data(), unused_e2ee.size());

        std::string salt_hex;
        std::string scrypt_hex;
        if (!make_scrypt_record(verifier_hex, salt_hex, scrypt_hex)) {
            error = "failed to scrypt-hash bootstrap admin verifier";
            return false;
        }

        if (admin_uid == 0) {
            UserRecord admin{};
            admin.user_id = next_user_id_++;
            admin.username = "admin";
            admin.role = "admin";
            admin.enabled = true;
            admin.verifier_salt_hex = std::move(salt_hex);
            admin.verifier_scrypt_hex = std::move(scrypt_hex);
            admin.max_session_kbps = 0;
            admin.max_devices = 32;
            admin.max_concurrent_sessions = 8;
            admin.created_at_epoch_sec = epoch_now;
            admin_uid = admin.user_id;
            user_id_by_name_[admin.username] = admin.user_id;
            users_by_id_[admin.user_id] = std::move(admin);
            out_bootstrap.created_or_reset = true;
            out_bootstrap.was_reset = false;
        } else {
            UserRecord &admin = users_by_id_[admin_uid];
            admin.enabled = true;
            admin.role = "admin";
            admin.verifier_salt_hex = std::move(salt_hex);
            admin.verifier_scrypt_hex = std::move(scrypt_hex);
            // 清理该管理员旧的登录会话（保留已绑定的无人值守主机设备在线凭据）
            for (auto it = sessions_by_token_.begin(); it != sessions_by_token_.end();) {
                if (it->second.user_id == admin_uid) {
                    creds_by_id_.erase(it->second.signal_cred_id);
                    it = sessions_by_token_.erase(it);
                } else {
                    ++it;
                }
            }
            out_bootstrap.created_or_reset = true;
            out_bootstrap.was_reset = true;
            out_bootstrap.username = admin.username;
        }
        out_bootstrap.plaintext_password = std::move(plain_pw);

        if (!save_locked(error)) {
            return false;
        }
    }

    return true;
}

void AuthStore::set_revoke_hook(RevokeHook hook)
{
    std::lock_guard<std::mutex> lock(mu_);
    revoke_hook_ = std::move(hook);
}

void AuthStore::set_external_id_claimed_check(ExternalIdClaimedFn fn)
{
    std::lock_guard<std::mutex> lock(mu_);
    external_id_claimed_fn_ = std::move(fn);
}

void AuthStore::begin_shutdown()
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        shutting_down_ = true;
    }
    devices_cv_.notify_all();
}

bool AuthStore::load_locked(std::string &error)
{
    std::ifstream in(store_path_, std::ios::binary);
    if (!in) {
        error = "failed to open auth_store.json: " + store_path_;
        return false;
    }
    std::ostringstream oss;
    oss << in.rdbuf();
    pf::json::Value root;
    std::string parse_err;
    if (!pf::json::parse(oss.str(), root, &parse_err) || !root.is_object()) {
        error = "corrupted auth_store.json: " + parse_err;
        return false;
    }

    next_user_id_ = std::max<uint64_t>(1ull, json_u64(root, "next_user_id", 1));
    if (const auto *pol = root.find("policy"); pol != nullptr && pol->is_object()) {
        const std::string mode = json_str(*pol, "registration_mode", "invite_only");
        if (mode == "invite_only" || mode == "open" || mode == "closed") {
            policy_.registration_mode = mode;
        }
        policy_.email_verification_enabled = json_bool(*pol, "email_verification_enabled", false);
        policy_.default_max_session_kbps = json_u32(*pol, "default_max_session_kbps", policy_.default_max_session_kbps);
        policy_.default_max_devices_per_user = std::clamp<uint32_t>(
            json_u32(*pol, "default_max_devices_per_user", 16u), 1u, 1000u);
        policy_.default_max_concurrent_sessions = std::clamp<uint32_t>(
            json_u32(*pol, "default_max_concurrent_sessions", 4u), 1u, 256u);
    }

    if (const auto *sm = root.find("smtp"); sm != nullptr && sm->is_object()) {
        smtp_.host = json_str(*sm, "host", "smtp.gmail.com");
        smtp_.port = static_cast<uint16_t>(std::clamp<uint32_t>(json_u32(*sm, "port", 465u), 1u, 65535u));
        const std::string sec = ascii_lower_copy(json_str(*sm, "security", "smtps"));
        if (sec == "smtps" || sec == "starttls" || sec == "none") {
            smtp_.security = sec;
        }
        smtp_.sender_email = json_str(*sm, "sender_email");
        smtp_.sender_name = json_str(*sm, "sender_name", "Playfast");
        smtp_.username = json_str(*sm, "username");
        smtp_.app_password = json_str(*sm, "app_password");
    }

    if (const auto *users = root.find("users"); users != nullptr && users->is_array()) {
        for (const auto & item : users->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            UserRecord u{};
            u.user_id = json_u64(item, "user_id", 0);
            if (!pf::net::normalize_account_username(json_str(item, "username"), u.username) || u.user_id == 0) {
                continue;
            }
            u.role = (json_str(item, "role", "user") == "admin") ? "admin" : "user";
            u.enabled = json_bool(item, "enabled", true);
            u.verifier_salt_hex = json_str(item, "verifier_salt_hex");
            u.verifier_scrypt_hex = json_str(item, "verifier_scrypt_hex");
            u.max_session_kbps = json_u32(item, "max_session_kbps", 0);
            u.max_devices = std::clamp<uint32_t>(json_u32(item, "max_devices", 16u), 1u, 1000u);
            u.max_concurrent_sessions = std::clamp<uint32_t>(json_u32(item, "max_concurrent_sessions", 4u), 1u, 256u);
            u.created_at_epoch_sec = json_u64(item, "created_at_epoch_sec", 0);
            u.last_login_epoch_sec = json_u64(item, "last_login_epoch_sec", 0);
            u.devices_rev = std::max<uint64_t>(1ull, json_u64(item, "devices_rev", 1));
            if (u.user_id >= next_user_id_) {
                next_user_id_ = u.user_id + 1;
            }
            user_id_by_name_[u.username] = u.user_id;
            users_by_id_[u.user_id] = std::move(u);
        }
    }

    if (const auto *invs = root.find("invites"); invs != nullptr && invs->is_array()) {
        for (const auto &item : invs->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            InviteRecord rec{};
            rec.code = ascii_upper_trim(json_str(item, "code"));
            if (rec.code.empty()) {
                continue;
            }
            rec.max_uses = json_u32(item, "max_uses", 1);
            rec.used_count = json_u32(item, "used_count", 0);
            rec.expires_at_epoch_sec = json_u64(item, "expires_at_epoch_sec", 0);
            rec.created_at_epoch_sec = json_u64(item, "created_at_epoch_sec", 0);
            rec.created_by = json_str(item, "created_by");
            rec.note = json_str(item, "note");
            rec.revoked = json_bool(item, "revoked", false);
            invites_[rec.code] = std::move(rec);
        }
    }

    if (const auto *creds = root.find("credentials"); creds != nullptr && creds->is_array()) {
        for (const auto &item : creds->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            SignalCredentialRecord c{};
            const std::string cid_hex = json_str(item, "cred_id_hex");
            uint8_t cid_bytes[8]{};
            if (!hex_to_bytes_exact(cid_hex, cid_bytes, 8)) {
                continue;
            }
            for (uint8_t b : cid_bytes) {
                c.cred_id = (c.cred_id << 8) | b;
            }
            c.secret32 = json_str(item, "secret32");
            const std::string token = pf::net::format_signal_credential_token(c.cred_id, c.secret32);
            if (c.cred_id == 0 || token.empty() || !pf::net::derive_server_auth_keys(token, c.cached_keys)) {
                continue;
            }
            c.kind = (json_str(item, "kind") == "host_device") ? SignalCredKind::host_device
                                                               : SignalCredKind::controller_session;
            c.user_id = json_u64(item, "user_id", 0);
            c.bound_device_id = json_str(item, "bound_device_id");
            c.expires_at_epoch_sec = json_u64(item, "expires_at_epoch_sec", 0);
            if (users_by_id_.find(c.user_id) == users_by_id_.end()) {
                continue;
            }
            creds_by_id_[c.cred_id] = std::move(c);
        }
    }

    if (const auto *devs = root.find("devices"); devs != nullptr && devs->is_array()) {
        for (const auto &item : devs->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            EnrolledDeviceRecord d{};
            d.device_id = json_str(item, "device_id");
            d.owner_user_id = json_u64(item, "owner_user_id", 0);
            d.host_name = json_str(item, "host_name");
            d.os_platform = json_str(item, "os_platform");
            d.pubkey_p256_hex = ascii_lower_copy(json_str(item, "pubkey_p256_hex"));
            d.cert_fp_hex = ascii_lower_copy(json_str(item, "cert_fp_hex"));
            d.owner_e2ee_seal = ascii_lower_copy(json_str(item, "owner_e2ee_seal"));
            const std::string cid_hex = json_str(item, "device_cred_id_hex");
            uint8_t cid_bytes[8]{};
            if (hex_to_bytes_exact(cid_hex, cid_bytes, 8)) {
                for (uint8_t b : cid_bytes) {
                    d.device_cred_id = (d.device_cred_id << 8) | b;
                }
            }
            d.enrolled_at_epoch_sec = json_u64(item, "enrolled_at_epoch_sec", 0);
            d.last_seen_epoch_sec = json_u64(item, "last_seen_epoch_sec", 0);
            if (!is_valid_digit_device_id(d.device_id)
                || users_by_id_.find(d.owner_user_id) == users_by_id_.end()
                || !hex_to_bytes_exact(d.pubkey_p256_hex, d.pubkey_p256.data(), d.pubkey_p256.size())
                || !is_lower_hex_64(d.cert_fp_hex)) {
                continue;
            }
            devices_by_id_[d.device_id] = std::move(d);
        }
    }

    if (const auto *sess = root.find("sessions"); sess != nullptr && sess->is_array()) {
        for (const auto &item : sess->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            WebSessionRecord s{};
            s.token = json_str(item, "token");
            s.user_id = json_u64(item, "user_id", 0);
            const std::string cid_hex = json_str(item, "signal_cred_id_hex");
            uint8_t cid_bytes[8]{};
            if (!hex_to_bytes_exact(cid_hex, cid_bytes, 8)) {
                continue;
            }
            for (uint8_t b : cid_bytes) {
                s.signal_cred_id = (s.signal_cred_id << 8) | b;
            }
            s.created_at_epoch_sec = json_u64(item, "created_at_epoch_sec", 0);
            s.expires_at_epoch_sec = json_u64(item, "expires_at_epoch_sec", 0);
            if (s.token.size() < 24 || users_by_id_.find(s.user_id) == users_by_id_.end()
                || creds_by_id_.find(s.signal_cred_id) == creds_by_id_.end()) {
                continue;
            }
            sessions_by_token_[s.token] = std::move(s);
        }
    }

    return true;
}

bool AuthStore::save_locked(std::string &error)
{
    auto hex_u64 = [](uint64_t v) {
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
        return std::string(buf);
    };

    pf::json::Object root;
    root["version"] = static_cast<int64_t>(1);
    root["next_user_id"] = static_cast<int64_t>(next_user_id_);

    pf::json::Object pol;
    pol["registration_mode"] = policy_.registration_mode;
    pol["email_verification_enabled"] = policy_.email_verification_enabled;
    pol["default_max_session_kbps"] = static_cast<int64_t>(policy_.default_max_session_kbps);
    pol["default_max_devices_per_user"] = static_cast<int64_t>(policy_.default_max_devices_per_user);
    pol["default_max_concurrent_sessions"] = static_cast<int64_t>(policy_.default_max_concurrent_sessions);
    root["policy"] = std::move(pol);

    pf::json::Object sm;
    sm["host"] = smtp_.host;
    sm["port"] = static_cast<int64_t>(smtp_.port);
    sm["security"] = smtp_.security;
    sm["sender_email"] = smtp_.sender_email;
    sm["sender_name"] = smtp_.sender_name;
    sm["username"] = smtp_.username;
    sm["app_password"] = smtp_.app_password;
    root["smtp"] = std::move(sm);

    pf::json::Array users_arr;
    users_arr.reserve(users_by_id_.size());
    for (const auto &kv : users_by_id_) {
        const UserRecord &u = kv.second;
        pf::json::Object obj;
        obj["user_id"] = static_cast<int64_t>(u.user_id);
        obj["username"] = u.username;
        obj["role"] = u.role;
        obj["enabled"] = u.enabled;
        obj["verifier_salt_hex"] = u.verifier_salt_hex;
        obj["verifier_scrypt_hex"] = u.verifier_scrypt_hex;
        obj["max_session_kbps"] = static_cast<int64_t>(u.max_session_kbps);
        obj["max_devices"] = static_cast<int64_t>(u.max_devices);
        obj["max_concurrent_sessions"] = static_cast<int64_t>(u.max_concurrent_sessions);
        obj["created_at_epoch_sec"] = static_cast<int64_t>(u.created_at_epoch_sec);
        obj["last_login_epoch_sec"] = static_cast<int64_t>(u.last_login_epoch_sec);
        obj["devices_rev"] = static_cast<int64_t>(u.devices_rev);
        users_arr.emplace_back(std::move(obj));
    }
    root["users"] = std::move(users_arr);

    pf::json::Array inv_arr;
    inv_arr.reserve(invites_.size());
    for (const auto &kv : invites_) {
        const InviteRecord &inv = kv.second;
        pf::json::Object obj;
        obj["code"] = inv.code;
        obj["max_uses"] = static_cast<int64_t>(inv.max_uses);
        obj["used_count"] = static_cast<int64_t>(inv.used_count);
        obj["expires_at_epoch_sec"] = static_cast<int64_t>(inv.expires_at_epoch_sec);
        obj["created_at_epoch_sec"] = static_cast<int64_t>(inv.created_at_epoch_sec);
        obj["created_by"] = inv.created_by;
        obj["note"] = inv.note;
        obj["revoked"] = inv.revoked;
        inv_arr.emplace_back(std::move(obj));
    }
    root["invites"] = std::move(inv_arr);

    pf::json::Array creds_arr;
    creds_arr.reserve(creds_by_id_.size());
    for (const auto &kv : creds_by_id_) {
        const SignalCredentialRecord &c = kv.second;
        pf::json::Object obj;
        obj["cred_id_hex"] = hex_u64(c.cred_id);
        obj["secret32"] = c.secret32;
        obj["kind"] = (c.kind == SignalCredKind::host_device) ? "host_device" : "controller_session";
        obj["user_id"] = static_cast<int64_t>(c.user_id);
        obj["bound_device_id"] = c.bound_device_id;
        obj["expires_at_epoch_sec"] = static_cast<int64_t>(c.expires_at_epoch_sec);
        creds_arr.emplace_back(std::move(obj));
    }
    root["credentials"] = std::move(creds_arr);

    pf::json::Array dev_arr;
    dev_arr.reserve(devices_by_id_.size());
    for (const auto &kv : devices_by_id_) {
        const EnrolledDeviceRecord &d = kv.second;
        pf::json::Object obj;
        obj["device_id"] = d.device_id;
        obj["owner_user_id"] = static_cast<int64_t>(d.owner_user_id);
        obj["host_name"] = d.host_name;
        obj["os_platform"] = d.os_platform;
        obj["pubkey_p256_hex"] = d.pubkey_p256_hex;
        obj["cert_fp_hex"] = d.cert_fp_hex;
        obj["owner_e2ee_seal"] = d.owner_e2ee_seal;
        obj["device_cred_id_hex"] = hex_u64(d.device_cred_id);
        obj["enrolled_at_epoch_sec"] = static_cast<int64_t>(d.enrolled_at_epoch_sec);
        obj["last_seen_epoch_sec"] = static_cast<int64_t>(d.last_seen_epoch_sec);
        dev_arr.emplace_back(std::move(obj));
    }
    root["devices"] = std::move(dev_arr);

    pf::json::Array sess_arr;
    sess_arr.reserve(sessions_by_token_.size());
    for (const auto &kv : sessions_by_token_) {
        const WebSessionRecord &s = kv.second;
        pf::json::Object obj;
        obj["token"] = s.token;
        obj["user_id"] = static_cast<int64_t>(s.user_id);
        obj["signal_cred_id_hex"] = hex_u64(s.signal_cred_id);
        obj["created_at_epoch_sec"] = static_cast<int64_t>(s.created_at_epoch_sec);
        obj["expires_at_epoch_sec"] = static_cast<int64_t>(s.expires_at_epoch_sec);
        sess_arr.emplace_back(std::move(obj));
    }
    root["sessions"] = std::move(sess_arr);

    const std::string serialized = pf::json::stringify(pf::json::Value(std::move(root)), true) + "\n";
    return atomic_write_store(store_path_, serialized, error);
}

bool AuthStore::check_auth_rate_limit_locked(std::string_view key, uint64_t epoch_now)
{
    if (auth_fail_buckets_.size() > 4096) {
        auth_fail_buckets_.clear();
    }
    const uint64_t minute = epoch_now / 60ull;
    const auto it = auth_fail_buckets_.find(std::string(key));
    if (it == auth_fail_buckets_.end() || it->second.window_minute != minute) {
        return true;
    }
    return it->second.fails < kMaxAuthFailuresPerMinute;
}

void AuthStore::record_auth_failure_locked(std::string_view key, uint64_t epoch_now)
{
    const uint64_t minute = epoch_now / 60ull;
    AuthFailBucket &b = auth_fail_buckets_[std::string(key)];
    if (b.window_minute != minute) {
        b.window_minute = minute;
        b.fails = 1;
    } else {
        ++b.fails;
    }
}

void AuthStore::prune_expired_sessions_locked(uint64_t epoch_now)
{
    for (auto it = sessions_by_token_.begin(); it != sessions_by_token_.end();) {
        if (it->second.expires_at_epoch_sec > 0 && epoch_now > it->second.expires_at_epoch_sec) {
            creds_by_id_.erase(it->second.signal_cred_id);
            it = sessions_by_token_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = creds_by_id_.begin(); it != creds_by_id_.end();) {
        if (it->second.expires_at_epoch_sec > 0 && epoch_now > it->second.expires_at_epoch_sec) {
            it = creds_by_id_.erase(it);
        } else {
            ++it;
        }
    }
}

uint64_t AuthStore::allocate_cred_id_locked()
{
    for (int attempt = 0; attempt < 128; ++attempt) {
        uint8_t rnd[8]{};
        if (!pf::net::random_bytes_csprng(rnd, sizeof(rnd))) {
            return 0;
        }
        uint64_t cid = 0;
        for (uint8_t b : rnd) {
            cid = (cid << 8) | b;
        }
        if (cid != 0 && creds_by_id_.find(cid) == creds_by_id_.end()) {
            return cid;
        }
    }
    return 0;
}

bool AuthStore::is_id_taken_locked(
    std::string_view id, const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const
{
    auto it = devices_by_id_.find(std::string(id));
    if (it != devices_by_id_.end() && it->second.pubkey_p256 != pubkey_p256) {
        return true;
    }
    if (external_id_claimed_fn_ && external_id_claimed_fn_(id, pubkey_p256)) {
        return true;
    }
    return false;
}

std::string AuthStore::allocate_free_device_id_locked(
    const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const
{
    for (int attempt = 0; attempt < 256; ++attempt) {
        uint8_t rnd[8]{};
        pf::net::random_bytes_csprng(rnd, sizeof(rnd));
        uint64_t val = 0;
        for (uint8_t b : rnd) {
            val = (val << 8) | b;
        }
        char buf[16];
        if (attempt < 128) {
            const unsigned n = static_cast<unsigned>(100000000u + (val % 900000000u));
            std::snprintf(buf, sizeof(buf), "%09u", n);
        } else {
            const unsigned long long n = 100000000000ull + (val % 900000000000ull);
            std::snprintf(buf, sizeof(buf), "%012llu", n);
        }
        if (!is_id_taken_locked(buf, pubkey_p256)) {
            return buf;
        }
    }
    return "999999999999";
}

uint32_t AuthStore::effective_kbps_locked(const UserRecord &u) const
{
    return u.max_session_kbps != 0 ? u.max_session_kbps : policy_.default_max_session_kbps;
}

bool AuthStore::issue_session_locked(const UserRecord &u, uint64_t epoch_now, AuthSessionResult &out_res)
{
    prune_expired_sessions_locked(epoch_now);

    std::string sess_rand;
    std::string secret32;
    const uint64_t cid = allocate_cred_id_locked();
    if (cid == 0 || !random_base62(48, sess_rand) || !pf::net::generate_signal_credential_secret(secret32)) {
        return false;
    }

    const std::string sig_token = pf::net::format_signal_credential_token(cid, secret32);
    SignalCredentialRecord cred{};
    cred.cred_id = cid;
    cred.secret32 = std::move(secret32);
    cred.kind = SignalCredKind::controller_session;
    cred.user_id = u.user_id;
    cred.expires_at_epoch_sec = epoch_now + kWebSessionTtlSec;
    if (!pf::net::derive_server_auth_keys(sig_token, cred.cached_keys)) {
        return false;
    }

    WebSessionRecord sess{};
    sess.token = "pfs_" + sess_rand;
    sess.user_id = u.user_id;
    sess.signal_cred_id = cid;
    sess.created_at_epoch_sec = epoch_now;
    sess.expires_at_epoch_sec = cred.expires_at_epoch_sec;

    out_res.user_id = u.user_id;
    out_res.username = u.username;
    out_res.role = u.role;
    out_res.session_token = sess.token;
    out_res.signal_token = sig_token;
    out_res.expires_at_epoch_sec = sess.expires_at_epoch_sec;
    out_res.effective_max_kbps = effective_kbps_locked(u);

    creds_by_id_[cid] = std::move(cred);
    sessions_by_token_[sess.token] = std::move(sess);
    return true;
}

UserSummary AuthStore::make_user_summary_locked(const UserRecord &u) const
{
    UserSummary s{};
    s.user_id = u.user_id;
    s.username = u.username;
    s.role = u.role;
    s.enabled = u.enabled;
    s.max_session_kbps = u.max_session_kbps;
    s.max_devices = u.max_devices;
    s.max_concurrent_sessions = u.max_concurrent_sessions;
    s.created_at_epoch_sec = u.created_at_epoch_sec;
    s.last_login_epoch_sec = u.last_login_epoch_sec;
    for (const auto &dkv : devices_by_id_) {
        if (dkv.second.owner_user_id == u.user_id) {
            ++s.enrolled_device_count;
            if (dkv.second.online) {
                ++s.online_device_count;
            }
        }
    }
    return s;
}

EnrolledDeviceView AuthStore::make_device_view_locked(const EnrolledDeviceRecord &d) const
{
    EnrolledDeviceView v{};
    v.device_id = d.device_id;
    v.owner_user_id = d.owner_user_id;
    if (auto uit = users_by_id_.find(d.owner_user_id); uit != users_by_id_.end()) {
        v.owner_username = uit->second.username;
    }
    v.host_name = d.host_name;
    v.os_platform = d.os_platform;
    v.pubkey_p256_hex = d.pubkey_p256_hex;
    v.cert_fp_hex = d.cert_fp_hex;
    v.owner_e2ee_seal = d.owner_e2ee_seal;
    v.online = d.online;
    v.busy = d.busy;
    v.last_ip = d.last_ip;
    v.enrolled_at_epoch_sec = d.enrolled_at_epoch_sec;
    v.last_seen_epoch_sec = d.last_seen_epoch_sec;
    return v;
}

AuthPolicy AuthStore::get_policy() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return policy_;
}

bool AuthStore::update_policy(const AuthPolicy &new_policy, std::string &error)
{
    if (new_policy.registration_mode != "invite_only" && new_policy.registration_mode != "open"
        && new_policy.registration_mode != "closed") {
        error = "registration_mode must be invite_only, open, or closed";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (new_policy.email_verification_enabled && !smtp_.is_configured()) {
        error = "请先在邮件服务配置中保存发件邮箱与应用专用密码，再开启注册邮箱验证码";
        return false;
    }
    policy_.registration_mode = new_policy.registration_mode;
    policy_.email_verification_enabled = new_policy.email_verification_enabled;
    policy_.default_max_session_kbps = std::min<uint32_t>(new_policy.default_max_session_kbps, 10'000'000u);
    policy_.default_max_devices_per_user = std::clamp<uint32_t>(new_policy.default_max_devices_per_user, 1u, 1000u);
    policy_.default_max_concurrent_sessions =
        std::clamp<uint32_t>(new_policy.default_max_concurrent_sessions, 1u, 256u);
    return save_locked(error);
}

SmtpSettings AuthStore::get_smtp_settings() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return smtp_;
}

bool AuthStore::update_smtp_settings(const SmtpSettings &new_smtp, bool keep_existing_password, std::string &error)
{
    std::string sec = ascii_lower_copy(new_smtp.security);
    if (sec.empty()) {
        sec = (new_smtp.port == 587) ? "starttls" : "smtps";
    }
    if (sec != "smtps" && sec != "starttls" && sec != "none") {
        error = "SMTP 加密方式需为 smtps 或 starttls";
        return false;
    }
    if (sec == "none" && new_smtp.host != "127.0.0.1" && new_smtp.host != "::1" && new_smtp.host != "localhost") {
        error = "非加密 SMTP 仅允许用于本机 127.0.0.1 测试";
        return false;
    }
    std::string clean_sender;
    if (!new_smtp.sender_email.empty() && !pf::net::is_valid_account_email(new_smtp.sender_email, clean_sender)) {
        error = "发件邮箱格式无效";
        return false;
    }
    if (new_smtp.host.empty() || new_smtp.port == 0) {
        error = "SMTP 服务器地址与端口不能为空";
        return false;
    }

    std::lock_guard<std::mutex> lock(mu_);
    smtp_.host = new_smtp.host;
    smtp_.port = new_smtp.port;
    smtp_.security = sec;
    smtp_.sender_email = clean_sender;
    smtp_.sender_name = new_smtp.sender_name.empty() ? "Playfast" : new_smtp.sender_name;
    smtp_.username = new_smtp.username;
    if (!keep_existing_password || !new_smtp.app_password.empty()) {
        smtp_.app_password = new_smtp.app_password;
    }
    if (policy_.email_verification_enabled && !smtp_.is_configured()) {
        policy_.email_verification_enabled = false;
    }
    return save_locked(error);
}

bool AuthStore::prepare_email_verification_code(std::string_view client_ip, std::string_view raw_email,
                                                std::string_view invite_code, std::string &out_canonical_email,
                                                std::string &out_code6, SmtpSettings &out_smtp,
                                                uint32_t &out_cooldown_sec, std::string &out_err_code,
                                                std::string &out_err_msg)
{
    out_cooldown_sec = 60;
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t epoch_now = now_epoch_sec();

    for (auto it = pending_email_codes_.begin(); it != pending_email_codes_.end();) {
        if (epoch_now > it->second.expires_at_epoch_sec + 60ull) {
            it = pending_email_codes_.erase(it);
        } else {
            ++it;
        }
    }

    if (policy_.registration_mode == "closed") {
        out_err_code = "registration_closed";
        out_err_msg = "当前服务器已关闭新用户注册";
        return false;
    }
    if (!smtp_.is_configured()) {
        out_err_code = "smtp_not_configured";
        out_err_msg = "服务器尚未配置发件邮箱，请联系管理员";
        return false;
    }
    if (!pf::net::is_valid_account_email(raw_email, out_canonical_email)) {
        out_err_code = "invalid_email";
        out_err_msg = "请输入有效的邮箱地址";
        return false;
    }
    if (user_id_by_name_.find(out_canonical_email) != user_id_by_name_.end()) {
        out_err_code = "username_taken";
        out_err_msg = "该邮箱已被注册，请直接登录";
        return false;
    }

    if (policy_.registration_mode == "invite_only" && !invite_code.empty()) {
        const std::string norm_code = ascii_upper_trim(invite_code);
        auto iit = invites_.find(norm_code);
        if (!norm_code.empty()
            && (iit == invites_.end() || iit->second.revoked
                || (iit->second.expires_at_epoch_sec > 0 && epoch_now > iit->second.expires_at_epoch_sec)
                || (iit->second.max_uses > 0 && iit->second.used_count >= iit->second.max_uses))) {
            out_err_code = "invalid_invite_code";
            out_err_msg = "邀请码无效、已过期或已达使用上限";
            return false;
        }
    }

    const std::string rl_ip = "mail_ip:" + std::string(client_ip);
    if (!check_auth_rate_limit_locked(rl_ip, epoch_now)) {
        out_err_code = "rate_limited";
        out_err_msg = "请求过于频繁，请稍后再试";
        return false;
    }

    if (auto pit = pending_email_codes_.find(out_canonical_email); pit != pending_email_codes_.end()) {
        if (pit->second.last_sent_epoch_sec + 60ull > epoch_now) {
            out_cooldown_sec = static_cast<uint32_t>((pit->second.last_sent_epoch_sec + 60ull) - epoch_now);
            out_err_code = "rate_limited";
            out_err_msg = "验证码发送过于频繁，请等待 " + std::to_string(out_cooldown_sec) + " 秒后再试";
            return false;
        }
    }

    uint8_t rnd[4]{};
    if (!pf::net::random_bytes_csprng(rnd, sizeof(rnd)) || pending_email_codes_.size() >= 8192u) {
        out_err_code = "internal_error";
        out_err_msg = "生成验证码失败，请稍后重试";
        return false;
    }
    const uint32_t val = (static_cast<uint32_t>(rnd[0]) << 24) | (static_cast<uint32_t>(rnd[1]) << 16)
        | (static_cast<uint32_t>(rnd[2]) << 8) | static_cast<uint32_t>(rnd[3]);
    char code_buf[8]{};
    std::snprintf(code_buf, sizeof(code_buf), "%06u", static_cast<unsigned>(val % 1000000u));
    out_code6 = code_buf;

    // 每次发信计 3 点限额（每分钟单 IP 最多触发 4 次发信，对应 kMaxAuthFailuresPerMinute = 12）
    record_auth_failure_locked(rl_ip, epoch_now);
    record_auth_failure_locked(rl_ip, epoch_now);
    record_auth_failure_locked(rl_ip, epoch_now);

    PendingEmailCode rec{};
    rec.code6 = out_code6;
    rec.last_sent_epoch_sec = epoch_now;
    rec.expires_at_epoch_sec = epoch_now + 300ull; // 5 分钟有效
    rec.failed_attempts = 0;
    pending_email_codes_[out_canonical_email] = std::move(rec);

    out_smtp = smtp_;
    return true;
}

void AuthStore::rollback_email_verification_code(std::string_view canonical_email)
{
    std::lock_guard<std::mutex> lock(mu_);
    pending_email_codes_.erase(std::string(canonical_email));
}

bool AuthStore::register_user(std::string_view client_ip, std::string_view raw_email,
                              std::string_view login_verifier_hex, std::string_view invite_code,
                              std::string_view email_code, AuthSessionResult &out_res, std::string &out_err_code,
                              std::string &out_err_msg)
{
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t epoch_now = now_epoch_sec();
    const std::string rl_key = "reg:" + std::string(client_ip);
    if (!check_auth_rate_limit_locked(rl_key, epoch_now)) {
        out_err_code = "rate_limited";
        out_err_msg = "尝试过于频繁，请稍后再试";
        return false;
    }

    if (policy_.registration_mode == "closed") {
        out_err_code = "registration_closed";
        out_err_msg = "当前服务器已关闭新用户注册，请联系管理员";
        return false;
    }

    std::string canonical_user;
    if (!pf::net::is_valid_account_email(raw_email, canonical_user)) {
        out_err_code = "invalid_email";
        out_err_msg = "请输入有效的邮箱地址";
        return false;
    }
    if (!is_lower_hex_64(login_verifier_hex)) {
        out_err_code = "invalid_verifier";
        out_err_msg = "密码验证摘要格式无效";
        return false;
    }
    if (user_id_by_name_.find(canonical_user) != user_id_by_name_.end()) {
        record_auth_failure_locked(rl_key, epoch_now);
        out_err_code = "username_taken";
        out_err_msg = "该邮箱已被注册，请直接登录";
        return false;
    }

    if (policy_.email_verification_enabled) {
        std::string trimmed_code = ascii_upper_trim(email_code);
        if (trimmed_code.size() != 6) {
            out_err_code = "email_code_required";
            out_err_msg = "请输入 6 位邮箱验证码";
            return false;
        }
        auto pit = pending_email_codes_.find(canonical_user);
        if (pit == pending_email_codes_.end() || epoch_now > pit->second.expires_at_epoch_sec) {
            if (pit != pending_email_codes_.end()) {
                pending_email_codes_.erase(pit);
            }
            record_auth_failure_locked(rl_key, epoch_now);
            out_err_code = "invalid_email_code";
            out_err_msg = "邮箱验证码已过期或尚未获取，请重新获取";
            return false;
        }
        if (pit->second.code6.size() != 6
            || ::CRYPTO_memcmp(pit->second.code6.data(), trimmed_code.data(), 6) != 0) {
            record_auth_failure_locked(rl_key, epoch_now);
            if (++pit->second.failed_attempts >= 5) {
                pending_email_codes_.erase(pit);
                out_err_code = "invalid_email_code";
                out_err_msg = "验证码连续错误次数过多，请重新获取";
            } else {
                out_err_code = "invalid_email_code";
                out_err_msg = "邮箱验证码不正确";
            }
            return false;
        }
    }

    InviteRecord *matched_invite = nullptr;
    if (policy_.registration_mode == "invite_only") {
        const std::string norm_code = ascii_upper_trim(invite_code);
        if (norm_code.empty()) {
            out_err_code = "invite_required";
            out_err_msg = "当前服务器需要填写邀请码才能注册";
            return false;
        }
        auto iit = invites_.find(norm_code);
        if (iit == invites_.end() || iit->second.revoked
            || (iit->second.expires_at_epoch_sec > 0 && epoch_now > iit->second.expires_at_epoch_sec)
            || (iit->second.max_uses > 0 && iit->second.used_count >= iit->second.max_uses)) {
            record_auth_failure_locked(rl_key, epoch_now);
            out_err_code = "invalid_invite_code";
            out_err_msg = "邀请码无效、已过期或已达使用上限";
            return false;
        }
        matched_invite = &iit->second;
    }

    pending_email_codes_.erase(canonical_user);

    UserRecord u{};
    u.user_id = next_user_id_++;
    u.username = canonical_user;
    u.role = "user";
    u.enabled = true;
    if (!make_scrypt_record(login_verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
        out_err_code = "internal_error";
        out_err_msg = "密码派生失败";
        return false;
    }
    u.max_session_kbps = 0;
    u.max_devices = policy_.default_max_devices_per_user;
    u.max_concurrent_sessions = policy_.default_max_concurrent_sessions;
    u.created_at_epoch_sec = epoch_now;
    u.last_login_epoch_sec = epoch_now;

    if (matched_invite != nullptr) {
        ++matched_invite->used_count;
    }
    user_id_by_name_[u.username] = u.user_id;
    users_by_id_[u.user_id] = u;

    if (!issue_session_locked(users_by_id_[u.user_id], epoch_now, out_res)) {
        out_err_code = "internal_error";
        out_err_msg = "签发会话凭据失败";
        return false;
    }

    std::string save_err;
    if (!save_locked(save_err)) {
        out_err_code = "storage_error";
        out_err_msg = "保存用户数据失败";
        return false;
    }
    return true;
}

bool AuthStore::login_user(std::string_view client_ip, std::string_view raw_username,
                           std::string_view login_verifier_hex, AuthSessionResult &out_res, std::string &out_err_code,
                           std::string &out_err_msg)
{
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t epoch_now = now_epoch_sec();

    std::string canonical_user;
    if (!pf::net::normalize_account_username(raw_username, canonical_user) || !is_lower_hex_64(login_verifier_hex)) {
        out_err_code = "invalid_credentials";
        out_err_msg = "用户名或密码错误";
        return false;
    }

    const std::string rl_key_ip = "login_ip:" + std::string(client_ip);
    const std::string rl_key_user = "login_u:" + canonical_user + ":" + std::string(client_ip);
    if (!check_auth_rate_limit_locked(rl_key_ip, epoch_now)
        || !check_auth_rate_limit_locked(rl_key_user, epoch_now)) {
        out_err_code = "rate_limited";
        out_err_msg = "登录失败次数过多，请等待 1 分钟后再试";
        return false;
    }

    auto uit = user_id_by_name_.find(canonical_user);
    if (uit == user_id_by_name_.end()) {
        record_auth_failure_locked(rl_key_ip, epoch_now);
        record_auth_failure_locked(rl_key_user, epoch_now);
        out_err_code = "invalid_credentials";
        out_err_msg = "用户名或密码错误";
        return false;
    }

    UserRecord &u = users_by_id_[uit->second];
    if (!verify_scrypt_record(login_verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
        record_auth_failure_locked(rl_key_ip, epoch_now);
        record_auth_failure_locked(rl_key_user, epoch_now);
        out_err_code = "invalid_credentials";
        out_err_msg = "用户名或密码错误";
        return false;
    }
    if (!u.enabled) {
        out_err_code = "account_disabled";
        out_err_msg = "该账号已被管理员禁用";
        return false;
    }

    u.last_login_epoch_sec = epoch_now;
    if (!issue_session_locked(u, epoch_now, out_res)) {
        out_err_code = "internal_error";
        out_err_msg = "签发登录令牌失败";
        return false;
    }

    std::string save_err;
    save_locked(save_err);
    return true;
}

bool AuthStore::authenticate_bearer(std::string_view bearer_token, UserSummary &out_user,
                                    std::string &out_signal_token) const
{
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t epoch_now = now_epoch_sec();
    auto sit = sessions_by_token_.find(std::string(bearer_token));
    if (sit == sessions_by_token_.end()) {
        return false;
    }
    if (sit->second.expires_at_epoch_sec > 0 && epoch_now > sit->second.expires_at_epoch_sec) {
        return false;
    }
    auto uit = users_by_id_.find(sit->second.user_id);
    if (uit == users_by_id_.end() || !uit->second.enabled) {
        return false;
    }
    auto cit = creds_by_id_.find(sit->second.signal_cred_id);
    if (cit == creds_by_id_.end()) {
        return false;
    }
    out_user = make_user_summary_locked(uit->second);
    out_signal_token = pf::net::format_signal_credential_token(cit->second.cred_id, cit->second.secret32);
    return true;
}

bool AuthStore::logout_bearer(std::string_view bearer_token)
{
    std::lock_guard<std::mutex> lock(mu_);
    auto sit = sessions_by_token_.find(std::string(bearer_token));
    if (sit == sessions_by_token_.end()) {
        return false;
    }
    creds_by_id_.erase(sit->second.signal_cred_id);
    sessions_by_token_.erase(sit);
    std::string save_err;
    save_locked(save_err);
    return true;
}

bool AuthStore::change_own_password(uint64_t user_id, std::string_view old_login_verifier_hex,
                                    std::string_view new_login_verifier_hex,
                                    const std::unordered_map<std::string, std::string> &re_sealed_devices,
                                    std::string_view keep_bearer_token, std::string &out_err_code,
                                    std::string &out_err_msg)
{
    std::lock_guard<std::mutex> lock(mu_);
    auto uit = users_by_id_.find(user_id);
    if (uit == users_by_id_.end() || !uit->second.enabled) {
        out_err_code = "unauthorized";
        out_err_msg = "账号状态无效";
        return false;
    }
    if (!is_lower_hex_64(old_login_verifier_hex) || !is_lower_hex_64(new_login_verifier_hex)) {
        out_err_code = "invalid_verifier";
        out_err_msg = "密码验证摘要格式无效";
        return false;
    }
    UserRecord &u = uit->second;
    if (!verify_scrypt_record(old_login_verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
        out_err_code = "invalid_old_password";
        out_err_msg = "原密码错误";
        return false;
    }
    if (!make_scrypt_record(new_login_verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
        out_err_code = "internal_error";
        out_err_msg = "新密码哈希计算失败";
        return false;
    }

    bool updated_seals = false;
    for (const auto &kv : re_sealed_devices) {
        auto dit = devices_by_id_.find(kv.first);
        if (dit != devices_by_id_.end() && dit->second.owner_user_id == user_id) {
            dit->second.owner_e2ee_seal = ascii_lower_copy(kv.second);
            updated_seals = true;
        }
    }
    if (updated_seals) {
        ++u.devices_rev;
    }

    for (auto it = sessions_by_token_.begin(); it != sessions_by_token_.end();) {
        if (it->second.user_id == user_id && it->first != keep_bearer_token) {
            creds_by_id_.erase(it->second.signal_cred_id);
            it = sessions_by_token_.erase(it);
        } else {
            ++it;
        }
    }

    std::string save_err;
    save_locked(save_err);
    if (updated_seals) {
        devices_cv_.notify_all();
    }
    return true;
}

void AuthStore::purge_user_locked(uint64_t target_user_id)
{
    auto uit = users_by_id_.find(target_user_id);
    if (uit == users_by_id_.end()) {
        return;
    }
    for (auto dit = devices_by_id_.begin(); dit != devices_by_id_.end();) {
        if (dit->second.owner_user_id == target_user_id) {
            if (dit->second.device_cred_id != 0) {
                creds_by_id_.erase(dit->second.device_cred_id);
            }
            dit = devices_by_id_.erase(dit);
        } else {
            ++dit;
        }
    }
    for (auto sit = sessions_by_token_.begin(); sit != sessions_by_token_.end();) {
        if (sit->second.user_id == target_user_id) {
            creds_by_id_.erase(sit->second.signal_cred_id);
            sit = sessions_by_token_.erase(sit);
        } else {
            ++sit;
        }
    }
    for (auto cit = creds_by_id_.begin(); cit != creds_by_id_.end();) {
        if (cit->second.user_id == target_user_id) {
            cit = creds_by_id_.erase(cit);
        } else {
            ++cit;
        }
    }
    pending_email_codes_.erase(uit->second.username);
    user_id_by_name_.erase(uit->second.username);
    users_by_id_.erase(uit);
}

bool AuthStore::delete_own_account(uint64_t user_id, std::string_view login_verifier_hex, std::string &out_err_code,
                                   std::string &out_err_msg)
{
    RevokeHook hook_copy;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto uit = users_by_id_.find(user_id);
        if (uit == users_by_id_.end() || !uit->second.enabled) {
            out_err_code = "unauthorized";
            out_err_msg = "账号状态无效";
            return false;
        }
        const UserRecord &u = uit->second;
        if (u.role == "admin" || u.username == "admin") {
            out_err_code = "admin_protected";
            out_err_msg = "管理员账号不可自助注销";
            return false;
        }
        if (!is_lower_hex_64(login_verifier_hex)) {
            out_err_code = "invalid_verifier";
            out_err_msg = "密码验证摘要格式无效";
            return false;
        }
        if (!verify_scrypt_record(login_verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
            out_err_code = "invalid_password";
            out_err_msg = "当前密码错误";
            return false;
        }

        purge_user_locked(user_id);
        std::string save_err;
        if (!save_locked(save_err)) {
            out_err_code = "storage_error";
            out_err_msg = "保存用户数据失败";
            return false;
        }
        hook_copy = revoke_hook_;
    }

    devices_cv_.notify_all();
    if (hook_copy) {
        hook_copy(user_id, "");
    }
    return true;
}

bool AuthStore::enroll_host_device(uint64_t user_id, const HostEnrollRequest &req, HostEnrollResult &out_res,
                                   std::string &out_err_code, std::string &out_err_msg)
{
    out_res = {};
    std::lock_guard<std::mutex> lock(mu_);
    auto uit = users_by_id_.find(user_id);
    if (uit == users_by_id_.end() || !uit->second.enabled) {
        out_err_code = "unauthorized";
        out_err_msg = "用户不存在或已禁用";
        return false;
    }
    UserRecord &u = uit->second;

    if (!is_valid_digit_device_id(req.device_id)) {
        out_err_code = "invalid_device_id";
        out_err_msg = "设备控制码格式无效";
        return false;
    }
    std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> pubkey_bin{};
    if (!hex_to_bytes_exact(req.pubkey_p256_hex, pubkey_bin.data(), pubkey_bin.size())
        || !is_lower_hex_64(req.cert_fp_hex)) {
        out_err_code = "invalid_device_identity";
        out_err_msg = "设备身份公钥或证书指纹格式无效";
        return false;
    }

    const uint64_t server_ms = now_epoch_ms();
    const uint64_t diff_ms =
        server_ms > req.timestamp_ms ? (server_ms - req.timestamp_ms) : (req.timestamp_ms - server_ms);
    if (diff_ms > kEnrollTimestampWindowMs) {
        out_err_code = "clock_skew_too_large";
        out_err_msg = "设备系统时间与服务器偏差超过 5 分钟，请校准系统时钟后重试";
        return false;
    }
    if (!pf::net::verify_host_enrollment_proof(u.username, req.device_id, req.cert_fp_hex, req.timestamp_ms,
                                               req.pubkey_p256_hex, req.enrollment_sig_hex)) {
        out_err_code = "invalid_enrollment_proof";
        out_err_msg = "设备私钥签名校验失败";
        return false;
    }

    const std::string lower_pub = ascii_lower_copy(req.pubkey_p256_hex);
    const std::string lower_fp = ascii_lower_copy(req.cert_fp_hex);
    const uint64_t epoch_now = now_epoch_sec();

    // 1. 检查同一台物理机器（同 ECDSA P-256 公钥）是否已绑定过
    std::string existing_id_for_pubkey;
    for (const auto &kv : devices_by_id_) {
        if (kv.second.pubkey_p256 == pubkey_bin) {
            existing_id_for_pubkey = kv.first;
            break;
        }
    }

    if (!existing_id_for_pubkey.empty()) {
        EnrolledDeviceRecord old_rec = devices_by_id_[existing_id_for_pubkey];
        if (old_rec.owner_user_id != user_id) {
            // 物理主机换绑到新账号：吊销旧账号的设备凭据并唤醒旧账号刷新列表
            if (old_rec.device_cred_id != 0) {
                creds_by_id_.erase(old_rec.device_cred_id);
            }
            if (auto old_uit = users_by_id_.find(old_rec.owner_user_id); old_uit != users_by_id_.end()) {
                ++old_uit->second.devices_rev;
            }
            old_rec.device_cred_id = 0;
            old_rec.owner_user_id = user_id;
        }

        // 若该物理机器已经拥有服务端确认的 existing_id_for_pubkey：保持 ID 稳定。
        const std::string final_id = existing_id_for_pubkey;
        out_res.assigned_device_id = final_id;
        out_res.id_reassigned = (final_id != req.device_id);

        if (old_rec.device_cred_id == 0 || creds_by_id_.find(old_rec.device_cred_id) == creds_by_id_.end()) {
            const uint64_t cid = allocate_cred_id_locked();
            std::string secret32;
            if (cid == 0 || !pf::net::generate_signal_credential_secret(secret32)) {
                out_err_code = "internal_error";
                out_err_msg = "分配设备信令凭据失败";
                return false;
            }
            const std::string tok = pf::net::format_signal_credential_token(cid, secret32);
            SignalCredentialRecord cred{};
            cred.cred_id = cid;
            cred.secret32 = std::move(secret32);
            cred.kind = SignalCredKind::host_device;
            cred.user_id = user_id;
            cred.bound_device_id = final_id;
            cred.expires_at_epoch_sec = 0;
            if (!pf::net::derive_server_auth_keys(tok, cred.cached_keys)) {
                out_err_code = "internal_error";
                out_err_msg = "派生设备信令密钥失败";
                return false;
            }
            creds_by_id_[cid] = std::move(cred);
            old_rec.device_cred_id = cid;
            out_res.device_signal_token = tok;
        } else {
            const auto &c = creds_by_id_[old_rec.device_cred_id];
            out_res.device_signal_token = pf::net::format_signal_credential_token(c.cred_id, c.secret32);
        }

        old_rec.host_name = req.host_name.substr(0, 64);
        old_rec.os_platform = req.os_platform.substr(0, 32);
        old_rec.cert_fp_hex = lower_fp;
        if (!out_res.id_reassigned && !req.owner_e2ee_seal.empty()) {
            old_rec.owner_e2ee_seal = ascii_lower_copy(req.owner_e2ee_seal);
        }
        old_rec.last_seen_epoch_sec = epoch_now;
        devices_by_id_[final_id] = std::move(old_rec);

        ++u.devices_rev;
        out_res.devices_revision = u.devices_rev;
        std::string save_err;
        save_locked(save_err);
        devices_cv_.notify_all();
        return true;
    }

    // 2. 全新物理主机绑定：检查账号设备配额
    uint32_t owned_count = 0;
    for (const auto &kv : devices_by_id_) {
        if (kv.second.owner_user_id == user_id) {
            ++owned_count;
        }
    }
    if (owned_count >= u.max_devices) {
        out_err_code = "device_quota_exceeded";
        out_err_msg = "该账号绑定的设备数量已达上限 (" + std::to_string(u.max_devices) + " 台)";
        return false;
    }

    std::string final_id = req.device_id;
    if (is_id_taken_locked(final_id, pubkey_bin)) {
        final_id = allocate_free_device_id_locked(pubkey_bin);
        out_res.id_reassigned = true;
    }
    out_res.assigned_device_id = final_id;

    const uint64_t cid = allocate_cred_id_locked();
    std::string secret32;
    if (cid == 0 || !pf::net::generate_signal_credential_secret(secret32)) {
        out_err_code = "internal_error";
        out_err_msg = "签发设备信令凭据失败";
        return false;
    }
    const std::string tok = pf::net::format_signal_credential_token(cid, secret32);
    SignalCredentialRecord cred{};
    cred.cred_id = cid;
    cred.secret32 = std::move(secret32);
    cred.kind = SignalCredKind::host_device;
    cred.user_id = user_id;
    cred.bound_device_id = final_id;
    cred.expires_at_epoch_sec = 0;
    if (!pf::net::derive_server_auth_keys(tok, cred.cached_keys)) {
        out_err_code = "internal_error";
        out_err_msg = "派生设备信令密钥失败";
        return false;
    }

    EnrolledDeviceRecord dev{};
    dev.device_id = final_id;
    dev.owner_user_id = user_id;
    dev.host_name = req.host_name.substr(0, 64);
    dev.os_platform = req.os_platform.substr(0, 32);
    dev.pubkey_p256_hex = lower_pub;
    dev.pubkey_p256 = pubkey_bin;
    dev.cert_fp_hex = lower_fp;
    // 注意：owner_e2ee_seal 的 GCM AAD 绑定了 device_id；若发生碰撞重分配，客户端拿到 assigned_device_id 后会立即补交重密封值。
    if (!out_res.id_reassigned) {
        dev.owner_e2ee_seal = ascii_lower_copy(req.owner_e2ee_seal);
    }
    dev.device_cred_id = cid;
    dev.enrolled_at_epoch_sec = epoch_now;
    dev.last_seen_epoch_sec = epoch_now;

    creds_by_id_[cid] = std::move(cred);
    devices_by_id_[final_id] = std::move(dev);
    ++u.devices_rev;
    out_res.device_signal_token = tok;
    out_res.devices_revision = u.devices_rev;

    std::string save_err;
    save_locked(save_err);
    devices_cv_.notify_all();
    return true;
}

void AuthStore::wait_user_devices_snapshot(uint64_t user_id, uint64_t since_rev, uint32_t wait_ms, uint64_t &out_rev,
                                           std::vector<EnrolledDeviceView> &out_devices) const
{
    std::unique_lock<std::mutex> lock(mu_);
    const uint32_t clamped_wait = std::min<uint32_t>(wait_ms, 25000u);
    if (since_rev != 0 && clamped_wait > 0) {
        devices_cv_.wait_for(lock, std::chrono::milliseconds(clamped_wait), [&]() {
            if (shutting_down_) {
                return true;
            }
            auto uit = users_by_id_.find(user_id);
            return uit == users_by_id_.end() || !uit->second.enabled || uit->second.devices_rev != since_rev;
        });
    }

    out_devices.clear();
    auto uit = users_by_id_.find(user_id);
    if (uit == users_by_id_.end() || !uit->second.enabled) {
        out_rev = 0;
        return;
    }
    out_rev = uit->second.devices_rev;
    for (const auto &kv : devices_by_id_) {
        if (kv.second.owner_user_id == user_id) {
            out_devices.push_back(make_device_view_locked(kv.second));
        }
    }
    std::sort(out_devices.begin(), out_devices.end(), [](const EnrolledDeviceView &a, const EnrolledDeviceView &b) {
        if (a.online != b.online) {
            return a.online > b.online;
        }
        return a.device_id < b.device_id;
    });
}

bool AuthStore::unbind_device(uint64_t requester_user_id, bool requester_is_admin, std::string_view device_id,
                              std::string &out_err_code, std::string &out_err_msg)
{
    RevokeHook hook_copy;
    uint64_t owner_id = 0;
    const std::string dev_id(device_id);
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto dit = devices_by_id_.find(dev_id);
        if (dit == devices_by_id_.end()) {
            out_err_code = "device_not_found";
            out_err_msg = "未找到该绑定设备";
            return false;
        }
        owner_id = dit->second.owner_user_id;
        if (!requester_is_admin && owner_id != requester_user_id) {
            out_err_code = "forbidden";
            out_err_msg = "无权解绑他人账号下的设备";
            return false;
        }
        if (dit->second.device_cred_id != 0) {
            creds_by_id_.erase(dit->second.device_cred_id);
        }
        devices_by_id_.erase(dit);
        if (auto uit = users_by_id_.find(owner_id); uit != users_by_id_.end()) {
            ++uit->second.devices_rev;
        }
        std::string save_err;
        save_locked(save_err);
        hook_copy = revoke_hook_;
    }
    devices_cv_.notify_all();
    if (hook_copy) {
        hook_copy(owner_id, dev_id);
    }
    return true;
}

bool AuthStore::lookup_signal_credential(uint64_t cred_id, SignalCredAuthInfo &out_info) const
{
    std::lock_guard<std::mutex> lock(mu_);
    auto cit = creds_by_id_.find(cred_id);
    if (cit == creds_by_id_.end()) {
        return false;
    }
    const SignalCredentialRecord &c = cit->second;
    if (c.expires_at_epoch_sec > 0 && now_epoch_sec() > c.expires_at_epoch_sec) {
        return false;
    }
    auto uit = users_by_id_.find(c.user_id);
    if (uit == users_by_id_.end() || !uit->second.enabled) {
        return false;
    }

    out_info = {};
    out_info.cred_id = c.cred_id;
    out_info.kind = c.kind;
    out_info.user_id = c.user_id;
    out_info.username = uit->second.username;
    out_info.effective_max_kbps = effective_kbps_locked(uit->second);
    out_info.max_concurrent_sessions = uit->second.max_concurrent_sessions;
    out_info.bound_device_id = c.bound_device_id;
    out_info.keys = c.cached_keys;

    if (c.kind == SignalCredKind::host_device) {
        auto dit = devices_by_id_.find(c.bound_device_id);
        if (dit == devices_by_id_.end() || dit->second.owner_user_id != c.user_id) {
            return false;
        }
        out_info.bound_pubkey_p256 = dit->second.pubkey_p256;
    }
    return true;
}

bool AuthStore::is_device_id_claimed_by_other_pubkey(
    std::string_view device_id,
    const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const
{
    std::lock_guard<std::mutex> lock(mu_);
    auto dit = devices_by_id_.find(std::string(device_id));
    if (dit == devices_by_id_.end()) {
        return false;
    }
    return dit->second.pubkey_p256 != pubkey_p256;
}

void AuthStore::notify_host_online_state(std::string_view device_id, bool online, bool busy,
                                         std::string_view observed_ip)
{
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto dit = devices_by_id_.find(std::string(device_id));
        if (dit == devices_by_id_.end()) {
            return;
        }
        EnrolledDeviceRecord &d = dit->second;
        const bool changed = (d.online != online) || (d.busy != busy)
            || (!observed_ip.empty() && d.last_ip != observed_ip);
        d.online = online;
        d.busy = online ? busy : false;
        if (!observed_ip.empty()) {
            d.last_ip = std::string(observed_ip);
        }
        if (online) {
            d.last_seen_epoch_sec = now_epoch_sec();
        }
        if (changed) {
            if (auto uit = users_by_id_.find(d.owner_user_id); uit != users_by_id_.end()) {
                ++uit->second.devices_rev;
                should_wake = true;
            }
        }
    }
    if (should_wake) {
        devices_cv_.notify_all();
    }
}

bool AuthStore::create_invites(const std::string &creator_username, uint32_t count, uint32_t max_uses,
                               uint64_t valid_seconds, const std::string &note,
                               std::vector<InviteRecord> &out_created, std::string &error)
{
    out_created.clear();
    const uint32_t n = std::clamp<uint32_t>(count, 1u, 50u);
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t epoch_now = now_epoch_sec();

    for (uint32_t i = 0; i < n; ++i) {
        std::string code;
        for (int tries = 0; tries < 32; ++tries) {
            if (!generate_invite_code(code)) {
                error = "CSPRNG failed while generating invite code";
                return false;
            }
            if (invites_.find(code) == invites_.end()) {
                break;
            }
            code.clear();
        }
        if (code.empty()) {
            error = "failed to allocate unique invite code";
            return false;
        }
        InviteRecord rec{};
        rec.code = std::move(code);
        rec.max_uses = max_uses;
        rec.used_count = 0;
        rec.created_at_epoch_sec = epoch_now;
        rec.expires_at_epoch_sec = valid_seconds > 0 ? (epoch_now + valid_seconds) : 0ull;
        rec.created_by = creator_username;
        rec.note = note.substr(0, 120);
        rec.revoked = false;
        invites_[rec.code] = rec;
        out_created.push_back(std::move(rec));
    }
    return save_locked(error);
}

std::vector<InviteRecord> AuthStore::list_invites() const
{
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<InviteRecord> out;
    out.reserve(invites_.size());
    for (const auto &kv : invites_) {
        out.push_back(kv.second);
    }
    std::sort(out.begin(), out.end(), [](const InviteRecord &a, const InviteRecord &b) {
        if (a.created_at_epoch_sec != b.created_at_epoch_sec) {
            return a.created_at_epoch_sec > b.created_at_epoch_sec;
        }
        return a.code < b.code;
    });
    return out;
}

bool AuthStore::revoke_invite(std::string_view code, std::string &error)
{
    std::lock_guard<std::mutex> lock(mu_);
    const std::string norm = ascii_upper_trim(code);
    auto it = invites_.find(norm);
    if (it == invites_.end()) {
        error = "invite code not found";
        return false;
    }
    it->second.revoked = true;
    return save_locked(error);
}

bool AuthStore::delete_invite(std::string_view code, std::string &error)
{
    std::lock_guard<std::mutex> lock(mu_);
    const std::string norm = ascii_upper_trim(code);
    auto it = invites_.find(norm);
    if (it == invites_.end()) {
        error = "invite code not found";
        return false;
    }
    invites_.erase(it);
    return save_locked(error);
}

std::vector<UserSummary> AuthStore::list_users() const
{
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<UserSummary> out;
    out.reserve(users_by_id_.size());
    for (const auto &kv : users_by_id_) {
        out.push_back(make_user_summary_locked(kv.second));
    }
    std::sort(out.begin(), out.end(), [](const UserSummary &a, const UserSummary &b) { return a.user_id < b.user_id; });
    return out;
}

bool AuthStore::admin_create_user(std::string_view raw_username, std::string_view plaintext_or_empty,
                                  std::string_view login_verifier_hex_or_empty, std::string_view role,
                                  uint32_t max_session_kbps, uint32_t max_devices, UserSummary &out_user,
                                  std::string &out_generated_password, std::string &error)
{
    out_generated_password.clear();
    std::lock_guard<std::mutex> lock(mu_);

    std::string canonical;
    if (!pf::net::normalize_account_username(raw_username, canonical)) {
        error = "invalid username format";
        return false;
    }
    if (user_id_by_name_.find(canonical) != user_id_by_name_.end()) {
        error = "username already exists";
        return false;
    }

    std::string verifier_hex;
    if (!login_verifier_hex_or_empty.empty()) {
        if (!is_lower_hex_64(login_verifier_hex_or_empty)) {
            error = "invalid login_verifier_hex";
            return false;
        }
        verifier_hex = ascii_lower_copy(login_verifier_hex_or_empty);
    } else {
        std::string plain(plaintext_or_empty);
        if (plain.empty()) {
            std::string tail;
            if (!random_base62(14, tail)) {
                error = "CSPRNG failed";
                return false;
            }
            plain = "pfu_" + tail;
            out_generated_password = plain;
        } else if (!pf::net::is_valid_account_password(plain)) {
            error = "password must be 8..128 characters";
            return false;
        }
        std::array<uint8_t, 32> unused_e2ee{};
        if (!pf::net::derive_account_client_keys(canonical, plain, verifier_hex, unused_e2ee)) {
            error = "failed to derive user verifier";
            return false;
        }
        ::OPENSSL_cleanse(unused_e2ee.data(), unused_e2ee.size());
    }

    UserRecord u{};
    u.user_id = next_user_id_++;
    u.username = canonical;
    u.role = (role == "admin") ? "admin" : "user";
    u.enabled = true;
    if (!make_scrypt_record(verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
        error = "scrypt hash failed";
        return false;
    }
    u.max_session_kbps = std::min<uint32_t>(max_session_kbps, 10'000'000u);
    u.max_devices = std::clamp<uint32_t>(max_devices != 0 ? max_devices : policy_.default_max_devices_per_user, 1u, 1000u);
    u.max_concurrent_sessions = policy_.default_max_concurrent_sessions;
    u.created_at_epoch_sec = now_epoch_sec();

    user_id_by_name_[u.username] = u.user_id;
    users_by_id_[u.user_id] = u;
    out_user = make_user_summary_locked(u);
    return save_locked(error);
}

bool AuthStore::admin_update_user(uint64_t target_user_id, uint64_t acting_admin_id, const bool *enabled_opt,
                                  const std::string *role_opt, const uint32_t *max_kbps_opt,
                                  const uint32_t *max_devices_opt, const uint32_t *max_sessions_opt,
                                  const std::string *reset_plaintext_pw_opt, std::string &error)
{
    RevokeHook hook_copy;
    bool revoke_all_for_user = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto uit = users_by_id_.find(target_user_id);
        if (uit == users_by_id_.end()) {
            error = "target user not found";
            return false;
        }
        UserRecord &u = uit->second;
        if (target_user_id == acting_admin_id) {
            if ((enabled_opt != nullptr && !*enabled_opt) || (role_opt != nullptr && *role_opt != "admin")) {
                error = "cannot disable or demote your own currently logged-in admin account";
                return false;
            }
        }

        if (enabled_opt != nullptr) {
            if (u.enabled && !*enabled_opt) {
                revoke_all_for_user = true;
            }
            u.enabled = *enabled_opt;
        }
        if (role_opt != nullptr) {
            u.role = (*role_opt == "admin") ? "admin" : "user";
        }
        if (max_kbps_opt != nullptr) {
            u.max_session_kbps = std::min<uint32_t>(*max_kbps_opt, 10'000'000u);
        }
        if (max_devices_opt != nullptr) {
            u.max_devices = std::clamp<uint32_t>(*max_devices_opt, 1u, 1000u);
        }
        if (max_sessions_opt != nullptr) {
            u.max_concurrent_sessions = std::clamp<uint32_t>(*max_sessions_opt, 1u, 256u);
        }
        if (reset_plaintext_pw_opt != nullptr && !reset_plaintext_pw_opt->empty()) {
            if (!pf::net::is_valid_account_password(*reset_plaintext_pw_opt)) {
                error = "new password must be 8..128 characters";
                return false;
            }
            std::string verifier_hex;
            std::array<uint8_t, 32> unused_e2ee{};
            if (!pf::net::derive_account_client_keys(u.username, *reset_plaintext_pw_opt, verifier_hex, unused_e2ee)
                || !make_scrypt_record(verifier_hex, u.verifier_salt_hex, u.verifier_scrypt_hex)) {
                ::OPENSSL_cleanse(unused_e2ee.data(), unused_e2ee.size());
                error = "failed to hash new password";
                return false;
            }
            ::OPENSSL_cleanse(unused_e2ee.data(), unused_e2ee.size());
            // 管理员强制重置密码后，旧 account_e2ee_key 加密的 owner_e2ee_seal 已无法用新密码解开，清空旧密封提示重新登录同步一次
            for (auto &dkv : devices_by_id_) {
                if (dkv.second.owner_user_id == target_user_id) {
                    dkv.second.owner_e2ee_seal.clear();
                }
            }
            revoke_all_for_user = true;
        }

        if (revoke_all_for_user) {
            for (auto it = sessions_by_token_.begin(); it != sessions_by_token_.end();) {
                if (it->second.user_id == target_user_id) {
                    creds_by_id_.erase(it->second.signal_cred_id);
                    it = sessions_by_token_.erase(it);
                } else {
                    ++it;
                }
            }
            ++u.devices_rev;
            hook_copy = revoke_hook_;
        }

        if (!save_locked(error)) {
            return false;
        }
    }

    if (revoke_all_for_user) {
        devices_cv_.notify_all();
        if (hook_copy) {
            hook_copy(target_user_id, "");
        }
    }
    return true;
}

bool AuthStore::admin_delete_user(uint64_t target_user_id, uint64_t acting_admin_id, std::string &error)
{
    RevokeHook hook_copy;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto uit = users_by_id_.find(target_user_id);
        if (uit == users_by_id_.end()) {
            error = "目标用户不存在";
            return false;
        }
        if (target_user_id == acting_admin_id) {
            error = "不能删除当前登录的管理员账号";
            return false;
        }
        if (uit->second.username == "admin") {
            error = "内置主管理员账号不可删除";
            return false;
        }

        purge_user_locked(target_user_id);
        if (!save_locked(error)) {
            return false;
        }
        hook_copy = revoke_hook_;
    }

    devices_cv_.notify_all();
    if (hook_copy) {
        hook_copy(target_user_id, "");
    }
    return true;
}

std::vector<EnrolledDeviceView> AuthStore::list_all_devices() const
{
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<EnrolledDeviceView> out;
    out.reserve(devices_by_id_.size());
    for (const auto &kv : devices_by_id_) {
        out.push_back(make_device_view_locked(kv.second));
    }
    std::sort(out.begin(), out.end(), [](const EnrolledDeviceView &a, const EnrolledDeviceView &b) {
        if (a.online != b.online) {
            return a.online > b.online;
        }
        return a.device_id < b.device_id;
    });
    return out;
}

void log_bootstrap_admin_banner(const BootstrapAdminInfo &info, const std::string &http_bind_ip, uint16_t http_port)
{
    if (info.created_or_reset) {
        const char *title = info.was_reset ? "PLAYFAST ADMIN PASSWORD RESET"
                                           : "PLAYFAST SERVER INITIALIZED (ADMIN ACCOUNT)";
        std::fprintf(stderr,
                     "\n"
                     "========================================================================\n"
                     "  %s\n"
                     "------------------------------------------------------------------------\n"
                     "  HTTP Backend  : http://%s:%u/ (place behind Caddy / Nginx HTTPS)\n"
                     "  Admin User    : %s\n"
                     "  Admin Password: %s\n"
                     "  Auth Store    : %s\n"
                     "------------------------------------------------------------------------\n"
                     "  IMPORTANT: Save the admin password now! Future startups will NOT\n"
                     "  print it again. Pass '--reset-admin-password' to rotate if lost.\n"
                     "========================================================================\n\n",
                     title, http_bind_ip.c_str(), static_cast<unsigned>(http_port), info.username.c_str(),
                     info.plaintext_password.c_str(), info.store_file_path.c_str());
        std::fflush(stderr);
    } else {
        std::fprintf(stderr, "[server] auth_store loaded from %s (http_backend=%s:%u)\n", info.store_file_path.c_str(),
                     http_bind_ip.c_str(), static_cast<unsigned>(http_port));
        std::fflush(stderr);
    }
}

} // namespace pf::srv
