#include "audio_channel.h"

#include <opus/opus.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pf::net {

namespace {

constexpr uint8_t kAudioPacketTypeByte = 0x80u | static_cast<uint8_t>(PacketType::audio);
constexpr uint32_t kFadeSamples = 32; // ~0.67 ms，静音起播/跳帧时去咔哒声

void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, static_cast<uint32_t>(v >> 32));
    put_u32(p + 4, static_cast<uint32_t>(v));
}

uint16_t get_u16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t get_u32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint64_t get_u64(const uint8_t *p)
{
    return (static_cast<uint64_t>(get_u32(p)) << 32) | get_u32(p + 4);
}

int32_t seq_diff(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b);
}

void clamp_pcm(float *pcm, uint32_t frames)
{
    const size_t total = static_cast<size_t>(frames) * kAudioChannels;
    for (size_t i = 0; i < total; ++i) {
        if (!std::isfinite(pcm[i])) {
            pcm[i] = 0.0f;
        } else {
            pcm[i] = std::clamp(pcm[i], -1.0f, 1.0f);
        }
    }
}

void apply_fade_in(float *pcm, uint32_t frames)
{
    const uint32_t n = std::min(frames, kFadeSamples);
    for (uint32_t i = 0; i < n; ++i) {
        const float gain = static_cast<float>(i + 1) / static_cast<float>(n);
        pcm[i * kAudioChannels] *= gain;
        pcm[i * kAudioChannels + 1] *= gain;
    }
}

void apply_fade_out(float *pcm, uint32_t frames)
{
    const uint32_t n = std::min(frames, kFadeSamples);
    const uint32_t start = frames - n;
    for (uint32_t i = 0; i < n; ++i) {
        const float gain = static_cast<float>(n - 1 - i) / static_cast<float>(n);
        const uint32_t idx = start + i;
        pcm[idx * kAudioChannels] *= gain;
        pcm[idx * kAudioChannels + 1] *= gain;
    }
}

} // namespace

size_t write_audio_packet(uint32_t sequence, int64_t capture_time_us, bool discontinuous, const uint8_t *payload,
                          size_t payload_size, const uint8_t *prev_payload, size_t prev_payload_size, uint8_t *out,
                          size_t out_cap)
{
    if (out == nullptr || payload == nullptr || payload_size == 0 || payload_size > kMaxAudioPayload) {
        return 0;
    }
    if (prev_payload_size > 0 && (prev_payload == nullptr || prev_payload_size > kMaxAudioPayload)) {
        return 0;
    }
    const size_t total = kAudioPacketHeaderSize + payload_size + prev_payload_size;
    if (total > out_cap || total > kMaxAudioPacketSize) {
        return 0;
    }

    uint8_t flags = 0;
    if (prev_payload_size > 0) {
        flags |= kAudioFlagHasPrev;
    }
    if (discontinuous) {
        flags |= kAudioFlagDiscontinuous;
    }

    out[0] = kAudioPacketTypeByte;
    out[1] = flags;
    put_u32(out + 2, sequence);
    put_u64(out + 6, static_cast<uint64_t>(capture_time_us));
    put_u16(out + 14, static_cast<uint16_t>(payload_size));
    put_u16(out + 16, static_cast<uint16_t>(prev_payload_size));
    std::memcpy(out + kAudioPacketHeaderSize, payload, payload_size);
    if (prev_payload_size > 0) {
        std::memcpy(out + kAudioPacketHeaderSize + payload_size, prev_payload, prev_payload_size);
    }
    return total;
}

bool parse_audio_packet(const uint8_t *data, size_t size, AudioPacketView &out)
{
    if (data == nullptr || size < kAudioPacketHeaderSize || size > kMaxAudioPacketSize) {
        return false;
    }
    if (data[0] != kAudioPacketTypeByte) {
        return false;
    }
    const uint8_t flags = data[1];
    if ((flags & ~(kAudioFlagHasPrev | kAudioFlagDiscontinuous)) != 0) {
        return false;
    }
    const uint32_t seq = get_u32(data + 2);
    const auto capture_time_us = static_cast<int64_t>(get_u64(data + 6));
    const size_t payload_size = get_u16(data + 14);
    const size_t prev_size = get_u16(data + 16);
    if (payload_size == 0 || payload_size > kMaxAudioPayload || prev_size > kMaxAudioPayload) {
        return false;
    }
    const bool has_prev = (flags & kAudioFlagHasPrev) != 0;
    if (has_prev != (prev_size > 0)) {
        return false;
    }
    if (size != kAudioPacketHeaderSize + payload_size + prev_size) {
        return false;
    }

    out.flags = flags;
    out.sequence = seq;
    out.capture_time_us = capture_time_us;
    out.payload = data + kAudioPacketHeaderSize;
    out.payload_size = payload_size;
    out.prev_payload = has_prev ? (data + kAudioPacketHeaderSize + payload_size) : nullptr;
    out.prev_payload_size = prev_size;
    return true;
}

AudioEncoder::~AudioEncoder()
{
    if (encoder_ != nullptr) {
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
    }
}

bool AudioEncoder::init(uint32_t bitrate_bps, std::string &error)
{
    if (encoder_ != nullptr) {
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
    }

    bitrate_bps_ = bitrate_bps == 0
        ? kAudioDefaultBitrateBps
        : std::clamp(bitrate_bps, kAudioMinBitrateBps, kAudioMaxBitrateBps);

    int err = OPUS_OK;
    encoder_ = opus_encoder_create(static_cast<opus_int32>(kAudioSampleRate), static_cast<int>(kAudioChannels),
                                   OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
    if (encoder_ == nullptr || err != OPUS_OK) {
        error = std::string("opus_encoder_create failed: ") + opus_strerror(err);
        encoder_ = nullptr;
        return false;
    }
    opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(static_cast<opus_int32>(bitrate_bps_)));
    opus_encoder_ctl(encoder_, OPUS_SET_VBR(1));
    opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_AUTO));
    has_prev_ = false;
    prev_size_ = 0;
    return true;
}

void AudioEncoder::reset()
{
    if (encoder_ != nullptr) {
        opus_encoder_ctl(encoder_, OPUS_RESET_STATE);
    }
    has_prev_ = false;
    prev_sequence_ = 0;
    prev_size_ = 0;
}

size_t AudioEncoder::encode_packet(const float *pcm, uint32_t sequence, int64_t capture_time_us, bool discontinuous,
                                   bool include_redundancy, uint8_t *out, size_t out_cap)
{
    if (encoder_ == nullptr || pcm == nullptr || out == nullptr) {
        return 0;
    }
    if (discontinuous) {
        has_prev_ = false;
        prev_size_ = 0;
    }

    std::array<uint8_t, kMaxAudioPayload> encoded{};
    const opus_int32 encoded_len =
        opus_encode_float(encoder_, pcm, static_cast<int>(kAudioFrameSamples), encoded.data(),
                          static_cast<opus_int32>(encoded.size()));
    if (encoded_len <= 0 || static_cast<size_t>(encoded_len) > kMaxAudioPayload) {
        return 0;
    }

    const bool attach_prev = include_redundancy && !discontinuous && has_prev_ && prev_size_ > 0
        && (prev_sequence_ + 1u == sequence);
    const size_t packet_size =
        write_audio_packet(sequence, capture_time_us, discontinuous, encoded.data(), static_cast<size_t>(encoded_len),
                           attach_prev ? prev_encoded_.data() : nullptr, attach_prev ? prev_size_ : 0, out, out_cap);

    std::memcpy(prev_encoded_.data(), encoded.data(), static_cast<size_t>(encoded_len));
    prev_size_ = static_cast<size_t>(encoded_len);
    prev_sequence_ = sequence;
    has_prev_ = true;
    return packet_size;
}

AudioReceiver::~AudioReceiver()
{
    if (decoder_ != nullptr) {
        opus_decoder_destroy(decoder_);
        decoder_ = nullptr;
    }
}

bool AudioReceiver::init(std::string &error)
{
    if (decoder_ != nullptr) {
        opus_decoder_destroy(decoder_);
        decoder_ = nullptr;
    }
    int err = OPUS_OK;
    decoder_ = opus_decoder_create(static_cast<opus_int32>(kAudioSampleRate), static_cast<int>(kAudioChannels), &err);
    if (decoder_ == nullptr || err != OPUS_OK) {
        error = std::string("opus_decoder_create failed: ") + opus_strerror(err);
        decoder_ = nullptr;
        return false;
    }
    reset();
    return true;
}

void AudioReceiver::reset()
{
    if (decoder_ != nullptr) {
        opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
    }
    clear_slots();
    state_ = PlayState::idle;
    play_seq_ = 0;
    highest_seq_ = 0;
    have_highest_ = false;
    consecutive_missing_ = 0;
    need_fade_in_ = false;
    carry_offset_frames_ = 0;
    carry_total_frames_ = 0;
    stats_ = {};
}

void AudioReceiver::set_target_jitter_frames(uint32_t frames)
{
    target_jitter_frames_ = std::clamp(frames, 1u, 12u);
}

void AudioReceiver::clear_slots()
{
    for (Slot &slot : slots_) {
        slot.occupied = false;
        slot.sequence = 0;
        slot.payload.clear();
    }
}

uint32_t AudioReceiver::buffered_ahead_count() const
{
    if (!have_highest_) {
        return 0;
    }
    const int32_t diff = seq_diff(highest_seq_, play_seq_);
    if (diff < 0) {
        return 0;
    }
    return static_cast<uint32_t>(diff) + 1u;
}

bool AudioReceiver::has_newer_occupied(uint32_t from_seq) const
{
    if (!have_highest_) {
        return false;
    }
    const int32_t span = seq_diff(highest_seq_, from_seq);
    if (span <= 0) {
        return false;
    }
    const uint32_t limit = std::min<uint32_t>(static_cast<uint32_t>(span), static_cast<uint32_t>(kBufferSlots - 1));
    for (uint32_t offset = 1; offset <= limit; ++offset) {
        const uint32_t seq = from_seq + offset;
        const Slot &s = slot_for(seq);
        if (s.occupied && s.sequence == seq) {
            return true;
        }
    }
    return false;
}

bool AudioReceiver::on_packet(const uint8_t *data, size_t size)
{
    AudioPacketView pkt;
    if (!parse_audio_packet(data, size, pkt)) {
        return false;
    }
    ++stats_.packets_received;

    const bool discontinuous = (pkt.flags & kAudioFlagDiscontinuous) != 0;
    if (state_ == PlayState::idle) {
        clear_slots();
        play_seq_ = pkt.sequence;
        highest_seq_ = pkt.sequence;
        have_highest_ = true;
        state_ = PlayState::priming;
        consecutive_missing_ = 0;
        need_fade_in_ = true;
    } else {
        const int32_t delta = seq_diff(pkt.sequence, play_seq_);
        if (delta < 0) {
            // 已经播过去的迟到包，直接丢弃。
            if (discontinuous && delta < -static_cast<int32_t>(kMaxSeqJump)) {
                // 对端流重启或序号完全重置，重新同步。
                clear_slots();
                play_seq_ = pkt.sequence;
                highest_seq_ = pkt.sequence;
                have_highest_ = true;
                state_ = PlayState::priming;
                consecutive_missing_ = 0;
                need_fade_in_ = true;
            } else {
                ++stats_.frames_dropped_late;
                return true;
            }
        } else if (delta >= static_cast<int32_t>(kMaxSeqJump)) {
            // 大幅向前跳跃（例如对端长时间静音或网络长时间中断后恢复）：重对齐缓冲。
            clear_slots();
            play_seq_ = pkt.sequence;
            highest_seq_ = pkt.sequence;
            have_highest_ = true;
            state_ = PlayState::priming;
            consecutive_missing_ = 0;
            need_fade_in_ = true;
        }
    }

    auto store_frame = [&](uint32_t seq, const uint8_t *payload, size_t payload_size, bool is_recovery) {
        if (seq_diff(seq, play_seq_) < 0) {
            return;
        }
        Slot &slot = slot_for(seq);
        if (slot.occupied && slot.sequence == seq) {
            return; // 已存在，不重复覆盖
        }
        slot.occupied = true;
        slot.sequence = seq;
        slot.payload.assign(payload, payload + payload_size);
        if (is_recovery) {
            ++stats_.frames_recovered;
        }
        if (!have_highest_ || seq_diff(seq, highest_seq_) > 0) {
            highest_seq_ = seq;
            have_highest_ = true;
        }
    };

    // 先尝试用附带的上一帧冗余无损补齐 seq - 1。
    if (pkt.prev_payload != nullptr && pkt.prev_payload_size > 0) {
        store_frame(pkt.sequence - 1u, pkt.prev_payload, pkt.prev_payload_size, true);
    }
    store_frame(pkt.sequence, pkt.payload, pkt.payload_size, false);

    // 防止时钟漂移或消费者暂停把声音延迟越攒越大：超过上限直接平滑快进到目标深度。
    const uint32_t max_depth = target_jitter_frames_ + kOverflowSlackFrames;
    const uint32_t depth = buffered_ahead_count();
    if (depth > max_depth) {
        const uint32_t new_play_seq = highest_seq_ + 1u - target_jitter_frames_;
        const uint32_t skipped = static_cast<uint32_t>(seq_diff(new_play_seq, play_seq_));
        for (uint32_t i = 0; i < skipped && i < kBufferSlots; ++i) {
            Slot &old = slot_for(play_seq_ + i);
            if (old.occupied && old.sequence == play_seq_ + i) {
                old.occupied = false;
                old.payload.clear();
            }
        }
        play_seq_ = new_play_seq;
        stats_.frames_dropped_overflow += skipped;
        need_fade_in_ = true;
    }

    if (state_ == PlayState::priming && buffered_ahead_count() >= target_jitter_frames_) {
        state_ = PlayState::playing;
    }
    return true;
}

bool AudioReceiver::decode_next_frame(float *out_frame)
{
    if (decoder_ == nullptr || state_ == PlayState::idle) {
        return false;
    }
    if (state_ == PlayState::priming) {
        if (buffered_ahead_count() < target_jitter_frames_) {
            return false;
        }
        state_ = PlayState::playing;
    }

    Slot &slot = slot_for(play_seq_);
    if (slot.occupied && slot.sequence == play_seq_) {
        const int decoded = opus_decode_float(decoder_, slot.payload.data(), static_cast<opus_int32>(slot.payload.size()),
                                              out_frame, static_cast<int>(kAudioFrameSamples), 0);
        slot.occupied = false;
        slot.payload.clear();
        ++play_seq_;
        consecutive_missing_ = 0;
        if (decoded != static_cast<int>(kAudioFrameSamples)) {
            std::memset(out_frame, 0, sizeof(float) * kAudioFrameFloats);
            return true;
        }
        clamp_pcm(out_frame, kAudioFrameSamples);
        if (need_fade_in_) {
            apply_fade_in(out_frame, kAudioFrameSamples);
            need_fade_in_ = false;
        }
        ++stats_.frames_decoded;
        return true;
    }

    // 这一帧没到：判断是网络丢包/抖动（用 PLC 补），还是对端已经进入静音待机。
    const bool newer_present = has_newer_occupied(play_seq_);
    if (newer_present || consecutive_missing_ < kMaxPlcFrames) {
        const int decoded =
            opus_decode_float(decoder_, nullptr, 0, out_frame, static_cast<int>(kAudioFrameSamples), 0);
        ++play_seq_;
        ++consecutive_missing_;
        if (decoded != static_cast<int>(kAudioFrameSamples)) {
            std::memset(out_frame, 0, sizeof(float) * kAudioFrameFloats);
        } else {
            clamp_pcm(out_frame, kAudioFrameSamples);
        }
        // 如果是最后一次 PLC（下一帧就要切 idle），做微淡出消除截断声。
        if (!newer_present && consecutive_missing_ >= kMaxPlcFrames) {
            apply_fade_out(out_frame, kAudioFrameSamples);
        }
        ++stats_.frames_plc;
        return true;
    }

    // 连续 50 ms 以上既无当前帧也无后续新包：对端静音停发，平滑进入 idle 等待下一段声音。
    clear_slots();
    state_ = PlayState::idle;
    have_highest_ = false;
    consecutive_missing_ = 0;
    return false;
}

uint32_t AudioReceiver::read_pcm(float *out_pcm, uint32_t max_frames)
{
    if (out_pcm == nullptr || max_frames == 0 || decoder_ == nullptr) {
        return 0;
    }

    uint32_t written = 0;
    while (written < max_frames) {
        if (carry_offset_frames_ < carry_total_frames_) {
            const uint32_t avail = carry_total_frames_ - carry_offset_frames_;
            const uint32_t take = std::min(avail, max_frames - written);
            std::memcpy(out_pcm + static_cast<size_t>(written) * kAudioChannels,
                        pcm_carry_.data() + static_cast<size_t>(carry_offset_frames_) * kAudioChannels,
                        static_cast<size_t>(take) * kAudioChannels * sizeof(float));
            carry_offset_frames_ += take;
            written += take;
            continue;
        }

        if (!decode_next_frame(pcm_carry_.data())) {
            break;
        }
        carry_offset_frames_ = 0;
        carry_total_frames_ = kAudioFrameSamples;
    }
    return written;
}

} // namespace pf::net
