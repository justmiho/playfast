#include "display_mode.h"

#include "../log.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <utility>

namespace pf::win {

namespace {

std::string disp_change_error_string(LONG rc)
{
    switch (rc) {
    case DISP_CHANGE_SUCCESSFUL:
        return "DISP_CHANGE_SUCCESSFUL";
    case DISP_CHANGE_RESTART:
        return "DISP_CHANGE_RESTART";
    case DISP_CHANGE_FAILED:
        return "DISP_CHANGE_FAILED";
    case DISP_CHANGE_BADMODE:
        return "DISP_CHANGE_BADMODE";
    case DISP_CHANGE_NOTUPDATED:
        return "DISP_CHANGE_NOTUPDATED";
    case DISP_CHANGE_BADFLAGS:
        return "DISP_CHANGE_BADFLAGS";
    case DISP_CHANGE_BADPARAM:
        return "DISP_CHANGE_BADPARAM";
    case DISP_CHANGE_BADDUALVIEW:
        return "DISP_CHANGE_BADDUALVIEW";
    default: {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "DISP_CHANGE(%ld)", rc);
        return buf;
    }
    }
}

bool mode_matches_orientation(const DEVMODEW &cur, const DEVMODEW &cand)
{
    const bool cur_has_orient = (cur.dmFields & DM_DISPLAYORIENTATION) != 0;
    const bool cand_has_orient = (cand.dmFields & DM_DISPLAYORIENTATION) != 0;
    if (cur_has_orient && cand_has_orient) {
        return cur.dmDisplayOrientation == cand.dmDisplayOrientation;
    }
    return true;
}

} // namespace

DisplayModeManager::~DisplayModeManager()
{
    restore_if_modified(nullptr);
}

bool DisplayModeManager::enumerate_modes(const wchar_t *device_name, uint32_t display_index,
                                         net::DisplayModesMsg &out_msg) const
{
    out_msg = {};
    out_msg.display_index = display_index;
    if (device_name == nullptr || device_name[0] == L'\0') {
        return false;
    }

    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsExW(device_name, ENUM_CURRENT_SETTINGS, &cur, 0)) {
        return false;
    }

    out_msg.current_width = cur.dmPelsWidth;
    out_msg.current_height = cur.dmPelsHeight;
    out_msg.current_refresh_hz = cur.dmDisplayFrequency;

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (has_saved_ && saved_device_ == device_name) {
            out_msg.modified = true;
            out_msg.original_width = saved_mode_.dmPelsWidth;
            out_msg.original_height = saved_mode_.dmPelsHeight;
        }
    }

    // 按 (width, height) 去重，保留该分辨率下支持的最高刷新率。
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> best_hz;
    if (cur.dmPelsWidth > 0 && cur.dmPelsHeight > 0) {
        best_hz[{cur.dmPelsWidth, cur.dmPelsHeight}] = cur.dmDisplayFrequency;
    }

    for (DWORD idx = 0;; ++idx) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(device_name, idx, &dm, 0)) {
            break;
        }
        if (dm.dmBitsPerPel != 32u || dm.dmPelsWidth == 0 || dm.dmPelsHeight == 0) {
            continue;
        }
        if (!mode_matches_orientation(cur, dm)) {
            continue;
        }
        const uint32_t long_edge = std::max<uint32_t>(dm.dmPelsWidth, dm.dmPelsHeight);
        const uint32_t short_edge = std::min<uint32_t>(dm.dmPelsWidth, dm.dmPelsHeight);
        const bool is_current = (dm.dmPelsWidth == cur.dmPelsWidth && dm.dmPelsHeight == cur.dmPelsHeight);
        if (!is_current && (long_edge < 800u || short_edge < 600u)) {
            continue;
        }
        const auto key = std::make_pair<uint32_t, uint32_t>(dm.dmPelsWidth, dm.dmPelsHeight);
        auto it = best_hz.find(key);
        if (it == best_hz.end() || dm.dmDisplayFrequency > it->second) {
            best_hz[key] = dm.dmDisplayFrequency;
        }
    }

    out_msg.modes.reserve(best_hz.size());
    for (const auto &[wh, hz] : best_hz) {
        out_msg.modes.push_back(net::DisplayModeItem{wh.first, wh.second, hz});
    }
    std::sort(out_msg.modes.begin(), out_msg.modes.end(),
              [](const net::DisplayModeItem &a, const net::DisplayModeItem &b) {
                  const uint64_t area_a = static_cast<uint64_t>(a.width) * static_cast<uint64_t>(a.height);
                  const uint64_t area_b = static_cast<uint64_t>(b.width) * static_cast<uint64_t>(b.height);
                  if (area_a != area_b) {
                      return area_a > area_b;
                  }
                  return a.width > b.width;
              });
    if (out_msg.modes.size() > net::kMaxDisplayModeCount) {
        out_msg.modes.resize(net::kMaxDisplayModeCount);
    }
    return true;
}

bool DisplayModeManager::apply_mode(const wchar_t *device_name, uint32_t width, uint32_t height, uint32_t refresh_hz,
                                    std::string &error)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (width == 0 && height == 0) {
        return restore_locked(&error);
    }
    if (device_name == nullptr || device_name[0] == L'\0' || width == 0 || height == 0) {
        error = "invalid display mode request";
        return false;
    }

    // 跨显示器修改时先恢复上一块被修改过的显示器，避免残留。
    if (has_saved_ && saved_device_ != device_name) {
        restore_locked(nullptr);
    }

    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsExW(device_name, ENUM_CURRENT_SETTINGS, &cur, 0)) {
        error = "EnumDisplaySettingsExW(ENUM_CURRENT_SETTINGS) failed";
        return false;
    }

    // 如果请求的就是原始模式，直接走标准恢复逻辑并清理 modified 状态。
    if (has_saved_ && saved_device_ == device_name && width == saved_mode_.dmPelsWidth
        && height == saved_mode_.dmPelsHeight
        && (refresh_hz == 0 || refresh_hz == saved_mode_.dmDisplayFrequency)) {
        return restore_locked(&error);
    }

    if (cur.dmPelsWidth == width && cur.dmPelsHeight == height
        && (refresh_hz == 0 || cur.dmDisplayFrequency == refresh_hz)) {
        return true;
    }

    DEVMODEW best{};
    bool found = false;
    for (DWORD idx = 0;; ++idx) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(device_name, idx, &dm, 0)) {
            break;
        }
        if (dm.dmBitsPerPel != 32u || dm.dmPelsWidth != width || dm.dmPelsHeight != height) {
            continue;
        }
        if (!mode_matches_orientation(cur, dm)) {
            continue;
        }
        if (refresh_hz != 0 && dm.dmDisplayFrequency != refresh_hz) {
            continue;
        }
        if (!found || dm.dmDisplayFrequency > best.dmDisplayFrequency) {
            best = dm;
            found = true;
        }
    }
    if (!found && refresh_hz != 0) {
        // 指定刷新率不匹配时，回退到该分辨率下的最高可用刷新率。
        for (DWORD idx = 0;; ++idx) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsExW(device_name, idx, &dm, 0)) {
                break;
            }
            if (dm.dmBitsPerPel != 32u || dm.dmPelsWidth != width || dm.dmPelsHeight != height) {
                continue;
            }
            if (!mode_matches_orientation(cur, dm)) {
                continue;
            }
            if (!found || dm.dmDisplayFrequency > best.dmDisplayFrequency) {
                best = dm;
                found = true;
            }
        }
    }
    if (!found) {
        error = "requested display mode " + std::to_string(width) + "x" + std::to_string(height) + " is not supported";
        return false;
    }

    // 只改分辨率、色深、刷新率，保留当前屏幕在虚拟桌面中的位置与其他属性。
    DEVMODEW req = best;
    req.dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    if ((cur.dmFields & DM_DISPLAYORIENTATION) != 0) {
        req.dmDisplayOrientation = cur.dmDisplayOrientation;
        req.dmFields |= DM_DISPLAYORIENTATION;
    }

    const LONG test_rc = ChangeDisplaySettingsExW(device_name, &req, nullptr, CDS_TEST, nullptr);
    if (test_rc != DISP_CHANGE_SUCCESSFUL) {
        error = "ChangeDisplaySettingsExW(CDS_TEST) rejected mode: " + disp_change_error_string(test_rc);
        return false;
    }

    if (!has_saved_) {
        saved_mode_ = cur;
        saved_mode_.dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        if ((cur.dmFields & DM_DISPLAYORIENTATION) != 0) {
            saved_mode_.dmFields |= DM_DISPLAYORIENTATION;
        }
        saved_device_ = device_name;
    }

    // 临时切换（flags = 0，绝不写 CDS_UPDATEREGISTRY），断连或意外退出时不会永久污染系统设置。
    const LONG rc = ChangeDisplaySettingsExW(device_name, &req, nullptr, 0, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        if (!has_saved_) {
            saved_device_.clear();
            saved_mode_ = {};
        }
        error = "ChangeDisplaySettingsExW failed: " + disp_change_error_string(rc);
        return false;
    }

    has_saved_ = true;
    pf::log(PF_LOG_INFO, "host: switched physical display mode to %ux%u@%uHz (saved original %ux%u@%uHz)",
            req.dmPelsWidth, req.dmPelsHeight, req.dmDisplayFrequency, saved_mode_.dmPelsWidth,
            saved_mode_.dmPelsHeight, saved_mode_.dmDisplayFrequency);
    return true;
}

bool DisplayModeManager::restore_if_modified(std::string *out_error)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!has_saved_) {
        return false;
    }
    return restore_locked(out_error);
}

bool DisplayModeManager::is_modified() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return has_saved_;
}

bool DisplayModeManager::restore_locked(std::string *out_error)
{
    if (!has_saved_ || saved_device_.empty()) {
        has_saved_ = false;
        saved_device_.clear();
        return false;
    }
    DEVMODEW orig = saved_mode_;
    const std::wstring dev = saved_device_;
    has_saved_ = false;
    saved_device_.clear();
    saved_mode_ = {};

    const LONG rc = ChangeDisplaySettingsExW(dev.c_str(), &orig, nullptr, 0, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        if (out_error != nullptr) {
            *out_error = "ChangeDisplaySettingsExW(restore) failed: " + disp_change_error_string(rc);
        }
        pf::log(PF_LOG_WARNING, "host: failed to restore original display mode %ux%u@%uHz (%s)", orig.dmPelsWidth,
                orig.dmPelsHeight, orig.dmDisplayFrequency, disp_change_error_string(rc).c_str());
        return false;
    }
    pf::log(PF_LOG_INFO, "host: restored original physical display mode %ux%u@%uHz", orig.dmPelsWidth,
            orig.dmPelsHeight, orig.dmDisplayFrequency);
    return true;
}

} // namespace pf::win
