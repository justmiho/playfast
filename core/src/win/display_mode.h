// Windows 显示器物理分辨率枚举与临时热切换（不写入注册表，断连/切屏/退出时自动还原）。
#pragma once

#include "../net/control_protocol.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <mutex>
#include <string>

namespace pf::win {

class DisplayModeManager {
public:
    ~DisplayModeManager();

    // 枚举指定显示设备（如 L"\\\\.\\DISPLAY1"）当前支持的物理分辨率列表（32bpp、同方向、去重按面积降序）。
    bool enumerate_modes(const wchar_t *device_name, uint32_t display_index, net::DisplayModesMsg &out_msg) const;

    // 临时切换指定显示器的系统物理分辨率（不写注册表，CDS_TEST 预检后再应用）；
    // width == 0 && height == 0 表示恢复连接前保存的原始分辨率。
    bool apply_mode(const wchar_t *device_name, uint32_t width, uint32_t height, uint32_t refresh_hz,
                    std::string &error);

    // 若当前会话曾修改过任意显示器分辨率，立即恢复到原始分辨率。返回 true 表示确实执行了还原。
    bool restore_if_modified(std::string *out_error = nullptr);

    bool is_modified() const;

private:
    bool restore_locked(std::string *out_error);

    mutable std::mutex mutex_;
    bool has_saved_ = false;
    std::wstring saved_device_;
    DEVMODEW saved_mode_{};
};

} // namespace pf::win
