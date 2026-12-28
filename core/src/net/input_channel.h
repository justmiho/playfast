// 输入通道协议与冗余重传状态机。纯逻辑：不碰 socket、不碰时钟，各平台通用。
//
// 所有输入包与确认包都在加密后的自研 UDP 媒体面上收发（外层 AES-256-GCM AEAD，见 net/media_crypto.h）：
//   - PacketType::input     (0x85)：控制端 -> 被控端，携带最近最多 kMaxInputEventsPerPacket 条尚未确认的事件。
//   - PacketType::input_ack (0x86)：被控端 -> 控制端，累积确认最新已有序交付的事件序号。
//
// 为什么每个包捎带最近所有未确认事件（design.md §6.3）：
//   丢掉 1 个或连续多个输入包时，不需要等待一个 RTT 后再重传；后续任一输入包到达即可一次性把之前漏掉的
//   事件按序补齐。若用户停手后尾部最后一个包恰好丢失，由定时轮询（poll_retransmit）补发直到收到 input_ack，
//   防止松键丢失导致粘键。
//
// 输入数据报（PacketType::input）明文格式（多字节字段均为网络字节序 / 大端）：
//   偏移  长度  含义
//   0     1     0x85（0x80 | PacketType::input）
//   1     1     事件条数 count（1..kMaxInputEventsPerPacket）
//   2     2     保留，填 0
//   4     4     控制端编号 client_id（同 client_report / nack）
//   8     16*n  n 条 InputRecord，按 sequence 严格升序排列（最旧未确认在前，最新在后）
//
// 每条 InputRecord（固定 16 字节）：
//   偏移  长度  含义
//   0     4     事件序号 sequence（会话内从 1 起单调递增，支持 32 位无符号回绕比较）
//   4     1     事件类型（pf_input_event_type：1=移动 2=鼠标按键 3=滚轮 4=键盘按键）
//   5     1     pressed（0=松开，1=按下；移动/滚轮填 0）
//   6     2     flags（键盘为 PF_KEY_FLAG_*；其他事件填 0）
//   8     4     移动/滚轮：IEEE-754 float x（dx）；按键：uint32_t code（鼠标键或 USB HID 扫描码）
//   12    4     移动/滚轮：IEEE-754 float y（dy）；按键：保留填 0
//
// 输入确认包（PacketType::input_ack）明文格式（固定 12 字节）：
//   偏移  长度  含义
//   0     1     0x86（0x80 | PacketType::input_ack）
//   1     3     保留，填 0
//   4     4     原样带回控制端编号 client_id
//   8     4     累积确认序号 ack_sequence（被控端迄今已按序交付的最大事件序号）
#pragma once

#include "media_packet.h"
#include "playfast/core.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace pf::net {

constexpr size_t kInputHeaderSize = 8;
constexpr size_t kInputRecordSize = 16;
constexpr size_t kMaxInputEventsPerPacket = 32;
constexpr size_t kMaxInputPacketSize = kInputHeaderSize + kMaxInputEventsPerPacket * kInputRecordSize;
constexpr size_t kInputAckSize = 12;
// 单包最多捎带 32 条；连续爆发全离散事件超过 32 条时本地最多缓冲 128 条，收到 ACK 后立即接力发送下一批。
constexpr size_t kMaxInputPendingBuffer = 128;

static_assert(kMaxInputPacketSize + kAeadOverhead <= kMaxDatagram, "input packet must fit within a single UDP MTU");

struct InputPacket {
    uint32_t client_id = 0;
    std::vector<pf_input_event> events;
};

struct InputAck {
    uint32_t client_id = 0;
    uint32_t ack_sequence = 0;
};

// 校验事件字段是否合法（类型、有限浮点坐标、鼠标键/HID 扫描码范围等）。
bool is_valid_input_event(const pf_input_event &event);

// 序列化输入包。out 至少 kMaxInputPacketSize 字节。packet.events 为空、超上限或含非法事件时返回 0。
size_t write_input_packet(const InputPacket &packet, uint8_t *out);
// 解析输入包并校验包长、事件合法性与 sequence 严格升序。
bool parse_input_packet(const uint8_t *data, size_t size, InputPacket &out);

// 序列化 / 解析 12 字节输入确认包。
void write_input_ack(const InputAck &ack, uint8_t *out);
bool parse_input_ack(const uint8_t *data, size_t size, InputAck &out);

// 控制端输入发送状态机：维护未确认窗口、保护离散按键不被高频鼠标移动挤出窗口、驱动超时补发。
class InputSender {
public:
    struct AckResult {
        uint64_t newly_acked = 0;    // 本次 ACK 新确认移除的事件条数
        size_t next_packet_size = 0; // 若队列仍有此前未发过的新事件，已打入 out_next_packet 的字节数
    };

    // 切换会话或重连时重置协议状态。client_id 为 0 表示暂停/未就绪。
    void reset(uint32_t client_id, uint32_t initial_sequence = 1);

    // 写入一条新输入事件并立即打包当前未确认窗口。out_packet 至少 kMaxInputPacketSize 字节。
    // 返回生成的明文包字节数；未就绪或事件非法时返回 0。
    size_t enqueue(pf_input_event event, int64_t now_us, uint8_t *out_packet);

    // 收到被控端 input_ack：回收已确认事件。若之前因单包上限积压了未发送的新事件，立刻生成下一包。
    // out_next_packet 可为 nullptr（此时不生成接力包，仅回收已确认事件）。
    AckResult on_ack(uint32_t ack_sequence, int64_t now_us, uint8_t *out_next_packet);

    // 定时轮询：当存在未确认事件且距离上次发送已超过重传间隔时，重发当前未确认窗口。
    // rtt_us <= 0 时使用保守默认值。无须重发时返回 0。
    size_t poll_retransmit(int64_t now_us, int64_t rtt_us, uint8_t *out_packet);

    bool active() const { return client_id_ != 0; }
    bool has_unacked() const { return !unacked_.empty(); }
    size_t unacked_count() const { return unacked_.size(); }
    uint32_t client_id() const { return client_id_; }
    uint32_t next_sequence() const { return next_sequence_; }
    uint64_t dropped_motion_coalesced() const { return coalesced_motion_; }
    uint64_t dropped_overflow() const { return overflow_dropped_; }

private:
    size_t build_window_packet(int64_t now_us, uint8_t *out_packet);

    uint32_t client_id_ = 0;
    uint32_t next_sequence_ = 1;
    bool has_sent_ = false;
    uint32_t highest_sent_seq_ = 0;
    int64_t last_send_us_ = 0;
    std::deque<pf_input_event> unacked_;
    uint64_t coalesced_motion_ = 0;
    uint64_t overflow_dropped_ = 0;
};

// 被控端输入接收状态机：按 32 位回绕安全序号去重并严格保序交付。
class InputReceiver {
public:
    void reset();

    // 接收一个解析合法的输入包，对所有新于 last_delivered_ 的事件按升序调用 deliver。
    // 返回本次新交付的事件数。
    size_t accept(const InputPacket &packet, const std::function<void(const pf_input_event &)> &deliver);

    bool has_delivered() const { return has_delivered_; }
    uint32_t last_delivered_sequence() const { return last_delivered_; }

private:
    bool has_delivered_ = false;
    uint32_t last_delivered_ = 0;
};

} // namespace pf::net
