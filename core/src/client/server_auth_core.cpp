#include "playfast/client_common.h"
#include "client/json_lite.h"

#include <cstdlib>
#include <string>
#include <string_view>

namespace pf::client {

namespace {

std::string_view trim_ascii(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

bool starts_with_icase(std::string_view s, std::string_view prefix_lower)
{
    if (s.size() < prefix_lower.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix_lower.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != prefix_lower[i]) {
            return false;
        }
    }
    return true;
}

bool is_loopback_host(std::string_view h)
{
    if (h == "127.0.0.1" || h == "::1") {
        return true;
    }
    if (h.size() == 9 && starts_with_icase(h, "localhost")) {
        return true;
    }
    return false;
}

} // namespace

bool is_valid_account_email_input(std::string_view raw, std::string &out_canonical)
{
    out_canonical.clear();
    raw = trim_ascii(raw);
    if (raw.size() < 5 || raw.size() > 128) {
        return false;
    }
    const size_t at = raw.find('@');
    if (at == std::string_view::npos || at == 0 || at + 3 >= raw.size() || raw.find('@', at + 1) != std::string_view::npos) {
        return false;
    }

    const std::string_view local = raw.substr(0, at);
    const std::string_view domain = raw.substr(at + 1);
    if (local.size() > 64 || local.front() == '.' || local.back() == '.') {
        return false;
    }

    std::string out;
    out.reserve(raw.size());
    bool prev_dot = false;
    for (char ch : local) {
        char c = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        const bool punct = (c == '.' || c == '_' || c == '+' || c == '-');
        if (!alnum && !punct) {
            return false;
        }
        if (c == '.') {
            if (prev_dot) {
                return false;
            }
            prev_dot = true;
        } else {
            prev_dot = false;
        }
        out.push_back(c);
    }

    out.push_back('@');

    if (domain.front() == '.' || domain.back() == '.' || domain.find('.') == std::string_view::npos) {
        return false;
    }
    size_t label_len = 0;
    size_t dot_count = 0;
    bool last_label_all_alpha = true;
    char prev_dom = '.';
    for (char ch : domain) {
        char c = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
        if (c == '.') {
            if (label_len == 0 || prev_dom == '-') {
                return false;
            }
            ++dot_count;
            label_len = 0;
            last_label_all_alpha = true;
        } else {
            const bool alpha = (c >= 'a' && c <= 'z');
            const bool digit = (c >= '0' && c <= '9');
            if (!alpha && !digit && c != '-') {
                return false;
            }
            if (label_len == 0 && c == '-') {
                return false;
            }
            if (!alpha) {
                last_label_all_alpha = false;
            }
            ++label_len;
            if (label_len > 63) {
                return false;
            }
        }
        prev_dom = c;
        out.push_back(c);
    }
    if (dot_count == 0 || label_len < 2 || prev_dom == '-' || !last_label_all_alpha) {
        return false;
    }

    out_canonical = std::move(out);
    return true;
}

bool is_valid_account_username_input(std::string_view raw, std::string &out_canonical)
{
    raw = trim_ascii(raw);
    if (raw.find('@') != std::string_view::npos) {
        return is_valid_account_email_input(raw, out_canonical);
    }
    if (raw.size() < 3 || raw.size() > 32) {
        out_canonical.clear();
        return false;
    }
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char ch = raw[i];
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            out.push_back(ch);
        } else if ((ch == '_' || ch == '-' || ch == '.') && i > 0 && i + 1 < raw.size()) {
            out.push_back(ch);
        } else {
            out_canonical.clear();
            return false;
        }
    }
    out_canonical = std::move(out);
    return true;
}

bool is_valid_account_password_input(std::string_view raw)
{
    if (raw.size() < 8 || raw.size() > 128) {
        return false;
    }
    for (unsigned char c : raw) {
        if (c < 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return true;
}

bool is_valid_email_verification_code_input(std::string_view raw, std::string &out_code6)
{
    out_code6.clear();
    raw = trim_ascii(raw);
    if (raw.size() != 6) {
        return false;
    }
    for (char c : raw) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    out_code6.assign(raw.data(), raw.size());
    return true;
}

ParsedServerBundle parse_server_bundle_input(std::string_view raw_input, uint16_t default_port)
{
    ParsedServerBundle out{};
    std::string_view s = trim_ascii(raw_input);
    if (s.empty()) {
        out.error_message = "请输入服务器地址（如 pf.example.com）";
        return out;
    }

    bool explicit_https = false;
    bool explicit_http = false;
    if (starts_with_icase(s, "https://")) {
        explicit_https = true;
        s.remove_prefix(8);
    } else if (starts_with_icase(s, "playfast://")) {
        explicit_https = true;
        s.remove_prefix(11);
    } else if (starts_with_icase(s, "http://")) {
        explicit_http = true;
        s.remove_prefix(7);
    }

    std::string_view fragment;
    const size_t hash_pos = s.find('#');
    if (hash_pos != std::string_view::npos) {
        fragment = s.substr(hash_pos + 1);
        s = s.substr(0, hash_pos);
    }
    const size_t q_pos = s.find('?');
    if (q_pos != std::string_view::npos) {
        if (fragment.empty()) {
            fragment = s.substr(q_pos + 1);
        }
        s = s.substr(0, q_pos);
    }
    const size_t slash_pos = s.find('/');
    if (slash_pos != std::string_view::npos) {
        s = s.substr(0, slash_pos);
    }
    s = trim_ascii(s);
    if (s.empty()) {
        out.error_message = "服务器地址不能为空";
        return out;
    }
    if (s.find('@') != std::string_view::npos) {
        out.error_message = "请填写干净的服务器域名（如 pf.example.com）";
        return out;
    }

    std::string_view host_part = s;
    std::string_view port_part;
    if (s.front() == '[') {
        const size_t rb = s.find(']');
        if (rb == std::string_view::npos) {
            out.error_message = "IPv6 地址缺少右括号 ']'";
            return out;
        }
        host_part = s.substr(1, rb - 1);
        if (rb + 1 < s.size()) {
            if (s[rb + 1] != ':') {
                out.error_message = "IPv6 地址端口分隔符无效";
                return out;
            }
            port_part = s.substr(rb + 2);
        }
    } else {
        const size_t colon = s.rfind(':');
        if (colon != std::string_view::npos && s.find(':') == colon) {
            host_part = s.substr(0, colon);
            port_part = s.substr(colon + 1);
        }
    }

    if (host_part.empty()) {
        out.error_message = "服务器域名或 IP 不能为空";
        return out;
    }
    std::string lower_host;
    lower_host.reserve(host_part.size());
    for (unsigned char c : host_part) {
        if (c <= 0x20u || c >= 0x7Fu || c == '/' || c == '?' || c == '#' || c == '\\') {
            out.error_message = "服务器地址包含非法字符";
            return out;
        }
        if (c >= 'A' && c <= 'Z') {
            lower_host.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            lower_host.push_back(static_cast<char>(c));
        }
    }

    if (explicit_http) {
        out.use_tls = false;
    } else if (explicit_https) {
        out.use_tls = true;
    } else if (is_loopback_host(lower_host)) {
        out.use_tls = false;
    } else {
        out.use_tls = true;
    }

    if (!port_part.empty()) {
        if (port_part.size() > 5) {
            out.error_message = "服务器端口号超出范围（1~65535）";
            return out;
        }
        uint32_t p = 0;
        for (char c : port_part) {
            if (c < '0' || c > '9') {
                out.error_message = "服务器端口必须是数字";
                return out;
            }
            p = p * 10u + static_cast<uint32_t>(c - '0');
        }
        if (p == 0 || p > 65535u) {
            out.error_message = "服务器端口号必须在 1~65535 之间";
            return out;
        }
        out.port = static_cast<uint16_t>(p);
    } else if (out.use_tls) {
        out.port = (default_port != 0) ? default_port : 443;
    } else {
        out.port = explicit_http ? 80 : 36882;
    }

    while (!fragment.empty()) {
        const size_t amp = fragment.find('&');
        const std::string_view kv = (amp == std::string_view::npos) ? fragment : fragment.substr(0, amp);
        fragment = (amp == std::string_view::npos) ? std::string_view{} : fragment.substr(amp + 1);
        const size_t eq = kv.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view k = trim_ascii(kv.substr(0, eq));
        const std::string_view v = trim_ascii(kv.substr(eq + 1));
        if ((k == "inv" || k == "invite") && !v.empty()) {
            std::string inv;
            inv.reserve(v.size());
            for (char c : v) {
                if (c >= 'a' && c <= 'z') {
                    inv.push_back(static_cast<char>(c - 'a' + 'A'));
                } else if (c > 0x20 && c < 0x7F) {
                    inv.push_back(c);
                }
            }
            out.invite_code = std::move(inv);
        }
    }

    out.host = std::move(lower_host);
    const bool ipv6 = (out.host.find(':') != std::string::npos);
    const std::string host_disp = ipv6 ? ("[" + out.host + "]") : out.host;
    if (out.use_tls) {
        out.normalized_address = (out.port == 443) ? host_disp : (host_disp + ":" + std::to_string(out.port));
    } else {
        out.normalized_address =
            (out.port == 80) ? ("http://" + host_disp) : ("http://" + host_disp + ":" + std::to_string(out.port));
    }
    out.ok = true;
    return out;
}

std::string dump_parsed_server_bundle_json(const ParsedServerBundle &bundle)
{
    pf::json::Object obj;
    obj["ok"] = bundle.ok;
    obj["use_tls"] = bundle.use_tls;
    obj["host"] = bundle.host;
    obj["port"] = static_cast<int64_t>(bundle.port);
    obj["normalized_address"] = bundle.normalized_address;
    obj["invite_code"] = bundle.invite_code;
    obj["error_message"] = bundle.error_message;
    return pf::json::stringify(pf::json::Value(std::move(obj)), false);
}

std::string build_server_web_portal_url(std::string_view raw_input, uint16_t default_port)
{
    const ParsedServerBundle parsed = parse_server_bundle_input(raw_input, default_port);
    if (!parsed.ok || parsed.host.empty()) {
        return {};
    }
    const bool ipv6 = (parsed.host.find(':') != std::string::npos);
    const std::string host_disp = ipv6 ? ("[" + parsed.host + "]") : parsed.host;
    if (parsed.use_tls) {
        return (parsed.port == 443) ? ("https://" + host_disp + "/")
                                    : ("https://" + host_disp + ":" + std::to_string(parsed.port) + "/");
    }
    return (parsed.port == 80) ? ("http://" + host_disp + "/")
                               : ("http://" + host_disp + ":" + std::to_string(parsed.port) + "/");
}

} // namespace pf::client
