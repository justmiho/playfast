#include "playfast/client_common.h"

#include <algorithm>
#include <cctype>

namespace pf::client {

namespace {

std::string ascii_lower_trimmed(std::string_view raw)
{
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1])) != 0) {
        --end;
    }
    std::string out;
    out.reserve(end - begin);
    for (size_t i = begin; i < end; ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i]))));
    }
    return out;
}

} // namespace

std::string normalize_resolution_mode(std::string_view raw)
{
    const std::string s = ascii_lower_trimmed(raw);
    if (s == "match_device" || s == "match_local" || s == "device") {
        return "match_device";
    }
    if (s == "adaptive" || s == "window" || s == "auto") {
        return "adaptive";
    }
    if (s == "cap_2160p" || s == "2160p" || s == "4k") {
        return "cap_2160p";
    }
    if (s == "cap_1440p" || s == "1440p" || s == "2k") {
        return "cap_1440p";
    }
    if (s == "cap_1080p" || s == "1080p") {
        return "cap_1080p";
    }
    if (s == "cap_720p" || s == "720p") {
        return "cap_720p";
    }
    return "native";
}

std::string normalize_bitrate_mode(std::string_view raw)
{
    const std::string s = ascii_lower_trimmed(raw);
    if (s == "fixed" || s == "cbr" || s == "manual") {
        return "fixed";
    }
    return "auto";
}

uint32_t clamp_stream_bitrate_kbps(uint32_t bitrate_kbps)
{
    if (bitrate_kbps == 0) {
        return kStreamDefaultBitrateKbps;
    }
    return std::clamp(bitrate_kbps, kStreamMinBitrateKbps, kStreamMaxBitrateKbps);
}

StreamViewTarget compute_effective_view_size(std::string_view resolution_mode, uint32_t viewport_w,
                                             uint32_t viewport_h, uint32_t remote_phys_w, uint32_t remote_phys_h)
{
    const std::string mode = normalize_resolution_mode(resolution_mode);
    if (mode == "native" || mode == "match_device") {
        return {0u, 0u};
    }
    if (mode == "adaptive") {
        if (viewport_w == 0 || viewport_h == 0) {
            return {0u, 0u};
        }
        return {viewport_w, viewport_h};
    }

    uint32_t cap_long = 0;
    uint32_t cap_short = 0;
    if (mode == "cap_2160p") {
        cap_long = 3840u;
        cap_short = 2160u;
    } else if (mode == "cap_1440p") {
        cap_long = 2560u;
        cap_short = 1440u;
    } else if (mode == "cap_1080p") {
        cap_long = 1920u;
        cap_short = 1080u;
    } else if (mode == "cap_720p") {
        cap_long = 1280u;
        cap_short = 720u;
    } else {
        return {0u, 0u};
    }

    // 若被控端为竖屏（高 > 宽），将分辨率上限的长短边自动对齐竖屏方向，避免过度缩窄。
    if (remote_phys_w > 0 && remote_phys_h > 0 && remote_phys_h > remote_phys_w) {
        return {cap_short, cap_long};
    }
    return {cap_long, cap_short};
}

} // namespace pf::client
