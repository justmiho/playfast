// playfast-server 私有防探测密钥（server.key）的生成、权限保护、持久化与单次打印管理。
//
// 行为规范：
//   - 首次启动（server.key 不存在）：CSPRNG 生成 192-bit 高熵密钥（pfk_<32位Base62>）并原子落盘，
//     施加仅当前用户可读写权限（Windows DACL / Linux 0600），返回 should_print = true 供日志醒目打印一次。
//   - 后续正常启动（server.key 已存在）：静默加载，should_print = false，日志绝不再打印明文密钥。
//   - 带 --reset-key 启动：重新生成全新密钥原子覆盖 server.key，返回 should_print = true 再次醒目打印。
#pragma once

#include "net/wan_protocol.h"

#include <string>

namespace pf::srv {

struct LoadedServerKey {
    std::string plaintext_key;
    pf::net::ServerAuthKeys auth_keys;
    bool newly_generated = false; // 首次启动新生成
    bool was_reset = false;       // 由 --reset-key 触发重置
    std::string key_file_path;
};

// 生成一把新的 192-bit 熵高强度密钥（"pfk_" + 32 位 Base62 字符）。
bool generate_server_key(std::string &out_key, std::string &error);

// 加载、首次生成或重置 server.key。data_dir 为空时默认使用当前目录下的 "data"。
bool load_or_create_server_key(const std::string &data_dir, bool reset_key, LoadedServerKey &out, std::string &error);

// 仅在 newly_generated || was_reset 时向 stderr 醒目打印密钥横幅；否则只打印脱敏 key_id。
void log_server_key_startup(const LoadedServerKey &loaded);

} // namespace pf::srv
