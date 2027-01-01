#include "playfast/client_common.h"

#include "json_lite.h"
#include "playfast/server_key.h"
#include "utf8_util.h"

#include <algorithm>

namespace pf::client {
namespace {

bool is_digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

bool is_alpha_num(char c) noexcept
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ipv4_octet(std::string_view seg) noexcept
{
    if (seg.empty() || seg.size() > 3) {
        return false;
    }
    if (seg.size() > 1 && seg[0] == '0') {
        return false;
    }
    int val = 0;
    for (char c : seg) {
        if (!is_digit(c)) {
            return false;
        }
        val = val * 10 + (c - '0');
    }
    return val >= 0 && val <= 255;
}

std::vector<std::string_view> split_char(std::string_view s, char delim)
{
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = s.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

} // namespace

bool is_valid_device_id_strict(std::string_view raw)
{
    if (raw.size() < 9 || raw.size() > 32) {
        return false;
    }
    bool has_nonzero = false;
    for (char c : raw) {
        if (!is_digit(c)) {
            return false;
        }
        if (c != '0') {
            has_nonzero = true;
        }
    }
    return has_nonzero;
}

bool is_valid_device_id_input(std::string_view raw)
{
    std::string cleaned;
    cleaned.reserve(raw.size());
    for (char c : raw) {
        if (!is_ascii_space(static_cast<unsigned char>(c)) && c != '-') {
            cleaned.push_back(c);
        }
    }
    return is_valid_device_id_strict(cleaned);
}

std::string normalize_device_id(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (is_digit(c)) {
            out.push_back(c);
        }
    }
    return out;
}

std::string format_device_id(std::string_view raw)
{
    const std::string digits = normalize_device_id(raw);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (i % 3) == 0) {
            out.push_back(' ');
        }
        out.push_back(digits[i]);
    }
    return out;
}

bool is_valid_access_code(std::string_view raw)
{
    if (raw.size() != 8) {
        return false;
    }
    for (char c : raw) {
        if (!is_alpha_num(c)) {
            return false;
        }
    }
    return true;
}

bool is_valid_unlock_secret(std::string_view raw)
{
    if (raw.empty() || raw.size() > kMaxUnlockSecretBytes) {
        return false;
    }
    for (unsigned char c : raw) {
        if (c < 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return is_valid_utf8(raw);
}

std::string normalize_unlock_kind(std::string_view raw)
{
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "pin") {
        return "pin";
    }
    return "password";
}

bool is_valid_cert_fingerprint(std::string_view raw, bool allow_uppercase)
{
    if (raw.size() != 64) {
        return false;
    }
    for (char c : raw) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (allow_uppercase && c >= 'A' && c <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string normalize_cert_fingerprint(std::string_view raw)
{
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    return is_valid_cert_fingerprint(lower, false) ? lower : std::string{};
}

bool is_valid_direct_ip_target(std::string_view target)
{
    const std::string_view trimmed = trim_ascii(target);
    if (trimmed.empty()) {
        return false;
    }
    const auto parts = split_char(trimmed, ':');
    if (parts.empty() || parts.size() > 2) {
        return false;
    }
    const std::string_view ip = parts[0];
    if (ip == "0.0.0.0") {
        return false;
    }
    const auto octets = split_char(ip, '.');
    if (octets.size() != 4) {
        return false;
    }
    for (const auto &oct : octets) {
        if (!is_ipv4_octet(oct)) {
            return false;
        }
    }
    if (parts.size() == 2) {
        const std::string_view port_str = parts[1];
        if (port_str.empty() || port_str.size() > 5 || port_str[0] == '0') {
            return false;
        }
        int port = 0;
        for (char c : port_str) {
            if (!is_digit(c)) {
                return false;
            }
            port = port * 10 + (c - '0');
        }
        if (port < 1 || port > 65535) {
            return false;
        }
    }
    return true;
}

std::pair<std::string, std::string> split_server_key_and_address(std::string_view raw)
{
    const std::string_view trimmed = trim_ascii(raw);
    const size_t at = trimmed.find('@');
    if (at != std::string_view::npos && at >= 1 && at + 1 < trimmed.size()) {
        return {std::string(trim_ascii(trimmed.substr(0, at))), std::string(trim_ascii(trimmed.substr(at + 1)))};
    }
    return {{}, std::string(trimmed)};
}

bool is_valid_server_key(std::string_view key)
{
    return pf::valid_server_key(trim_ascii(key));
}

bool normalize_server_address_and_key(std::string &address, std::string &key)
{
    address = std::string(trim_ascii(address));
    key = std::string(trim_ascii(key));
    const size_t at = address.find('@');
    if (at != std::string::npos) {
        const std::string embedded(trim_ascii(std::string_view(address).substr(0, at)));
        const std::string rest(trim_ascii(std::string_view(address).substr(at + 1)));
        address = rest;
        if (embedded.empty() || (!key.empty() && key != embedded)) {
            return false;
        }
        key = embedded;
    }
    if (address.empty()) {
        return key.empty();
    }
    for (unsigned char c : address) {
        if (c == '@' || c <= 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return pf::valid_server_key(key);
}

std::string sanitize_host_name(std::string_view raw)
{
    std::string cleaned;
    cleaned.reserve(raw.size());
    size_t pos = 0;
    uint32_t cp = 0;
    while (utf8_next_codepoint(raw, pos, cp)) {
        if (cp >= 0x20u && cp != 0x7Fu) {
            utf8_append_codepoint(cleaned, cp);
        }
    }
    const std::string_view trimmed = trim_ascii(cleaned);
    std::string out;
    out.reserve(std::min<size_t>(trimmed.size(), 128));
    size_t tpos = 0;
    size_t cp_count = 0;
    while (cp_count < 128 && utf8_next_codepoint(trimmed, tpos, cp)) {
        utf8_append_codepoint(out, cp);
        ++cp_count;
    }
    return out;
}

std::string normalize_platform(std::string_view raw, std::string_view fallback)
{
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "windows" || lower == "win" || lower == "win32") return "windows";
    if (lower == "macos" || lower == "mac" || lower == "osx" || lower == "darwin") return "macos";
    if (lower == "linux") return "linux";
    if (lower == "android") return "android";
    if (lower == "ios" || lower == "ipados" || lower == "iphoneos") return "ios";
    return std::string(fallback);
}

bool device_matches_query(std::string_view device_id, std::string_view host_name, std::string_view query)
{
    const std::string_view trimmed = trim_ascii(query);
    if (trimmed.empty()) {
        return true;
    }
    const std::string needle = to_lower_ascii(trimmed);
    const std::string lower_name = to_lower_ascii(host_name);
    if (lower_name.find(needle) != std::string::npos) {
        return true;
    }
    const std::string lower_id = to_lower_ascii(device_id);
    if (lower_id.find(needle) != std::string::npos) {
        return true;
    }
    auto strip_sep = [](std::string_view s) {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s) {
            if (c != ' ' && c != '-' && c != '_' && c != '\t') {
                out.push_back(static_cast<char>(std::tolower(c)));
            }
        }
        return out;
    };
    const std::string compact_needle = strip_sep(trimmed);
    if (compact_needle.empty()) {
        return true;
    }
    return strip_sep(device_id).find(compact_needle) != std::string::npos
        || strip_sep(host_name).find(compact_needle) != std::string::npos;
}

std::string normalize_codec_name(std::string_view raw)
{
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "h264" || lower == "h.264" || lower == "avc") return "h264";
    if (lower == "hevc" || lower == "h265" || lower == "h.265") return "hevc";
    if (lower == "av1") return "av1";
    return {};
}

int codec_name_to_id(std::string_view raw)
{
    const std::string norm = normalize_codec_name(raw);
    if (norm == "h264") return 1;
    if (norm == "hevc") return 2;
    if (norm == "av1") return 3;
    return 0;
}

std::string codec_id_to_name(int codec_id)
{
    switch (codec_id) {
    case 1:
        return "h264";
    case 2:
        return "hevc";
    case 3:
        return "av1";
    default:
        return {};
    }
}

std::optional<AuthenticatedPeer> parse_authenticated_event(std::string_view line)
{
    const std::string_view trimmed = trim_ascii(line);
    const auto parts = split_char(trimmed, ' ');
    if (parts.size() < 3 || parts.size() > 5 || parts[0] != "PF_AUTHENTICATED") {
        return std::nullopt;
    }
    if (!is_valid_device_id_strict(parts[1]) || !is_valid_cert_fingerprint(parts[2], false)) {
        return std::nullopt;
    }
    AuthenticatedPeer peer;
    peer.device_id = std::string(parts[1]);
    peer.cert_fingerprint = std::string(parts[2]);
    if (parts.size() >= 4 && parts[3] != "-") {
        peer.host_name = sanitize_host_name(percent_decode(parts[3]));
    }
    if (parts.size() == 5) {
        peer.platform = normalize_platform(percent_decode(parts[4]), "");
    }
    return peer;
}

const SavedDeviceRecord *DeviceHistoryStore::find(std::string_view device_id) const
{
    const std::string id = normalize_device_id(device_id);
    for (const auto &d : devices_) {
        if (d.device_id == id) {
            return &d;
        }
    }
    return nullptr;
}

void DeviceHistoryStore::sort_and_trim()
{
    std::stable_sort(devices_.begin(), devices_.end(), [](const SavedDeviceRecord &a, const SavedDeviceRecord &b) {
        return a.last_connected_epoch_ms > b.last_connected_epoch_ms;
    });
    if (devices_.size() > kMaxSavedDevices) {
        devices_.resize(kMaxSavedDevices);
    }
}

bool DeviceHistoryStore::upsert_confirmed(const SavedDeviceRecord &entry, bool preserve_existing_fields)
{
    const std::string id = normalize_device_id(entry.device_id);
    if (!is_valid_device_id_strict(id)) {
        return false;
    }
    const std::string fp = normalize_cert_fingerprint(entry.cert_fingerprint);

    SavedDeviceRecord updated;
    updated.device_id = id;
    updated.host_name = sanitize_host_name(entry.host_name);
    updated.platform = normalize_platform(entry.platform, "");
    updated.cert_fingerprint = fp;
    updated.last_connected_epoch_ms = entry.last_connected_epoch_ms;
    updated.encrypted_access_code = entry.encrypted_access_code;
    updated.preferred_codec = normalize_codec_name(entry.preferred_codec);
    updated.preferred_chroma_444 = !updated.preferred_codec.empty() && entry.preferred_chroma_444;
    updated.last_direct_address = std::string(trim_ascii(entry.last_direct_address));
    updated.encrypted_unlock_secret = entry.encrypted_unlock_secret;
    updated.unlock_kind = normalize_unlock_kind(entry.unlock_kind);
    updated.auto_unlock = entry.auto_unlock;

    auto it = std::find_if(devices_.begin(), devices_.end(), [&](const SavedDeviceRecord &d) {
        return d.device_id == id;
    });
    if (it != devices_.end()) {
        const SavedDeviceRecord prev = *it;
        const bool same_fp = fp.empty() || prev.cert_fingerprint.empty() || prev.cert_fingerprint == fp;
        if (preserve_existing_fields && same_fp) {
            if (updated.host_name.empty()) updated.host_name = prev.host_name;
            if (updated.platform.empty()) updated.platform = prev.platform;
            if (updated.cert_fingerprint.empty()) updated.cert_fingerprint = prev.cert_fingerprint;
            if (updated.encrypted_access_code.empty()) updated.encrypted_access_code = prev.encrypted_access_code;
            if (updated.preferred_codec.empty()) {
                updated.preferred_codec = prev.preferred_codec;
                updated.preferred_chroma_444 = prev.preferred_chroma_444;
            }
            if (updated.last_direct_address.empty()) updated.last_direct_address = prev.last_direct_address;
            if (updated.encrypted_unlock_secret.empty() && !prev.encrypted_unlock_secret.empty()) {
                updated.encrypted_unlock_secret = prev.encrypted_unlock_secret;
                updated.unlock_kind = normalize_unlock_kind(prev.unlock_kind);
                updated.auto_unlock = prev.auto_unlock;
            }
        } else if (!same_fp) {
            // 证书指纹变更时强制清空旧解锁凭据，杜绝向冒充/重装主机重放本地密码。
            updated.encrypted_unlock_secret.clear();
        }
        devices_.erase(it);
    }

    devices_.insert(devices_.begin(), std::move(updated));
    sort_and_trim();
    return true;
}

bool DeviceHistoryStore::set_preferred_format(std::string_view device_id, std::string_view codec_name, bool chroma_444)
{
    const std::string norm = normalize_codec_name(codec_name);
    if (norm.empty()) {
        return false;
    }
    const std::string id = normalize_device_id(device_id);
    for (auto &d : devices_) {
        if (d.device_id == id) {
            if (d.preferred_codec == norm && d.preferred_chroma_444 == chroma_444) {
                return false;
            }
            d.preferred_codec = norm;
            d.preferred_chroma_444 = chroma_444;
            return true;
        }
    }
    return false;
}

bool DeviceHistoryStore::set_direct_address(std::string_view device_id, std::string_view direct_address)
{
    const std::string clean(trim_ascii(direct_address));
    if (!is_valid_direct_ip_target(clean)) {
        return false;
    }
    const std::string id = normalize_device_id(device_id);
    for (auto &d : devices_) {
        if (d.device_id == id) {
            if (d.last_direct_address == clean) {
                return false;
            }
            d.last_direct_address = clean;
            return true;
        }
    }
    return false;
}

bool DeviceHistoryStore::set_unlock_credential(std::string_view device_id, std::string_view encrypted_unlock_secret,
                                               std::string_view unlock_kind, bool auto_unlock)
{
    const std::string id = normalize_device_id(device_id);
    const std::string norm_kind = normalize_unlock_kind(unlock_kind);
    for (auto &d : devices_) {
        if (d.device_id == id) {
            if (!encrypted_unlock_secret.empty()) {
                d.encrypted_unlock_secret.assign(encrypted_unlock_secret);
            }
            if (d.encrypted_unlock_secret.empty()) {
                return false;
            }
            d.unlock_kind = norm_kind;
            d.auto_unlock = auto_unlock;
            return true;
        }
    }
    return false;
}

bool DeviceHistoryStore::clear_unlock_credential(std::string_view device_id)
{
    const std::string id = normalize_device_id(device_id);
    for (auto &d : devices_) {
        if (d.device_id == id) {
            const bool had = !d.encrypted_unlock_secret.empty();
            d.encrypted_unlock_secret.clear();
            d.unlock_kind = "password";
            d.auto_unlock = true;
            return had;
        }
    }
    return false;
}

bool DeviceHistoryStore::clear_credential(std::string_view device_id, std::string_view expected_fingerprint)
{
    const std::string id = normalize_device_id(device_id);
    const std::string exp_fp = to_lower_ascii(trim_ascii(expected_fingerprint));
    for (auto &d : devices_) {
        if (d.device_id == id && (exp_fp.empty() || d.cert_fingerprint == exp_fp)) {
            d.encrypted_access_code.clear();
            return true;
        }
    }
    return false;
}

bool DeviceHistoryStore::remove(std::string_view device_id)
{
    const std::string id = normalize_device_id(device_id);
    const size_t before = devices_.size();
    devices_.erase(std::remove_if(devices_.begin(), devices_.end(), [&](const SavedDeviceRecord &d) {
                       return d.device_id == id;
                   }),
                   devices_.end());
    return devices_.size() != before;
}

ReconnectRoute DeviceHistoryStore::resolve_reconnect_route(std::string_view device_id,
                                                           bool has_configured_server) const
{
    const SavedDeviceRecord *d = find(device_id);
    if (d == nullptr) {
        return {};
    }
    if (has_configured_server) {
        return {ReconnectRouteKind::ServerRelay, d->device_id, d->cert_fingerprint};
    }
    if (!d->last_direct_address.empty()) {
        return {ReconnectRouteKind::DirectIp, d->last_direct_address, d->cert_fingerprint};
    }
    return {};
}

std::string DeviceHistoryStore::to_json(std::string_view default_platform) const
{
    json::Value::Array arr;
    arr.reserve(devices_.size());
    for (const auto &d : devices_) {
        json::Value o = json::Value::make_object();
        o.set("id", d.device_id);
        o.set("hostName", d.host_name);
        o.set("platform", normalize_platform(d.platform, default_platform));
        o.set("fingerprint", d.cert_fingerprint);
        o.set("lastConnected", d.last_connected_epoch_ms);
        o.set("encCode", d.encrypted_access_code);
        o.set("preferredCodec", codec_name_to_id(d.preferred_codec));
        o.set("preferredChroma444", d.preferred_chroma_444);
        o.set("directAddr", d.last_direct_address);
        o.set("encUnlock", d.encrypted_unlock_secret);
        o.set("unlockKind", normalize_unlock_kind(d.unlock_kind));
        o.set("autoUnlock", d.auto_unlock);
        arr.push_back(std::move(o));
    }
    return json::dump(json::Value(std::move(arr)));
}

void DeviceHistoryStore::from_json(std::string_view json_utf8, std::string_view default_platform)
{
    devices_.clear();
    auto parsed = json::parse(json_utf8);
    if (!parsed || !parsed->is_array()) {
        return;
    }
    for (const auto &item : parsed->as_array()) {
        if (!item.is_object()) {
            continue;
        }
        const std::string id = normalize_device_id(item.get_string("id"));
        if (!is_valid_device_id_strict(id) || find(id) != nullptr) {
            continue;
        }
        SavedDeviceRecord rec;
        rec.device_id = id;
        rec.host_name = sanitize_host_name(item.get_string("hostName"));
        rec.platform = normalize_platform(item.get_string("platform"), default_platform);
        rec.cert_fingerprint = normalize_cert_fingerprint(item.get_string("fingerprint"));
        rec.last_connected_epoch_ms = item.get_int("lastConnected", 0);
        rec.encrypted_access_code = item.get_string("encCode");
        if (const auto *codec_val = item.find("preferredCodec")) {
            if (codec_val->is_string()) {
                rec.preferred_codec = normalize_codec_name(codec_val->as_string());
            } else if (codec_val->is_number()) {
                rec.preferred_codec = codec_id_to_name(static_cast<int>(codec_val->as_int(0)));
            }
        }
        rec.preferred_chroma_444 = !rec.preferred_codec.empty() && item.get_bool("preferredChroma444", false);
        rec.last_direct_address = std::string(trim_ascii(item.get_string("directAddr")));
        rec.encrypted_unlock_secret = item.get_string("encUnlock");
        rec.unlock_kind = normalize_unlock_kind(item.get_string("unlockKind"));
        rec.auto_unlock = item.get_bool("autoUnlock", true);
        devices_.push_back(std::move(rec));
    }
    sort_and_trim();
}

} // namespace pf::client
