// playfast Windows 服务持久化配置（存放在 %ProgramData%\playfast\service.conf）。
#pragma once

#include "playfast/core.h"

#include <cstdint>
#include <string>

namespace pf::svc {

struct ServiceConfig {
    bool enabled = true;          // 是否开启被控端监听；false 时服务保持运行但关闭监听端口
    bool inject_input = true;     // 是否允许远端键鼠输入注入
    bool enable_audio = true;     // 是否共享本机系统音频
    bool enable_clipboard = true; // 是否共享双向文本剪贴板
    uint16_t port = PF_DEFAULT_PORT;
    std::string bind_address = "0.0.0.0";
    uint32_t bitrate_kbps = 0;    // 0 = 默认码率
    uint32_t capture_output = 0;  // 初始采集显示器序号
    uint32_t local_hold_ms = 0;   // 默认 0（关闭被控端物理键鼠 5 秒抢占锁定）
    pf_chroma chroma = PF_CHROMA_420;
    std::string server_address;
    std::string server_key;
    bool disable_abr = false;
    uint32_t min_bitrate_kbps = 0;
};

// 返回系统级服务数据目录（Windows: %ProgramData%\playfast）。
std::string default_service_data_dir();

// 确保目录存在（递归创建）。
bool ensure_directory(const std::string &dir, std::string &error);

// 从 data_dir/service.conf 加载配置；文件不存在时返回默认值并视作成功。
bool load_service_config(const std::string &data_dir, ServiceConfig &out, std::string &error);

// 原子写入 data_dir/service.conf。
bool save_service_config(const std::string &data_dir, const ServiceConfig &config, std::string &error);

} // namespace pf::svc
