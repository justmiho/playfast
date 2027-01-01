#include "net/server_account_client.h"
#include "client/json_lite.h"
#include "net/server_https_client.h"
#include "net/wan_protocol.h"

#include <openssl/crypto.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace pf::net {

namespace {

std::string format_host_port(const std::string &host, uint16_t port)
{
    const bool ipv6 = (host.find(':') != std::string::npos && (host.empty() || host.front() != '['));
    return ipv6 ? ("[" + host + "]:" + std::to_string(port)) : (host + ":" + std::to_string(port));
}

bool hex64_to_key32(std::string_view hex, std::array<uint8_t, 32> &out)
{
    return hex_to_bytes32(hex, out);
}

std::string key32_to_hex64(const std::array<uint8_t, 32> &k)
{
    return bytes32_to_hex(k);
}

uint64_t j_u64(const pf::json::Value &obj, std::string_view key, uint64_t def = 0)
{
    const auto *v = obj.find(key);
    if (v == nullptr || !v->is_number()) {
        return def;
    }
    const int64_t iv = v->as_int64(static_cast<int64_t>(def));
    return iv >= 0 ? static_cast<uint64_t>(iv) : def;
}

} // namespace

ServerPublicInfoResult server_account_probe_public_info(std::string_view raw_server_input)
{
    ServerPublicInfoResult out{};
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string bundle_inv;
    std::string parse_err;
    if (!parse_server_endpoint(raw_server_input, use_tls, host, port, norm_origin, bundle_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err.empty() ? "服务器地址格式无效" : parse_err;
        return out;
    }

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "GET";
    opt.path = "/api/v1/public/info";
    opt.connect_timeout_ms = 3500;
    opt.total_timeout_ms = 6000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    const bool req_ok = https_json_request(opt, resp_json, raw);

    out.use_tls = use_tls;
    out.server_host = host;
    out.https_port = port;
    out.https_address = norm_origin;
    out.bundle_invite_code = bundle_inv;
    if (!req_ok) {
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        return out;
    }

    out.udp_port = static_cast<uint16_t>(
        std::clamp<uint64_t>(j_u64(resp_json, "udp_port", kDefaultServerPort), 1ull, 65535ull));
    out.server_version = resp_json.get_string("version");
    out.registration_mode = resp_json.get_string("registration_mode", "invite_only");
    out.email_verification_enabled = resp_json.get_bool("email_verification_enabled", false);
    out.ok = true;
    return out;
}

std::string server_public_info_result_to_json(const ServerPublicInfoResult &res)
{
    pf::json::Object obj;
    obj["ok"] = res.ok;
    obj["use_tls"] = res.use_tls;
    obj["server_host"] = res.server_host;
    obj["https_port"] = static_cast<int64_t>(res.https_port);
    obj["udp_port"] = static_cast<int64_t>(res.udp_port);
    obj["https_address"] = res.https_address;
    obj["server_version"] = res.server_version;
    obj["registration_mode"] = res.registration_mode;
    obj["email_verification_enabled"] = res.email_verification_enabled;
    obj["bundle_invite_code"] = res.bundle_invite_code;
    obj["error_code"] = res.error_code;
    obj["error_message"] = res.error_message;
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

ServerSendCodeResult server_account_send_email_code(std::string_view raw_server_input, std::string_view email,
                                                    std::string_view invite_code)
{
    ServerSendCodeResult out{};
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string bundle_inv;
    std::string parse_err;
    if (!parse_server_endpoint(raw_server_input, use_tls, host, port, norm_origin, bundle_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err.empty() ? "服务器地址格式无效" : parse_err;
        return out;
    }

    std::string canonical_email;
    if (!is_valid_account_email(email, canonical_email)) {
        out.error_code = "invalid_email";
        out.error_message = "请输入有效的邮箱地址";
        return out;
    }

    pf::json::Object req_body;
    req_body["email"] = canonical_email;
    const std::string effective_inv = !invite_code.empty() ? std::string(invite_code) : bundle_inv;
    if (!effective_inv.empty()) {
        req_body["invite_code"] = effective_inv;
    }

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "POST";
    opt.path = "/api/v1/auth/send-code";
    opt.body = pf::json::stringify(pf::json::Value(std::move(req_body)), false);
    opt.connect_timeout_ms = 5000;
    opt.total_timeout_ms = 15000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    if (!https_json_request(opt, resp_json, raw)) {
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        if (resp_json.is_object()) {
            out.cooldown_sec = static_cast<uint32_t>(j_u64(resp_json, "cooldown_sec", 60));
        }
        return out;
    }

    out.cooldown_sec = static_cast<uint32_t>(j_u64(resp_json, "cooldown_sec", 60));
    out.ok = true;
    return out;
}

std::string server_send_code_result_to_json(const ServerSendCodeResult &res)
{
    pf::json::Object obj;
    obj["ok"] = res.ok;
    obj["cooldown_sec"] = static_cast<int64_t>(res.cooldown_sec);
    obj["error_code"] = res.error_code;
    obj["error_message"] = res.error_message;
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

ServerAccountAuthResult server_account_authenticate(std::string_view raw_server_input, bool is_register,
                                                    std::string_view username_or_email, std::string_view password,
                                                    std::string_view invite_code, std::string_view email_code)
{
    ServerAccountAuthResult out{};

    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string bundle_inv;
    std::string parse_err;
    if (!parse_server_endpoint(raw_server_input, use_tls, host, port, norm_origin, bundle_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err.empty() ? "服务器地址格式无效" : parse_err;
        return out;
    }

    std::string canonical_user;
    if (is_register) {
        if (!is_valid_account_email(username_or_email, canonical_user)) {
            out.error_code = "invalid_email";
            out.error_message = "请输入有效的邮箱地址";
            return out;
        }
    } else if (!normalize_account_username(username_or_email, canonical_user)) {
        out.error_code = "invalid_username";
        out.error_message = "请输入有效的邮箱或账号";
        return out;
    }

    if (!is_valid_account_password(password)) {
        out.error_code = "invalid_password";
        out.error_message = "密码长度需为 8~128 位字符";
        return out;
    }

    std::string verifier_hex;
    std::array<uint8_t, 32> e2ee_key{};
    if (!derive_account_client_keys(canonical_user, password, verifier_hex, e2ee_key)) {
        out.error_code = "kdf_failed";
        out.error_message = "本地密钥派生失败";
        return out;
    }

    const std::string effective_inv = !invite_code.empty() ? std::string(invite_code) : bundle_inv;

    pf::json::Object req_body;
    req_body["username"] = canonical_user;
    req_body["login_verifier_hex"] = verifier_hex;
    if (is_register) {
        if (!effective_inv.empty()) {
            req_body["invite_code"] = effective_inv;
        }
        if (!email_code.empty()) {
            req_body["email_code"] = std::string(email_code);
        }
    }

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "POST";
    opt.path = is_register ? "/api/v1/auth/register" : "/api/v1/auth/login";
    opt.body = pf::json::stringify(pf::json::Value(std::move(req_body)), false);
    opt.connect_timeout_ms = 5000;
    opt.total_timeout_ms = 10000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    const bool req_ok = https_json_request(opt, resp_json, raw);

    out.use_tls = use_tls;
    out.server_host = host;
    out.https_port = port;
    out.https_address = norm_origin;

    if (!req_ok) {
        ::OPENSSL_cleanse(e2ee_key.data(), e2ee_key.size());
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        return out;
    }

    const uint16_t udp_port = static_cast<uint16_t>(
        std::clamp<uint64_t>(j_u64(resp_json, "udp_port", kDefaultServerPort), 1ull, 65535ull));
    out.udp_port = udp_port;
    out.udp_server_address = format_host_port(host, udp_port);
    out.user_id = j_u64(resp_json, "user_id", 0);
    out.username = resp_json.get_string("username", canonical_user);
    out.role = resp_json.get_string("role", "user");
    out.session_token = resp_json.get_string("session_token");
    out.signal_token = resp_json.get_string("signal_token");
    out.effective_max_kbps = static_cast<uint32_t>(j_u64(resp_json, "effective_max_kbps", 0));
    out.account_e2ee_key_hex = key32_to_hex64(e2ee_key);
    ::OPENSSL_cleanse(e2ee_key.data(), e2ee_key.size());

    if (out.session_token.empty() || out.signal_token.empty()) {
        out.error_code = "incomplete_auth_response";
        out.error_message = "服务器返回的登录凭据不完整";
        return out;
    }

    out.ok = true;
    return out;
}

ServerAccountAuthResult server_account_verify_session(std::string_view server_address, std::string_view session_token,
                                                      std::string_view saved_e2ee_key_hex)
{
    ServerAccountAuthResult out{};
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err;
        return out;
    }

    out.use_tls = use_tls;
    out.server_host = host;
    out.https_port = port;
    out.https_address = norm_origin;

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "GET";
    opt.path = "/api/v1/auth/me";
    opt.bearer_token = std::string(session_token);
    opt.connect_timeout_ms = 4000;
    opt.total_timeout_ms = 8000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    if (!https_json_request(opt, resp_json, raw)) {
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        return out;
    }

    const uint16_t udp_port = static_cast<uint16_t>(
        std::clamp<uint64_t>(j_u64(resp_json, "udp_port", kDefaultServerPort), 1ull, 65535ull));
    out.udp_port = udp_port;
    out.udp_server_address = format_host_port(host, udp_port);
    out.session_token = std::string(session_token);
    out.signal_token = resp_json.get_string("signal_token");
    out.account_e2ee_key_hex = std::string(saved_e2ee_key_hex);
    if (const auto *u = resp_json.find("user"); u != nullptr && u->is_object()) {
        out.user_id = j_u64(*u, "user_id", 0);
        out.username = u->get_string("username");
        out.role = u->get_string("role", "user");
        out.effective_max_kbps = static_cast<uint32_t>(j_u64(*u, "max_session_kbps", 0));
    }
    out.ok = !out.signal_token.empty();
    return out;
}

ServerAccountEnrollOutput server_account_enroll_host(const ServerAccountEnrollInput &in)
{
    ServerAccountEnrollOutput out{};
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(in.server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err;
        return out;
    }

    std::array<uint8_t, 32> e2ee_key{};
    if (!hex64_to_key32(in.account_e2ee_key_hex, e2ee_key)) {
        out.error_code = "invalid_e2ee_key";
        out.error_message = "本地账号端到端密钥缺失或损坏，请重新登录账号";
        return out;
    }

    std::string seal_hex;
    const bool sealed = seal_owner_device_secret(e2ee_key, in.device_id, in.cert_fp_hex, in.owner_secret, seal_hex);
    ::OPENSSL_cleanse(e2ee_key.data(), e2ee_key.size());
    if (!sealed) {
        out.error_code = "seal_failed";
        out.error_message = "封装本机免配对端到端密钥失败";
        return out;
    }

    pf::json::Object body;
    body["device_id"] = in.device_id;
    body["host_name"] = in.host_name;
    body["os_platform"] = in.os_platform;
    body["pubkey_p256_hex"] = in.pubkey_p256_hex;
    body["cert_fp_hex"] = in.cert_fp_hex;
    body["timestamp_ms"] = static_cast<int64_t>(in.timestamp_ms);
    body["enrollment_sig_hex"] = in.enrollment_sig_hex;
    body["owner_e2ee_seal"] = seal_hex;

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "POST";
    opt.path = "/api/v1/devices/enroll";
    opt.bearer_token = in.session_token;
    opt.body = pf::json::stringify(pf::json::Value(std::move(body)), false);
    opt.connect_timeout_ms = 5000;
    opt.total_timeout_ms = 10000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    if (!https_json_request(opt, resp_json, raw)) {
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        return out;
    }

    out.assigned_device_id = resp_json.get_string("assigned_device_id");
    out.id_reassigned = resp_json.get_bool("id_reassigned", false);
    out.device_signal_token = resp_json.get_string("device_signal_token");
    out.udp_port = static_cast<uint16_t>(
        std::clamp<uint64_t>(j_u64(resp_json, "udp_port", kDefaultServerPort), 1ull, 65535ull));
    out.udp_server_address = format_host_port(host, out.udp_port);
    out.ok = !out.assigned_device_id.empty() && !out.device_signal_token.empty();
    if (!out.ok) {
        out.error_code = "invalid_enroll_response";
        out.error_message = "服务器未返回有效的设备上线凭据";
    }
    return out;
}

ServerAccountDevicesPollResult server_account_poll_devices(std::string_view server_address,
                                                           std::string_view session_token,
                                                           std::string_view account_e2ee_key_hex,
                                                           uint64_t since_revision, uint32_t wait_ms)
{
    ServerAccountDevicesPollResult out{};
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err;
        return out;
    }

    const uint32_t clamped_wait = std::min<uint32_t>(wait_ms, 22000u);

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "GET";
    opt.path = "/api/v1/devices/mine?since_rev=" + std::to_string(since_revision)
        + "&wait_ms=" + std::to_string(clamped_wait);
    opt.bearer_token = std::string(session_token);
    opt.connect_timeout_ms = 5000;
    opt.total_timeout_ms = clamped_wait + 8000u;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    if (!https_json_request(opt, resp_json, raw)) {
        out.unauthorized = (raw.status_code == 401 || raw.status_code == 403);
        out.error_code = raw.error_code;
        out.error_message = raw.error;
        return out;
    }

    std::array<uint8_t, 32> e2ee_key{};
    const bool have_e2ee = hex64_to_key32(account_e2ee_key_hex, e2ee_key);

    out.revision = j_u64(resp_json, "revision", 0);
    if (const auto *arr = resp_json.find("devices"); arr != nullptr && arr->is_array()) {
        for (const auto &d : arr->as_array()) {
            if (!d.is_object()) {
                continue;
            }
            ServerAccountDeviceItem item{};
            item.device_id = d.get_string("device_id");
            item.host_name = d.get_string("host_name");
            item.os_platform = d.get_string("os_platform");
            item.cert_fp_hex = d.get_string("cert_fp_hex");
            item.online = d.get_bool("online", false);
            item.busy = d.get_bool("busy", false);
            item.last_ip = d.get_string("last_ip");
            item.last_seen_epoch_sec = j_u64(d, "last_seen_epoch_sec", 0);

            const std::string seal_hex = d.get_string("owner_e2ee_seal");
            if (have_e2ee && !seal_hex.empty()) {
                unseal_owner_device_secret(e2ee_key, item.device_id, item.cert_fp_hex, seal_hex,
                                           item.unsealed_owner_secret);
            }
            if (!item.device_id.empty()) {
                out.devices.push_back(std::move(item));
            }
        }
    }

    ::OPENSSL_cleanse(e2ee_key.data(), e2ee_key.size());
    out.ok = true;
    return out;
}

bool server_account_unbind_device(std::string_view server_address, std::string_view session_token,
                                  std::string_view device_id)
{
    if (server_address.empty() || session_token.empty() || device_id.empty()) {
        return false;
    }
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        return false;
    }
    pf::json::Object ubody;
    ubody["device_id"] = std::string(device_id);
    HttpsRequestOptions uopt{};
    uopt.use_tls = use_tls;
    uopt.host = host;
    uopt.port = port;
    uopt.method = "POST";
    uopt.path = "/api/v1/devices/unbind";
    uopt.bearer_token = std::string(session_token);
    uopt.body = pf::json::stringify(pf::json::Value(std::move(ubody)), false);
    uopt.connect_timeout_ms = 3000;
    uopt.total_timeout_ms = 5000;
    pf::json::Value ujson;
    HttpsResponse uraw{};
    return https_json_request(uopt, ujson, uraw);
}

void server_account_logout(std::string_view server_address, std::string_view session_token,
                           std::string_view unbind_local_device_id)
{
    if (server_address.empty() || session_token.empty()) {
        return;
    }
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        return;
    }

    if (!unbind_local_device_id.empty()) {
        server_account_unbind_device(server_address, session_token, unbind_local_device_id);
    }

    HttpsRequestOptions lopt{};
    lopt.use_tls = use_tls;
    lopt.host = host;
    lopt.port = port;
    lopt.method = "POST";
    lopt.path = "/api/v1/auth/logout";
    lopt.bearer_token = std::string(session_token);
    lopt.body = "{}";
    lopt.connect_timeout_ms = 2500;
    lopt.total_timeout_ms = 4000;
    HttpsResponse lraw{};
    https_request(lopt, lraw);
}

ServerBasicActionResult server_account_delete_self(std::string_view server_address, std::string_view session_token,
                                                   std::string_view username, std::string_view current_password)
{
    ServerBasicActionResult out{};
    if (server_address.empty() || session_token.empty()) {
        out.error_code = "unauthorized";
        out.error_message = "当前尚未登录服务器账号";
        return out;
    }
    if (current_password.empty()) {
        out.error_code = "invalid_password";
        out.error_message = "请输入当前密码";
        return out;
    }

    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string norm_origin;
    std::string unused_inv;
    std::string parse_err;
    if (!parse_server_endpoint(server_address, use_tls, host, port, norm_origin, unused_inv, parse_err)) {
        out.error_code = "invalid_server_address";
        out.error_message = parse_err.empty() ? "服务器地址格式无效" : parse_err;
        return out;
    }

    std::string canonical_user;
    if (!normalize_account_username(username, canonical_user)) {
        out.error_code = "invalid_username";
        out.error_message = "当前登录账号标识无效";
        return out;
    }

    std::string verifier_hex;
    std::array<uint8_t, 32> unused_e2ee{};
    const bool kdf_ok = derive_account_client_keys(canonical_user, current_password, verifier_hex, unused_e2ee);
    ::OPENSSL_cleanse(unused_e2ee.data(), unused_e2ee.size());
    if (!kdf_ok) {
        out.error_code = "kdf_failed";
        out.error_message = "本地密钥派生失败";
        return out;
    }

    pf::json::Object body;
    body["login_verifier_hex"] = verifier_hex;

    HttpsRequestOptions opt{};
    opt.use_tls = use_tls;
    opt.host = host;
    opt.port = port;
    opt.method = "POST";
    opt.path = "/api/v1/auth/delete-account";
    opt.bearer_token = std::string(session_token);
    opt.body = pf::json::stringify(pf::json::Value(std::move(body)), false);
    opt.connect_timeout_ms = 5000;
    opt.total_timeout_ms = 10000;

    pf::json::Value resp_json;
    HttpsResponse raw{};
    if (!https_json_request(opt, resp_json, raw)) {
        out.error_code = raw.error_code;
        out.error_message = raw.error.empty() ? "注销账号失败，请检查当前密码" : raw.error;
        return out;
    }

    out.ok = true;
    return out;
}

std::string server_basic_action_result_to_json(const ServerBasicActionResult &res)
{
    pf::json::Object obj;
    obj["ok"] = res.ok;
    obj["error_code"] = res.error_code;
    obj["error_message"] = res.error_message;
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

std::string server_account_auth_result_to_json(const ServerAccountAuthResult &res)
{
    pf::json::Object obj;
    obj["ok"] = res.ok;
    obj["use_tls"] = res.use_tls;
    obj["server_host"] = res.server_host;
    obj["https_port"] = static_cast<int64_t>(res.https_port);
    obj["udp_port"] = static_cast<int64_t>(res.udp_port);
    obj["https_address"] = res.https_address;
    obj["udp_server_address"] = res.udp_server_address;
    obj["user_id"] = static_cast<int64_t>(res.user_id);
    obj["username"] = res.username;
    obj["role"] = res.role;
    obj["session_token"] = res.session_token;
    obj["signal_token"] = res.signal_token;
    obj["account_e2ee_key_hex"] = res.account_e2ee_key_hex;
    obj["effective_max_kbps"] = static_cast<int64_t>(res.effective_max_kbps);
    obj["error_code"] = res.error_code;
    obj["error_message"] = res.error_message;
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

std::string server_account_poll_result_to_json(const ServerAccountDevicesPollResult &res)
{
    pf::json::Object obj;
    obj["ok"] = res.ok;
    obj["unauthorized"] = res.unauthorized;
    obj["revision"] = static_cast<int64_t>(res.revision);
    obj["error_code"] = res.error_code;
    obj["error_message"] = res.error_message;

    pf::json::Array arr;
    arr.reserve(res.devices.size());
    for (const auto &d : res.devices) {
        pf::json::Object o;
        o["device_id"] = d.device_id;
        o["host_name"] = d.host_name;
        o["os_platform"] = d.os_platform;
        o["cert_fp_hex"] = d.cert_fp_hex;
        o["unsealed_owner_secret"] = d.unsealed_owner_secret;
        o["online"] = d.online;
        o["busy"] = d.busy;
        o["last_ip"] = d.last_ip;
        o["last_seen_epoch_sec"] = static_cast<int64_t>(d.last_seen_epoch_sec);
        arr.emplace_back(std::move(o));
    }
    obj["devices"] = std::move(arr);
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

} // namespace pf::net
