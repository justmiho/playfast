// 双向剪贴板同步的纯逻辑防回声过滤器（跨平台，无 OS 依赖，便于单元测试）。
//
// 职责：
//   1. 计算 UTF-8 文本的 64-bit FNV-1a 指纹；
//   2. 抑制“刚把远端发来的文本写入本机剪贴板 -> 本机剪贴板变化回调触发 -> 又发回远端”的回声循环；
//   3. 抑制同一剪贴板序列号的重复通知；
//   4. 强制校验 UTF-8 文本上限（默认 256 KiB）。
#pragma once

#include "control_protocol.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pf::net {

inline uint64_t clipboard_hash64(std::string_view text)
{
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= static_cast<uint64_t>(c);
        hash *= 1099511628211ull;
    }
    return hash;
}

class ClipboardEchoFilter {
public:
    explicit ClipboardEchoFilter(int64_t echo_window_us = 2'000'000) : echo_window_us_(echo_window_us) {}

    void reset()
    {
        has_remote_ = false;
        last_remote_hash_ = 0;
        last_remote_seq_ = 0;
        last_remote_write_us_ = 0;
        has_emitted_ = false;
        last_emitted_hash_ = 0;
        last_emitted_seq_ = 0;
    }

    // 本端刚把远端发来的文本写入 OS 剪贴板后调用，记录内容指纹和新的剪贴板序列号。
    void note_remote_write(std::string_view text, uint32_t clipboard_seq, int64_t now_us)
    {
        has_remote_ = true;
        last_remote_hash_ = clipboard_hash64(text);
        last_remote_seq_ = clipboard_seq;
        last_remote_write_us_ = now_us;
        // 同时更新已同步内容基准，避免后续重复推送同一内容。
        has_emitted_ = true;
        last_emitted_hash_ = last_remote_hash_;
        last_emitted_seq_ = clipboard_seq;
    }

    // 本机剪贴板发生变化时判断是否应该发往对端。
    bool should_emit_local_change(std::string_view text, uint32_t clipboard_seq, int64_t now_us)
    {
        if (text.size() > kMaxClipboardBytes) {
            return false;
        }
        const uint64_t hash = clipboard_hash64(text);

        if (has_remote_) {
            // 1. 序列号完全匹配：确定就是自己刚写入的远端文本。
            if (clipboard_seq != 0 && last_remote_seq_ != 0 && clipboard_seq == last_remote_seq_) {
                return false;
            }
            // 2. 在防回声时间窗口内内容哈希相同：覆盖剪贴板历史管理器紧随其后二次刷新的情况。
            if (hash == last_remote_hash_ && now_us >= last_remote_write_us_
                && (now_us - last_remote_write_us_) <= echo_window_us_) {
                return false;
            }
        }

        // 3. 同一序列号的重复通知不重发。
        if (has_emitted_ && clipboard_seq != 0 && last_emitted_seq_ != 0 && clipboard_seq == last_emitted_seq_) {
            return false;
        }

        has_emitted_ = true;
        last_emitted_hash_ = hash;
        last_emitted_seq_ = clipboard_seq;
        return true;
    }

    // 显式主动发送时也同步更新基线，避免后续本机回声。
    void note_explicit_send(std::string_view text, uint32_t clipboard_seq)
    {
        has_emitted_ = true;
        last_emitted_hash_ = clipboard_hash64(text);
        last_emitted_seq_ = clipboard_seq;
    }

private:
    int64_t echo_window_us_;
    bool has_remote_ = false;
    uint64_t last_remote_hash_ = 0;
    uint32_t last_remote_seq_ = 0;
    int64_t last_remote_write_us_ = 0;

    bool has_emitted_ = false;
    uint64_t last_emitted_hash_ = 0;
    uint32_t last_emitted_seq_ = 0;
};

} // namespace pf::net
