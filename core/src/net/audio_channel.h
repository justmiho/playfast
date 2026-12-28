// 低延迟加密 UDP 音频通道：Opus 10 ms 帧编码/解码、1 帧可选冗余抗丢包、自适应低延迟抖动缓冲与 PLC。
// 纯逻辑（跨平台）：不碰 socket、不碰平台音频设备，方便在任意平台直接单元测试。
//
// 明文包格式（外层由 MediaEncryptor 统一做 AES-256-GCM 认证加密与 2048 防重放窗口，首字节 0xA0）：
//
//   偏移  长度  含义
//   0     1     0x87（0x80 | PacketType::audio）
//   1     1     flags（bit0 = 携带上一帧 seq-1 的冗余 Opus 数据；bit1 = 静音恢复起点 discontinuous）
//   2     4     sequence（32 位大端单调帧序号，回绕安全；每 10 ms 音频帧加一）
//   6     8     capture_time_us（64 位大端，被控端采集时间戳，微秒）
//   14    2     payload_size（当前帧 Opus 字节数，1..kMaxAudioPayload）
//   16    2     prev_payload_size（上一帧冗余 Opus 字节数；无冗余时为 0）
//   18    N     payload（当前帧 Opus 数据）
//   18+N  M     prev_payload（可选的上一帧冗余 Opus 数据，长度 = prev_payload_size）
//
// 总明文最大长度 = 18 + 500 + 500 = 1018 字节，加上 25 字节 AEAD 开销 = 1043 字节 < kMaxDatagram（1200），绝不分片。
#pragma once

#include "media_packet.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;

namespace pf::net {

constexpr uint32_t kAudioSampleRate = 48000;
constexpr uint32_t kAudioChannels = 2;
constexpr uint32_t kAudioFrameSamples = 480; // 10 ms @ 48 kHz
constexpr uint32_t kAudioFrameFloats = kAudioFrameSamples * kAudioChannels;
constexpr uint32_t kAudioDefaultBitrateBps = 128000;
constexpr uint32_t kAudioMinBitrateBps = 24000;
constexpr uint32_t kAudioMaxBitrateBps = 320000;

constexpr uint8_t kAudioFlagHasPrev = 0x01;
constexpr uint8_t kAudioFlagDiscontinuous = 0x02;

constexpr size_t kAudioPacketHeaderSize = 18;
constexpr size_t kMaxAudioPayload = 500;
constexpr size_t kMaxAudioPacketSize = kAudioPacketHeaderSize + kMaxAudioPayload * 2;
static_assert(kMaxAudioPacketSize + kAeadOverhead <= kMaxDatagram, "audio packet must fit in a single UDP datagram");

struct AudioPacketView {
    uint8_t flags = 0;
    uint32_t sequence = 0;
    int64_t capture_time_us = 0;
    const uint8_t *payload = nullptr;
    size_t payload_size = 0;
    const uint8_t *prev_payload = nullptr;
    size_t prev_payload_size = 0;
};

// 序列化一条音频数据报。out 至少 kMaxAudioPacketSize 字节。参数非法时返回 0。
size_t write_audio_packet(uint32_t sequence, int64_t capture_time_us, bool discontinuous, const uint8_t *payload,
                          size_t payload_size, const uint8_t *prev_payload, size_t prev_payload_size, uint8_t *out,
                          size_t out_cap);

// 解析音频数据报（零拷贝视图，指针指向 data 内部）。格式非法时返回 false。
bool parse_audio_packet(const uint8_t *data, size_t size, AudioPacketView &out);

// Opus 低延迟编码器（48 kHz 立体声 10 ms 帧，支持按丢包率自动附带上一帧冗余负载）。
class AudioEncoder {
public:
    AudioEncoder() = default;
    ~AudioEncoder();

    AudioEncoder(const AudioEncoder &) = delete;
    AudioEncoder &operator=(const AudioEncoder &) = delete;

    bool init(uint32_t bitrate_bps, std::string &error);
    void reset();

    // 编码一帧 480-sample 立体声 interleaved Float32 PCM 并写出完整明文音频包。
    // 返回写出的字节数；编码失败返回 0。
    size_t encode_packet(const float *pcm, uint32_t sequence, int64_t capture_time_us, bool discontinuous,
                         bool include_redundancy, uint8_t *out, size_t out_cap);

    uint32_t bitrate_bps() const { return bitrate_bps_; }

private:
    OpusEncoder *encoder_ = nullptr;
    uint32_t bitrate_bps_ = kAudioDefaultBitrateBps;
    bool has_prev_ = false;
    uint32_t prev_sequence_ = 0;
    std::array<uint8_t, kMaxAudioPayload> prev_encoded_{};
    size_t prev_size_ = 0;
};

struct AudioReceiverStats {
    uint64_t packets_received = 0;
    uint64_t frames_decoded = 0;
    uint64_t frames_plc = 0;
    uint64_t frames_recovered = 0; // 由 1-frame 冗余无损救回的帧数
    uint64_t frames_dropped_late = 0;
    uint64_t frames_dropped_overflow = 0;
};

// 控制端音频接收器：乱序重排 + 1-frame 冗余恢复 + 低延迟自适应抖动缓冲 + Opus 解码/PLC。
class AudioReceiver {
public:
    AudioReceiver() = default;
    ~AudioReceiver();

    AudioReceiver(const AudioReceiver &) = delete;
    AudioReceiver &operator=(const AudioReceiver &) = delete;

    bool init(std::string &error);
    void reset();

    // 喂入解密后的 PacketType::audio 明文数据报。格式非法返回 false。
    bool on_packet(const uint8_t *data, size_t size);

    // 读取最多 max_frames 帧（每帧 = 2 个 float，48 kHz Stereo）已解码 PCM。
    // 非阻塞：音频待机静音（尚未攒够起播帧或对端静默）时返回 0。
    uint32_t read_pcm(float *out_pcm, uint32_t max_frames);

    // 可配置目标抖动缓冲帧数（每帧 10 ms，默认 2 帧 = 20 ms，范围 1..12）。
    void set_target_jitter_frames(uint32_t frames);

    AudioReceiverStats stats() const { return stats_; }

private:
    static constexpr size_t kBufferSlots = 32;
    static constexpr uint32_t kDefaultTargetJitterFrames = 2; // 20 ms
    static constexpr uint32_t kOverflowSlackFrames = 4;       // 超过 target + 4 帧（默认 60 ms）时主动快进防漂移
    static constexpr uint32_t kMaxPlcFrames = 5;              // 连续缺包超过 50 ms 且无更新包即判定对端静音待机
    static constexpr uint32_t kMaxSeqJump = 24;               // 序号突跳超 240 ms 视作新段重新对齐

    struct Slot {
        bool occupied = false;
        uint32_t sequence = 0;
        std::vector<uint8_t> payload;
    };

    enum class PlayState {
        idle,    // 无音频流或已静音待机
        priming, // 刚收到首包，等攒够 target_jitter_frames_ 再开播
        playing, // 正常连续播放
    };

    Slot &slot_for(uint32_t seq) { return slots_[seq % kBufferSlots]; }
    const Slot &slot_for(uint32_t seq) const { return slots_[seq % kBufferSlots]; }
    void clear_slots();
    uint32_t buffered_ahead_count() const;
    bool has_newer_occupied(uint32_t from_seq) const;
    bool decode_next_frame(float *out_frame);

    OpusDecoder *decoder_ = nullptr;
    std::array<Slot, kBufferSlots> slots_{};
    PlayState state_ = PlayState::idle;
    uint32_t play_seq_ = 0;
    uint32_t highest_seq_ = 0;
    bool have_highest_ = false;
    uint32_t target_jitter_frames_ = kDefaultTargetJitterFrames;
    uint32_t consecutive_missing_ = 0;
    bool need_fade_in_ = false;

    // 供非 480 整数倍回调尺寸拼接使用的解码后残余样本缓冲。
    std::array<float, kAudioFrameFloats> pcm_carry_{};
    uint32_t carry_offset_frames_ = 0;
    uint32_t carry_total_frames_ = 0;

    AudioReceiverStats stats_{};
};

} // namespace pf::net
