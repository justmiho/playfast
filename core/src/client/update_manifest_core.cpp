#include "playfast/client_common.h"

#include "json_lite.h"
#include "utf8_util.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace pf::client {
namespace {

constexpr const char *kDefaultGithubBase = "https://github.com/justmiho/playfast/releases/latest/download/";
constexpr const char *kMirrorGhfastBase =
    "https://ghfast.top/https://github.com/justmiho/playfast/releases/latest/download/";
constexpr const char *kMirrorGhproxyBase =
    "https://gh-proxy.com/https://github.com/justmiho/playfast/releases/latest/download/";

std::pair<std::string, std::string> strip_version_decorations(std::string_view raw)
{
    std::string_view s = trim_ascii(raw);
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) {
        s.remove_prefix(1);
    }
    const size_t plus_pos = s.find('+');
    if (plus_pos != std::string_view::npos) {
        s = s.substr(0, plus_pos);
    }
    const size_t dash_pos = s.find('-');
    if (dash_pos != std::string_view::npos) {
        return {std::string(trim_ascii(s.substr(0, dash_pos))), std::string(trim_ascii(s.substr(dash_pos + 1)))};
    }
    return {std::string(trim_ascii(s)), {}};
}

std::vector<std::string_view> split_dot_nonempty(std::string_view s)
{
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start < s.size()) {
        const size_t pos = s.find('.', start);
        const std::string_view seg = (pos == std::string_view::npos) ? s.substr(start) : s.substr(start, pos - start);
        if (!seg.empty()) {
            parts.push_back(seg);
        }
        if (pos == std::string_view::npos) {
            break;
        }
        start = pos + 1;
    }
    return parts;
}

bool parse_strict_uint64(std::string_view token, uint64_t &out)
{
    if (token.empty()) {
        return false;
    }
    uint64_t acc = 0;
    for (char c : token) {
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (acc > (std::numeric_limits<uint64_t>::max() - digit) / 10u) {
            return false;
        }
        acc = acc * 10u + digit;
    }
    out = acc;
    return true;
}

int compare_ascii_icase(std::string_view a, std::string_view b) noexcept
{
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca < cb) return -1;
        if (ca > cb) return 1;
    }
    if (a.size() < b.size()) return -1;
    if (a.size() > b.size()) return 1;
    return 0;
}

} // namespace

std::string normalize_update_source_id(std::string_view raw)
{
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "ghfast") return "ghfast";
    if (lower == "ghproxy") return "ghproxy";
    if (lower == "custom") return "custom";
    return "github";
}

std::string normalize_base_url(std::string_view raw)
{
    std::string_view s = trim_ascii(raw);
    while (!s.empty() && s.back() == '/') {
        s.remove_suffix(1);
    }
    if (s.empty()) {
        return {};
    }
    std::string out(s);
    out.push_back('/');
    return out;
}

std::string resolve_update_base_url(std::string_view source_id, std::string_view custom_url)
{
    const std::string id = normalize_update_source_id(source_id);
    if (id == "ghfast") return kMirrorGhfastBase;
    if (id == "ghproxy") return kMirrorGhproxyBase;
    if (id == "custom") return normalize_base_url(custom_url);
    return kDefaultGithubBase;
}

std::string join_update_url(std::string_view base_url, std::string_view relative_or_absolute)
{
    std::string_view rel = trim_ascii(relative_or_absolute);
    if (starts_with_icase_ascii(rel, "https://") || starts_with_icase_ascii(rel, "http://")) {
        return std::string(rel);
    }
    const std::string base = normalize_base_url(base_url);
    if (base.empty()) {
        return std::string(rel);
    }
    while (!rel.empty() && rel.front() == '/') {
        rel.remove_prefix(1);
    }
    return base + std::string(rel);
}

int compare_versions(std::string_view lhs, std::string_view rhs)
{
    const auto [core_a, pre_a] = strip_version_decorations(lhs);
    const auto [core_b, pre_b] = strip_version_decorations(rhs);
    if (core_a.empty() && core_b.empty()) return 0;
    if (core_a.empty()) return -1;
    if (core_b.empty()) return 1;

    const auto parts_a = split_dot_nonempty(core_a);
    const auto parts_b = split_dot_nonempty(core_b);
    const size_t max_parts = std::max(parts_a.size(), parts_b.size());
    for (size_t i = 0; i < max_parts; ++i) {
        const std::string_view seg_a = (i < parts_a.size()) ? parts_a[i] : "0";
        const std::string_view seg_b = (i < parts_b.size()) ? parts_b[i] : "0";
        uint64_t num_a = 0;
        uint64_t num_b = 0;
        const bool ok_a = parse_strict_uint64(seg_a, num_a);
        const bool ok_b = parse_strict_uint64(seg_b, num_b);
        if (ok_a && ok_b) {
            if (num_a < num_b) return -1;
            if (num_a > num_b) return 1;
        } else {
            const int cmp = compare_ascii_icase(seg_a, seg_b);
            if (cmp != 0) return cmp;
        }
    }

    if (pre_a.empty() && pre_b.empty()) return 0;
    if (pre_a.empty()) return 1;
    if (pre_b.empty()) return -1;

    const auto pre_parts_a = split_dot_nonempty(pre_a);
    const auto pre_parts_b = split_dot_nonempty(pre_b);
    const size_t min_pre = std::min(pre_parts_a.size(), pre_parts_b.size());
    for (size_t i = 0; i < min_pre; ++i) {
        uint64_t num_a = 0;
        uint64_t num_b = 0;
        const bool ok_a = parse_strict_uint64(pre_parts_a[i], num_a);
        const bool ok_b = parse_strict_uint64(pre_parts_b[i], num_b);
        if (ok_a && ok_b) {
            if (num_a < num_b) return -1;
            if (num_a > num_b) return 1;
        } else if (ok_a != ok_b) {
            return ok_a ? -1 : 1;
        } else {
            const int cmp = pre_parts_a[i].compare(pre_parts_b[i]);
            if (cmp < 0) return -1;
            if (cmp > 0) return 1;
        }
    }
    if (pre_parts_a.size() < pre_parts_b.size()) return -1;
    if (pre_parts_a.size() > pre_parts_b.size()) return 1;
    return 0;
}

std::string sanitize_package_file_name(std::string_view raw, std::string_view required_ext)
{
    const std::string_view trimmed = trim_ascii(raw);
    if (trimmed.empty()) {
        return {};
    }
    if (trimmed.find('/') != std::string_view::npos || trimmed.find('\\') != std::string_view::npos ||
        trimmed.find("..") != std::string_view::npos) {
        return {};
    }
    for (unsigned char c : trimmed) {
        if (c < 0x20u || c == 0x7Fu) {
            return {};
        }
    }
    if (!required_ext.empty() && !ends_with_icase_ascii(trimmed, required_ext)) {
        return {};
    }
    return std::string(trimmed);
}

bool should_sweep_cached_apk(std::string_view file_name, std::string_view current_version)
{
    const std::string_view name = trim_ascii(file_name);
    if (ends_with_icase_ascii(name, ".part") || ends_with_icase_ascii(name, ".tmp")) {
        return true;
    }
    constexpr std::string_view kPrefix = "playfast-android-arm64-";
    constexpr std::string_view kReleaseSuffix = "-release.apk";
    constexpr std::string_view kDebugSuffix = "-debug.apk";
    if (!starts_with_icase_ascii(name, kPrefix)) {
        return false;
    }
    std::string_view pkg_ver;
    if (ends_with_icase_ascii(name, kReleaseSuffix) && name.size() > kPrefix.size() + kReleaseSuffix.size()) {
        pkg_ver = name.substr(kPrefix.size(), name.size() - kPrefix.size() - kReleaseSuffix.size());
    } else if (ends_with_icase_ascii(name, kDebugSuffix) && name.size() > kPrefix.size() + kDebugSuffix.size()) {
        pkg_ver = name.substr(kPrefix.size(), name.size() - kPrefix.size() - kDebugSuffix.size());
    } else {
        return false;
    }
    return compare_versions(pkg_ver, current_version) <= 0;
}

ManifestUpdateResult check_manifest_update(std::string_view manifest_json, std::string_view base_url,
                                           std::string_view current_version, std::string_view primary_pkg_key,
                                           std::string_view fallback_pkg_key, std::string_view required_ext,
                                           std::string_view missing_pkg_label)
{
    ManifestUpdateResult res;
    auto parsed = json::parse(manifest_json);
    if (!parsed || !parsed->is_object()) {
        res.error_message = "下载源返回的 manifest.json 格式无效";
        return res;
    }
    const json::Value *packages_obj = parsed->find("packages");
    if (packages_obj == nullptr || !packages_obj->is_object()) {
        res.error_message = "版本清单缺少 packages 字段";
        return res;
    }
    const json::Value *pkg_obj = packages_obj->find(primary_pkg_key);
    if ((pkg_obj == nullptr || !pkg_obj->is_object()) && !fallback_pkg_key.empty()) {
        pkg_obj = packages_obj->find(fallback_pkg_key);
    }
    if (pkg_obj == nullptr || !pkg_obj->is_object()) {
        if (!missing_pkg_label.empty()) {
            res.error_message = "当前下载源的版本清单中暂无 " + std::string(missing_pkg_label) + " 安装包";
        } else {
            res.error_message = "当前下载源的版本清单中暂无对应安装包";
        }
        return res;
    }

    const std::string root_ver(trim_ascii(parsed->get_string("version")));
    const std::string pkg_ver(trim_ascii(pkg_obj->get_string("version")));
    const std::string remote_ver = pkg_ver.empty() ? root_ver : pkg_ver;
    if (remote_ver.empty()) {
        res.error_message = "版本清单缺少有效的版本号字段";
        return res;
    }

    if (const json::Value *ai_obj = packages_obj->find("ai-core"); ai_obj != nullptr && ai_obj->is_object()) {
        res.ai_core_version = std::string(trim_ascii(ai_obj->get_string("version")));
    }

    const std::string cur_ver(trim_ascii(current_version));
    if (compare_versions(cur_ver, remote_ver) >= 0) {
        res.status = ManifestUpdateStatus::UpToDate;
        res.version = cur_ver;
        return res;
    }

    const std::string file_name = sanitize_package_file_name(pkg_obj->get_string("file"), required_ext);
    const std::string sha256 = to_lower_ascii(trim_ascii(pkg_obj->get_string("sha256")));
    if (file_name.empty() || !is_valid_sha256_hex(sha256)) {
        res.error_message = "发现新版本 v" + remote_ver + "，但清单缺少有效的安装包或 SHA-256 校验值";
        return res;
    }

    int64_t size_bytes = 0;
    if (const json::Value *sz = pkg_obj->find("size"); sz != nullptr && sz->is_number()) {
        size_bytes = std::max<int64_t>(0, sz->as_int(0));
    } else if (const json::Value *sz_b = pkg_obj->find("size_bytes"); sz_b != nullptr && sz_b->is_number()) {
        size_bytes = std::max<int64_t>(0, sz_b->as_int(0));
    }

    res.status = ManifestUpdateStatus::Available;
    res.version = remote_ver;
    res.file_name = file_name;
    res.sha256 = sha256;
    res.size_bytes = size_bytes;
    res.download_url = join_update_url(base_url, file_name);
    return res;
}

ManifestDataPackInfo parse_manifest_data_pack(std::string_view manifest_json, std::string_view base_url,
                                              std::string_view pkg_id)
{
    ManifestDataPackInfo info;
    auto parsed = json::parse(manifest_json);
    if (!parsed || !parsed->is_object()) {
        info.error_message = "下载源返回的 manifest.json 格式无效";
        return info;
    }
    const json::Value *packages_obj = parsed->find("packages");
    const json::Value *pkg_obj = (packages_obj != nullptr && packages_obj->is_object()) ? packages_obj->find(pkg_id) : nullptr;
    if (pkg_obj == nullptr || !pkg_obj->is_object()) {
        info.error_message = "当前下载源的清单中未包含 " + std::string(pkg_id) + " 数据包";
        return info;
    }
    const std::string file_name = sanitize_package_file_name(pkg_obj->get_string("file"));
    if (file_name.empty()) {
        info.error_message = "当前下载源的清单中未包含有效的 " + std::string(pkg_id) + " 文件名";
        return info;
    }
    const std::string root_ver(trim_ascii(parsed->get_string("version")));
    const std::string pkg_ver(trim_ascii(pkg_obj->get_string("version")));
    info.ok = true;
    info.file_name = file_name;
    info.sha256 = to_lower_ascii(trim_ascii(pkg_obj->get_string("sha256")));
    info.version = pkg_ver.empty() ? root_ver : pkg_ver;
    if (const json::Value *sz = pkg_obj->find("size"); sz != nullptr && sz->is_number()) {
        info.size_bytes = std::max<int64_t>(0, sz->as_int(0));
    } else if (const json::Value *sz_b = pkg_obj->find("size_bytes"); sz_b != nullptr && sz_b->is_number()) {
        info.size_bytes = std::max<int64_t>(0, sz_b->as_int(0));
    }
    info.download_url = join_update_url(base_url, file_name);
    return info;
}

std::string dump_manifest_update_result_json(const ManifestUpdateResult &res)
{
    json::Value o = json::Value::make_object();
    const char *status_str = "error";
    if (res.status == ManifestUpdateStatus::UpToDate) {
        status_str = "up_to_date";
    } else if (res.status == ManifestUpdateStatus::Available) {
        status_str = "available";
    }
    o.set("status", status_str);
    o.set("version", res.version);
    o.set("fileName", res.file_name);
    o.set("sha256", res.sha256);
    o.set("sizeBytes", res.size_bytes);
    o.set("downloadUrl", res.download_url);
    o.set("aiCoreVersion", res.ai_core_version);
    o.set("errorMessage", res.error_message);
    return json::dump(o);
}

} // namespace pf::client
