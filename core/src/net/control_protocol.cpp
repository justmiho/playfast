#include "control_protocol.h"

#include "cursor_shape.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pf::net {

namespace {

void write_u8(std::vector<uint8_t> &buf, uint8_t v)
{
    buf.push_back(v);
}

void write_u16(std::vector<uint8_t> &buf, uint16_t v)
{
    buf.push_back(static_cast<uint8_t>(v >> 8));
    buf.push_back(static_cast<uint8_t>(v & 0xff));
}

void write_u32(std::vector<uint8_t> &buf, uint32_t v)
{
    buf.push_back(static_cast<uint8_t>(v >> 24));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    buf.push_back(static_cast<uint8_t>(v & 0xff));
}

void write_u64(std::vector<uint8_t> &buf, uint64_t v)
{
    for (int shift = 56; shift >= 0; shift -= 8) {
        buf.push_back(static_cast<uint8_t>((v >> shift) & 0xff));
    }
}

void write_bytes(std::vector<uint8_t> &buf, const uint8_t *data, size_t len)
{
    buf.insert(buf.end(), data, data + len);
}

void write_str8(std::vector<uint8_t> &buf, const std::string &s)
{
    const size_t n = std::min<size_t>(s.size(), 255);
    write_u8(buf, static_cast<uint8_t>(n));
    write_bytes(buf, reinterpret_cast<const uint8_t *>(s.data()), n);
}

void write_str16(std::vector<uint8_t> &buf, const std::string &s)
{
    const size_t n = std::min<size_t>(s.size(), 1024);
    write_u16(buf, static_cast<uint16_t>(n));
    write_bytes(buf, reinterpret_cast<const uint8_t *>(s.data()), n);
}

std::vector<uint8_t> wrap_frame(ControlMessageType type, const std::vector<uint8_t> &payload)
{
    if (payload.size() > kMaxControlPayload) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(kControlFrameHeaderSize + payload.size());
    const uint32_t len = static_cast<uint32_t>(payload.size());
    write_u8(out, static_cast<uint8_t>(type));
    write_u8(out, static_cast<uint8_t>((len >> 16) & 0x0Fu));
    write_u16(out, static_cast<uint16_t>(len & 0xFFFFu));
    write_bytes(out, payload.data(), payload.size());
    return out;
}

class Reader {
public:
    Reader(const uint8_t *data, size_t len) : data_(data), len_(len) {}

    bool read_u8(uint8_t &out)
    {
        if (pos_ + 1 > len_) {
            return false;
        }
        out = data_[pos_++];
        return true;
    }

    bool read_u16(uint16_t &out)
    {
        if (pos_ + 2 > len_) {
            return false;
        }
        out = static_cast<uint16_t>((static_cast<uint16_t>(data_[pos_]) << 8) | data_[pos_ + 1]);
        pos_ += 2;
        return true;
    }

    bool read_u32(uint32_t &out)
    {
        if (pos_ + 4 > len_) {
            return false;
        }
        out = (static_cast<uint32_t>(data_[pos_]) << 24) | (static_cast<uint32_t>(data_[pos_ + 1]) << 16)
            | (static_cast<uint32_t>(data_[pos_ + 2]) << 8) | data_[pos_ + 3];
        pos_ += 4;
        return true;
    }

    bool read_u64(uint64_t &out)
    {
        if (pos_ + 8 > len_) {
            return false;
        }
        uint64_t v = 0;
        for (size_t i = 0; i < 8; ++i) {
            v = (v << 8) | data_[pos_ + i];
        }
        pos_ += 8;
        out = v;
        return true;
    }

    bool read_bytes(uint8_t *out, size_t n)
    {
        if (pos_ + n > len_) {
            return false;
        }
        std::memcpy(out, data_ + pos_, n);
        pos_ += n;
        return true;
    }

    bool read_str8(std::string &out)
    {
        uint8_t n = 0;
        if (!read_u8(n) || pos_ + n > len_) {
            return false;
        }
        out.assign(reinterpret_cast<const char *>(data_ + pos_), n);
        pos_ += n;
        return true;
    }

    bool read_str16(std::string &out)
    {
        uint16_t n = 0;
        if (!read_u16(n) || pos_ + n > len_) {
            return false;
        }
        out.assign(reinterpret_cast<const char *>(data_ + pos_), n);
        pos_ += n;
        return true;
    }

    bool at_end() const { return pos_ == len_; }
    size_t remaining() const { return len_ > pos_ ? (len_ - pos_) : 0u; }

private:
    const uint8_t *data_;
    size_t len_;
    size_t pos_ = 0;
};

} // namespace

uint32_t codec_to_bit(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return kCodecBitH264;
    case PF_CODEC_HEVC:
        return kCodecBitHevc;
    case PF_CODEC_AV1:
        return kCodecBitAv1;
    }
    return 0;
}

uint32_t codec_to_bit_444(pf_codec codec)
{
    return codec_to_bit(codec) << 3;
}

uint32_t effective_host_codec_mask(uint32_t host_codec_mask, pf_codec host_pinned, pf_chroma host_chroma)
{
    uint32_t mask = host_codec_mask & kCodecMaskAll;
    if (host_pinned != 0) {
        mask &= (codec_to_bit(host_pinned) | codec_to_bit_444(host_pinned));
    }
    if (host_chroma == PF_CHROMA_444_STRICT) {
        mask &= kCodecMask444;
    }
    return mask;
}

const char *codec_name(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "H.264";
    case PF_CODEC_HEVC:
        return "HEVC";
    case PF_CODEC_AV1:
        return "AV1";
    }
    return "none";
}

const char *chroma_name(pf_chroma chroma)
{
    switch (chroma) {
    case PF_CHROMA_420:
        return "4:2:0";
    case PF_CHROMA_444:
        return "4:4:4";
    case PF_CHROMA_444_STRICT:
        return "4:4:4-strict";
    }
    return "unknown";
}

std::string format_name(pf_codec codec, bool chroma_444)
{
    std::string s = codec_name(codec);
    if (codec != 0 && chroma_444) {
        s += " 4:4:4";
    }
    return s;
}

std::string codec_mask_to_string(uint32_t mask)
{
    std::string out;
    auto append = [&](const char *name) {
        if (!out.empty()) {
            out += ", ";
        }
        out += name;
    };
    if ((mask & kCodecBitAv1) != 0) {
        append("AV1");
    }
    if ((mask & kCodecBitHevc) != 0) {
        append("HEVC");
    }
    if ((mask & kCodecBitH264) != 0) {
        append("H.264");
    }
    if ((mask & kCodecBitAv1_444) != 0) {
        append("AV1(4:4:4)");
    }
    if ((mask & kCodecBitHevc_444) != 0) {
        append("HEVC(4:4:4)");
    }
    if ((mask & kCodecBitH264_444) != 0) {
        append("H.264(4:4:4)");
    }
    return out.empty() ? "none" : out;
}

pf_codec negotiate_codec(uint32_t host_mask, uint32_t client_mask, pf_codec host_pinned, pf_codec client_preferred)
{
    uint32_t effective_host = host_mask & kCodecMask420;
    if (host_pinned != 0) {
        effective_host &= codec_to_bit(host_pinned);
    }
    const uint32_t common = effective_host & (client_mask & kCodecMask420);
    if (common == 0) {
        return static_cast<pf_codec>(0);
    }
    if (client_preferred != 0) {
        const uint32_t bit = codec_to_bit(client_preferred);
        return (bit != 0 && (common & bit) != 0) ? client_preferred : static_cast<pf_codec>(0);
    }
    // 默认优先级：AV1 > HEVC > H.264。
    if ((common & kCodecBitAv1) != 0) {
        return PF_CODEC_AV1;
    }
    if ((common & kCodecBitHevc) != 0) {
        return PF_CODEC_HEVC;
    }
    if ((common & kCodecBitH264) != 0) {
        return PF_CODEC_H264;
    }
    return static_cast<pf_codec>(0);
}

NegotiatedStreamFormat negotiate_stream_format(uint32_t host_mask, uint32_t client_mask, pf_codec host_pinned,
                                               pf_chroma host_chroma, pf_codec client_preferred,
                                               pf_chroma client_chroma)
{
    const bool strict_444 = (host_chroma == PF_CHROMA_444_STRICT) || (client_chroma == PF_CHROMA_444_STRICT);
    const bool want_444 = strict_444 || (host_chroma == PF_CHROMA_444) || (client_chroma == PF_CHROMA_444);

    if (want_444) {
        const pf_codec c444 = negotiate_codec((host_mask & kCodecMask444) >> 3, (client_mask & kCodecMask444) >> 3,
                                              host_pinned, client_preferred);
        if (c444 != 0) {
            return {c444, true};
        }
        if (strict_444) {
            return {static_cast<pf_codec>(0), false};
        }
    }

    const pf_codec c420 = negotiate_codec(host_mask & kCodecMask420, client_mask & kCodecMask420, host_pinned,
                                          client_preferred);
    return {c420, false};
}

EncodeDimensions compute_target_encode_size(uint32_t capture_w, uint32_t capture_h, uint32_t view_w, uint32_t view_h,
                                            uint32_t min_dim)
{
    if (capture_w == 0 || capture_h == 0) {
        return {};
    }
    if (view_w == 0 || view_h == 0) {
        return {capture_w, capture_h};
    }

    const double scale_x = static_cast<double>(view_w) / static_cast<double>(capture_w);
    const double scale_y = static_cast<double>(view_h) / static_cast<double>(capture_h);
    double scale = std::min(scale_x, scale_y);
    if (scale >= 0.995) {
        return {capture_w, capture_h};
    }

    if (min_dim > 0) {
        if (capture_w <= min_dim || capture_h <= min_dim) {
            return {capture_w, capture_h};
        }
        const double min_scale = std::max(static_cast<double>(min_dim) / static_cast<double>(capture_w),
                                          static_cast<double>(min_dim) / static_cast<double>(capture_h));
        scale = std::max(scale, min_scale);
    }

    const uint32_t min_even = std::max<uint32_t>((min_dim + 1u) & ~1u, 2u);
    const uint32_t cap_even_w = std::max<uint32_t>(capture_w & ~1u, 2u);
    const uint32_t cap_even_h = std::max<uint32_t>(capture_h & ~1u, 2u);

    uint32_t out_w = static_cast<uint32_t>(std::lround(static_cast<double>(capture_w) * scale * 0.5)) * 2u;
    uint32_t out_h = static_cast<uint32_t>(std::lround(static_cast<double>(capture_h) * scale * 0.5)) * 2u;
    out_w = std::clamp(out_w, std::min(min_even, cap_even_w), cap_even_w);
    out_h = std::clamp(out_h, std::min(min_even, cap_even_h), cap_even_h);

    if (view_w >= min_even && out_w > view_w && out_w >= min_even + 2u) {
        out_w -= 2u;
    }
    if (view_h >= min_even && out_h > view_h && out_h >= min_even + 2u) {
        out_h -= 2u;
    }
    if (out_w >= capture_w && out_h >= capture_h) {
        return {capture_w, capture_h};
    }
    return {out_w, out_h};
}

uint32_t scale_bitrate_for_resolution(uint32_t base_bitrate_kbps, uint32_t capture_w, uint32_t capture_h,
                                      uint32_t encode_w, uint32_t encode_h, uint32_t min_bitrate_kbps)
{
    if (base_bitrate_kbps == 0) {
        return 0;
    }
    const uint64_t cap_area = static_cast<uint64_t>(capture_w) * static_cast<uint64_t>(capture_h);
    const uint64_t enc_area = static_cast<uint64_t>(encode_w) * static_cast<uint64_t>(encode_h);
    if (cap_area == 0 || enc_area == 0 || enc_area >= cap_area) {
        return base_bitrate_kbps;
    }
    const uint32_t floor_kbps = std::min(base_bitrate_kbps, min_bitrate_kbps != 0 ? min_bitrate_kbps : 1500u);
    const double area_ratio = static_cast<double>(enc_area) / static_cast<double>(cap_area);
    const double scaled = static_cast<double>(base_bitrate_kbps) * std::pow(area_ratio, 0.75);
    return std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(scaled)), floor_kbps, base_bitrate_kbps);
}

pf_result auth_status_to_pf_result(AuthStatus status)
{
    switch (status) {
    case AuthStatus::ok:
        return PF_OK;
    case AuthStatus::no_common_codec:
        return PF_ERR_UNSUPPORTED;
    case AuthStatus::device_error:
        return PF_ERR_DEVICE;
    case AuthStatus::bad_version:
    case AuthStatus::invalid_message:
        return PF_ERR_CONNECTION;
    case AuthStatus::busy:
        return PF_ERR_BUSY;
    case AuthStatus::device_id_mismatch:
    case AuthStatus::rate_limited:
    case AuthStatus::auth_failed:
        return PF_ERR_AUTH;
    }
    return PF_ERR_AUTH;
}

const char *auth_status_string(AuthStatus status)
{
    switch (status) {
    case AuthStatus::ok:
        return "ok";
    case AuthStatus::bad_version:
        return "control protocol version mismatch";
    case AuthStatus::busy:
        return "host is busy serving another client";
    case AuthStatus::device_id_mismatch:
        return "device ID mismatch";
    case AuthStatus::rate_limited:
        return "too many failed authentication attempts; try again later";
    case AuthStatus::no_common_codec:
        return "no common hardware codec between host and client";
    case AuthStatus::invalid_message:
        return "invalid control message";
    case AuthStatus::auth_failed:
        return "invalid access code or authentication failed";
    case AuthStatus::device_error:
        return "host capture or encoder error";
    }
    return "authentication failed";
}

std::vector<uint8_t> encode_auth_init(const AuthInitMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(64 + msg.expected_device_id.size());
    write_u16(p, msg.control_version);
    write_u32(p, msg.client_codec_mask);
    write_u8(p, static_cast<uint8_t>(msg.preferred_codec));
    write_u8(p, static_cast<uint8_t>((static_cast<uint8_t>(msg.preferred_chroma) & 0x7Fu)
                                     | (msg.use_owner_secret ? 0x80u : 0u)));
    write_u32(p, msg.preferred_bitrate_kbps);
    write_u32(p, msg.media_client_id);
    write_str8(p, msg.expected_device_id);
    write_bytes(p, msg.spake_pa.data(), msg.spake_pa.size());
    return wrap_frame(ControlMessageType::auth_init, p);
}

bool decode_auth_init(const uint8_t *payload, size_t len, AuthInitMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t pref = 0;
    uint8_t chroma = 0;
    if (!r.read_u16(out.control_version) || !r.read_u32(out.client_codec_mask) || !r.read_u8(pref)
        || !r.read_u8(chroma) || !r.read_u32(out.preferred_bitrate_kbps) || !r.read_u32(out.media_client_id)
        || !r.read_str8(out.expected_device_id) || !r.read_bytes(out.spake_pa.data(), out.spake_pa.size())
        || !r.at_end()) {
        return false;
    }
    out.use_owner_secret = (chroma & 0x80u) != 0;
    chroma &= 0x7Fu;
    if (chroma > static_cast<uint8_t>(PF_CHROMA_444_STRICT)) {
        return false;
    }
    out.preferred_codec = static_cast<pf_codec>(pref);
    out.preferred_chroma = static_cast<pf_chroma>(chroma);
    return true;
}

std::vector<uint8_t> encode_auth_challenge(const AuthChallengeMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(96 + msg.host_device_id.size() + msg.reason.size());
    write_u8(p, static_cast<uint8_t>(msg.status));
    write_u32(p, msg.host_codec_mask);
    write_u8(p, static_cast<uint8_t>(msg.negotiated_codec));
    write_u8(p, msg.negotiated_chroma_444 ? 1u : 0u);
    write_u32(p, msg.negotiated_bitrate_kbps);
    write_u8(p, msg.reference_window);
    write_u8(p, msg.can_recover ? 1u : 0u);
    write_u32(p, msg.stream_id);
    write_str8(p, msg.host_device_id);
    write_bytes(p, msg.spake_pb.data(), msg.spake_pb.size());
    write_bytes(p, msg.confirm_host.data(), msg.confirm_host.size());
    write_str8(p, msg.reason);
    return wrap_frame(ControlMessageType::auth_challenge, p);
}

bool decode_auth_challenge(const uint8_t *payload, size_t len, AuthChallengeMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t st = 0;
    uint8_t codec = 0;
    uint8_t c444 = 0;
    uint8_t can_rec = 0;
    if (!r.read_u8(st) || !r.read_u32(out.host_codec_mask) || !r.read_u8(codec) || !r.read_u8(c444)
        || !r.read_u32(out.negotiated_bitrate_kbps) || !r.read_u8(out.reference_window) || !r.read_u8(can_rec)
        || !r.read_u32(out.stream_id) || !r.read_str8(out.host_device_id)
        || !r.read_bytes(out.spake_pb.data(), out.spake_pb.size())
        || !r.read_bytes(out.confirm_host.data(), out.confirm_host.size()) || !r.read_str8(out.reason) || !r.at_end()) {
        return false;
    }
    out.status = static_cast<AuthStatus>(st);
    out.negotiated_codec = static_cast<pf_codec>(codec);
    out.negotiated_chroma_444 = c444 != 0;
    out.can_recover = can_rec != 0;
    return true;
}

std::vector<uint8_t> encode_auth_verify(const AuthVerifyMsg &msg)
{
    std::vector<uint8_t> p(msg.confirm_client.begin(), msg.confirm_client.end());
    return wrap_frame(ControlMessageType::auth_verify, p);
}

bool decode_auth_verify(const uint8_t *payload, size_t len, AuthVerifyMsg &out)
{
    out = {};
    if (len != out.confirm_client.size()) {
        return false;
    }
    std::memcpy(out.confirm_client.data(), payload, len);
    return true;
}

std::vector<uint8_t> encode_auth_result(const AuthResultMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(16 + msg.reason.size() + msg.host_name.size() + msg.host_platform.size());
    write_u8(p, static_cast<uint8_t>(msg.status));
    write_u32(p, msg.stream_id);
    write_u8(p, static_cast<uint8_t>(msg.negotiated_codec));
    write_u8(p, msg.negotiated_chroma_444 ? 1u : 0u);
    write_str8(p, msg.reason);
    if (!msg.host_name.empty() || !msg.host_platform.empty()) {
        write_str8(p, msg.host_name);
        if (!msg.host_platform.empty()) {
            write_str8(p, msg.host_platform);
        }
    }
    return wrap_frame(ControlMessageType::auth_result, p);
}

bool decode_auth_result(const uint8_t *payload, size_t len, AuthResultMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t st = 0;
    uint8_t codec = 0;
    uint8_t c444 = 0;
    if (!r.read_u8(st) || !r.read_u32(out.stream_id) || !r.read_u8(codec) || !r.read_u8(c444)
        || !r.read_str8(out.reason)) {
        return false;
    }
    if (!r.at_end()) {
        if (!r.read_str8(out.host_name)) {
            return false;
        }
        if (!r.at_end()) {
            if (!r.read_str8(out.host_platform) || !r.at_end()) {
                return false;
            }
        }
    }
    out.status = static_cast<AuthStatus>(st);
    out.negotiated_codec = static_cast<pf_codec>(codec);
    out.negotiated_chroma_444 = c444 != 0;
    return true;
}

std::vector<uint8_t> encode_keepalive(uint64_t seq)
{
    std::vector<uint8_t> p;
    p.reserve(8);
    write_u64(p, seq);
    return wrap_frame(ControlMessageType::keepalive, p);
}

bool decode_keepalive(const uint8_t *payload, size_t len, uint64_t &seq)
{
    Reader r(payload, len);
    return r.read_u64(seq) && r.at_end();
}

std::vector<uint8_t> encode_host_error(const HostErrorMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(8 + msg.reason.size());
    write_u32(p, static_cast<uint32_t>(msg.error_code));
    write_str16(p, msg.reason);
    return wrap_frame(ControlMessageType::host_error, p);
}

bool decode_host_error(const uint8_t *payload, size_t len, HostErrorMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint32_t code = 0;
    if (!r.read_u32(code) || !r.read_str16(out.reason) || !r.at_end()) {
        return false;
    }
    out.error_code = static_cast<int32_t>(code);
    return true;
}

std::vector<uint8_t> encode_cursor_shape(const CursorShapeMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(24 + (msg.has_image ? msg.pixel_data.size() : 0));
    uint8_t flags = 0;
    if (msg.visible) {
        flags |= kCursorFlagVisible;
    }
    if (msg.relative_mode) {
        flags |= kCursorFlagRelative;
    }
    if (msg.has_image) {
        flags |= kCursorFlagHasImage;
        if (msg.rle_compressed) {
            flags |= kCursorFlagRle;
        }
    }
    write_u8(p, flags);
    write_u64(p, msg.shape_hash);
    if (msg.has_image) {
        write_u16(p, msg.width);
        write_u16(p, msg.height);
        write_u16(p, msg.hotspot_x);
        write_u16(p, msg.hotspot_y);
        write_u32(p, static_cast<uint32_t>(msg.pixel_data.size()));
        if (!msg.pixel_data.empty()) {
            write_bytes(p, msg.pixel_data.data(), msg.pixel_data.size());
        }
    }
    return wrap_frame(ControlMessageType::cursor_shape, p);
}

bool decode_cursor_shape(const uint8_t *payload, size_t len, CursorShapeMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t flags = 0;
    if (!r.read_u8(flags) || !r.read_u64(out.shape_hash)) {
        return false;
    }
    out.visible = (flags & kCursorFlagVisible) != 0;
    out.relative_mode = (flags & kCursorFlagRelative) != 0;
    out.has_image = (flags & kCursorFlagHasImage) != 0;
    out.rle_compressed = out.has_image && ((flags & kCursorFlagRle) != 0);
    if (out.has_image) {
        uint32_t pixel_len = 0;
        if (!r.read_u16(out.width) || !r.read_u16(out.height) || !r.read_u16(out.hotspot_x)
            || !r.read_u16(out.hotspot_y) || !r.read_u32(pixel_len)) {
            return false;
        }
        if (out.width == 0 || out.height == 0 || out.width > kMaxCursorDimension || out.height > kMaxCursorDimension
            || pixel_len == 0 || pixel_len > static_cast<uint32_t>(kMaxControlPayload)) {
            return false;
        }
        out.pixel_data.resize(pixel_len);
        if (!r.read_bytes(out.pixel_data.data(), pixel_len)) {
            out.pixel_data.clear();
            return false;
        }
    }
    return r.at_end();
}

std::vector<uint8_t> encode_input_state(const InputStateMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(8);
    write_u8(p, msg.remote_blocked ? 1u : 0u);
    write_u8(p, static_cast<uint8_t>(msg.reason));
    write_u16(p, 0);
    write_u32(p, msg.remaining_ms);
    return wrap_frame(ControlMessageType::input_state, p);
}

bool decode_input_state(const uint8_t *payload, size_t len, InputStateMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t flags = 0;
    uint8_t reason = 0;
    uint16_t reserved = 0;
    if (!r.read_u8(flags) || !r.read_u8(reason) || !r.read_u16(reserved) || !r.read_u32(out.remaining_ms)
        || !r.at_end()) {
        return false;
    }
    out.remote_blocked = (flags & 0x01u) != 0;
    if (reason <= static_cast<uint8_t>(InputBlockReason::desktop_inaccessible)) {
        out.reason = static_cast<InputBlockReason>(reason);
    } else {
        out.reason = InputBlockReason::none;
    }
    return true;
}

std::vector<uint8_t> encode_clipboard(const ClipboardMsg &msg)
{
    if (msg.format != ClipboardFormat::utf8_text || msg.text.size() > kMaxClipboardBytes) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(6 + msg.text.size());
    write_u8(p, static_cast<uint8_t>(msg.format));
    write_u8(p, 0);
    write_u32(p, static_cast<uint32_t>(msg.text.size()));
    if (!msg.text.empty()) {
        write_bytes(p, reinterpret_cast<const uint8_t *>(msg.text.data()), msg.text.size());
    }
    return wrap_frame(ControlMessageType::clipboard, p);
}

bool decode_clipboard(const uint8_t *payload, size_t len, ClipboardMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t fmt = 0;
    uint8_t reserved = 0;
    uint32_t text_len = 0;
    if (!r.read_u8(fmt) || !r.read_u8(reserved) || !r.read_u32(text_len)) {
        return false;
    }
    if (fmt != static_cast<uint8_t>(ClipboardFormat::utf8_text) || text_len > kMaxClipboardBytes) {
        return false;
    }
    out.format = ClipboardFormat::utf8_text;
    out.text.resize(text_len);
    if (text_len > 0 && !r.read_bytes(reinterpret_cast<uint8_t *>(out.text.data()), text_len)) {
        out.text.clear();
        return false;
    }
    return r.at_end();
}

std::vector<uint8_t> encode_display_list(const DisplayListMsg &msg)
{
    const size_t count = std::min(msg.displays.size(), kMaxDisplayCount);
    std::vector<uint8_t> p;
    p.reserve(6 + count * 48);
    write_u32(p, msg.active_index);
    write_u16(p, static_cast<uint16_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const DisplayItem &item = msg.displays[i];
        write_u32(p, item.index);
        write_u32(p, static_cast<uint32_t>(item.x));
        write_u32(p, static_cast<uint32_t>(item.y));
        write_u32(p, item.width);
        write_u32(p, item.height);
        write_u8(p, item.primary ? 1u : 0u);
        write_str8(p, item.name);
    }
    return wrap_frame(ControlMessageType::display_list, p);
}

bool decode_display_list(const uint8_t *payload, size_t len, DisplayListMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint16_t count = 0;
    if (!r.read_u32(out.active_index) || !r.read_u16(count) || count > kMaxDisplayCount) {
        return false;
    }
    out.displays.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        DisplayItem item{};
        uint32_t ux = 0;
        uint32_t uy = 0;
        uint8_t flags = 0;
        if (!r.read_u32(item.index) || !r.read_u32(ux) || !r.read_u32(uy) || !r.read_u32(item.width)
            || !r.read_u32(item.height) || !r.read_u8(flags) || !r.read_str8(item.name)) {
            out.displays.clear();
            return false;
        }
        item.x = static_cast<int32_t>(ux);
        item.y = static_cast<int32_t>(uy);
        item.primary = (flags & 0x01u) != 0;
        out.displays.push_back(std::move(item));
    }
    return r.at_end();
}

std::vector<uint8_t> encode_select_display(const SelectDisplayMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(4);
    write_u32(p, msg.display_index);
    return wrap_frame(ControlMessageType::select_display, p);
}

bool decode_select_display(const uint8_t *payload, size_t len, SelectDisplayMsg &out)
{
    out = {};
    Reader r(payload, len);
    return r.read_u32(out.display_index) && r.at_end();
}

std::vector<uint8_t> encode_select_format(const SelectFormatMsg &msg)
{
    if (msg.codec != PF_CODEC_H264 && msg.codec != PF_CODEC_HEVC && msg.codec != PF_CODEC_AV1) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(2);
    write_u8(p, static_cast<uint8_t>(msg.codec));
    write_u8(p, msg.chroma_444 ? 1u : 0u);
    return wrap_frame(ControlMessageType::select_format, p);
}

bool decode_select_format(const uint8_t *payload, size_t len, SelectFormatMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t codec = 0;
    uint8_t c444 = 0;
    if (!r.read_u8(codec) || !r.read_u8(c444) || !r.at_end()) {
        return false;
    }
    if (codec != PF_CODEC_H264 && codec != PF_CODEC_HEVC && codec != PF_CODEC_AV1) {
        return false;
    }
    if (c444 > 1u) {
        return false;
    }
    out.codec = static_cast<pf_codec>(codec);
    out.chroma_444 = c444 != 0;
    return true;
}

std::vector<uint8_t> encode_stream_capabilities(const StreamCapabilitiesMsg &msg)
{
    if (msg.active_codec != 0 && msg.active_codec != PF_CODEC_H264 && msg.active_codec != PF_CODEC_HEVC
        && msg.active_codec != PF_CODEC_AV1) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(6);
    write_u32(p, msg.host_codec_mask & kCodecMaskAll);
    write_u8(p, static_cast<uint8_t>(msg.active_codec));
    write_u8(p, msg.active_chroma_444 ? 1u : 0u);
    return wrap_frame(ControlMessageType::stream_capabilities, p);
}

bool decode_stream_capabilities(const uint8_t *payload, size_t len, StreamCapabilitiesMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint32_t mask = 0;
    uint8_t codec = 0;
    uint8_t c444 = 0;
    if (!r.read_u32(mask) || !r.read_u8(codec) || !r.read_u8(c444) || !r.at_end()) {
        return false;
    }
    if (codec != 0 && codec != PF_CODEC_H264 && codec != PF_CODEC_HEVC && codec != PF_CODEC_AV1) {
        return false;
    }
    if (c444 > 1u) {
        return false;
    }
    out.host_codec_mask = mask & kCodecMaskAll;
    out.active_codec = static_cast<pf_codec>(codec);
    out.active_chroma_444 = c444 != 0;
    return true;
}

std::vector<uint8_t> encode_set_view_size(const SetViewSizeMsg &msg)
{
    if ((msg.width == 0) != (msg.height == 0)) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(8);
    write_u32(p, msg.width);
    write_u32(p, msg.height);
    return wrap_frame(ControlMessageType::set_view_size, p);
}

bool decode_set_view_size(const uint8_t *payload, size_t len, SetViewSizeMsg &out)
{
    out = {};
    Reader r(payload, len);
    if (!r.read_u32(out.width) || !r.read_u32(out.height) || !r.at_end()) {
        return false;
    }
    if ((out.width == 0) != (out.height == 0)) {
        out = {};
        return false;
    }
    return true;
}

std::vector<uint8_t> encode_set_bitrate(const SetBitrateMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(5);
    write_u32(p, msg.bitrate_kbps);
    p.push_back(msg.disable_abr ? 1u : 0u);
    return wrap_frame(ControlMessageType::set_bitrate, p);
}

bool decode_set_bitrate(const uint8_t *payload, size_t len, SetBitrateMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t flags = 0;
    if (!r.read_u32(out.bitrate_kbps) || !r.read_u8(flags)) {
        out = {};
        return false;
    }
    if (flags > 1u) {
        out = {};
        return false;
    }
    if (out.bitrate_kbps != 0
        && (out.bitrate_kbps < PF_MIN_BITRATE_KBPS || out.bitrate_kbps > PF_MAX_BITRATE_KBPS)) {
        out = {};
        return false;
    }
    out.disable_abr = (flags != 0);
    return true;
}

std::vector<uint8_t> encode_display_modes(const DisplayModesMsg &msg)
{
    const size_t count = std::min(msg.modes.size(), kMaxDisplayModeCount);
    std::vector<uint8_t> p;
    p.reserve(27 + count * 12);
    write_u32(p, msg.display_index);
    write_u32(p, msg.current_width);
    write_u32(p, msg.current_height);
    write_u32(p, msg.current_refresh_hz);
    write_u32(p, msg.original_width);
    write_u32(p, msg.original_height);
    p.push_back(msg.modified ? 1u : 0u);
    write_u16(p, static_cast<uint16_t>(count));
    for (size_t i = 0; i < count; ++i) {
        write_u32(p, msg.modes[i].width);
        write_u32(p, msg.modes[i].height);
        write_u32(p, msg.modes[i].refresh_hz);
    }
    return wrap_frame(ControlMessageType::display_modes, p);
}

bool decode_display_modes(const uint8_t *payload, size_t len, DisplayModesMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t modified = 0;
    uint16_t count = 0;
    if (!r.read_u32(out.display_index) || !r.read_u32(out.current_width) || !r.read_u32(out.current_height)
        || !r.read_u32(out.current_refresh_hz) || !r.read_u32(out.original_width) || !r.read_u32(out.original_height)
        || !r.read_u8(modified) || !r.read_u16(count)) {
        out = {};
        return false;
    }
    if (modified > 1u || count > kMaxDisplayModeCount) {
        out = {};
        return false;
    }
    out.modified = (modified != 0);
    out.modes.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        DisplayModeItem item{};
        if (!r.read_u32(item.width) || !r.read_u32(item.height) || !r.read_u32(item.refresh_hz)) {
            out = {};
            return false;
        }
        if (item.width == 0 || item.height == 0) {
            out = {};
            return false;
        }
        out.modes.push_back(item);
    }
    return true;
}

std::vector<uint8_t> encode_set_display_mode(const SetDisplayModeMsg &msg)
{
    if ((msg.width == 0) != (msg.height == 0)) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(12);
    write_u32(p, msg.width);
    write_u32(p, msg.height);
    write_u32(p, msg.refresh_hz);
    return wrap_frame(ControlMessageType::set_display_mode, p);
}

bool decode_set_display_mode(const uint8_t *payload, size_t len, SetDisplayModeMsg &out)
{
    out = {};
    Reader r(payload, len);
    if (!r.read_u32(out.width) || !r.read_u32(out.height) || !r.read_u32(out.refresh_hz)) {
        out = {};
        return false;
    }
    if ((out.width == 0) != (out.height == 0)) {
        out = {};
        return false;
    }
    return true;
}

std::vector<uint8_t> encode_lock_state(const LockStateMsg &msg)
{
    std::vector<uint8_t> p;
    p.reserve(2);
    p.push_back(msg.locked ? 1u : 0u);
    p.push_back(msg.can_unlock ? 1u : 0u);
    return wrap_frame(ControlMessageType::lock_state, p);
}

bool decode_lock_state(const uint8_t *payload, size_t len, LockStateMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t locked = 0;
    uint8_t can_unlock = 0;
    if (!r.read_u8(locked) || !r.read_u8(can_unlock) || locked > 1u || can_unlock > 1u) {
        out = {};
        return false;
    }
    out.locked = (locked != 0);
    out.can_unlock = (can_unlock != 0);
    return true;
}

std::vector<uint8_t> encode_unlock_request(const UnlockRequestMsg &msg)
{
    if (msg.kind != PF_UNLOCK_PASSWORD && msg.kind != PF_UNLOCK_PIN) {
        return {};
    }
    if (msg.secret_utf8.size() > PF_MAX_UNLOCK_SECRET_BYTES) {
        return {};
    }
    if (msg.secret_utf8.empty() && !msg.send_sas) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(8 + msg.secret_utf8.size());
    p.push_back(static_cast<uint8_t>(msg.kind));
    p.push_back(msg.send_sas ? 1u : 0u);
    write_u16(p, static_cast<uint16_t>(msg.secret_utf8.size()));
    p.insert(p.end(), msg.secret_utf8.begin(), msg.secret_utf8.end());
    if (msg.request_id != 0) {
        write_u32(p, msg.request_id);
    }
    auto frame = wrap_frame(ControlMessageType::unlock_request, p);
    if (!p.empty()) {
        volatile uint8_t *vp = p.data();
        for (size_t i = 0; i < p.size(); ++i) {
            vp[i] = 0;
        }
    }
    return frame;
}

bool decode_unlock_request(const uint8_t *payload, size_t len, UnlockRequestMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t kind = 0;
    uint8_t send_sas = 0;
    uint16_t secret_len = 0;
    if (!r.read_u8(kind) || !r.read_u8(send_sas) || !r.read_u16(secret_len)) {
        out = {};
        return false;
    }
    if ((kind != PF_UNLOCK_PASSWORD && kind != PF_UNLOCK_PIN) || send_sas > 1u
        || secret_len > PF_MAX_UNLOCK_SECRET_BYTES) {
        out = {};
        return false;
    }
    std::string secret(secret_len, '\0');
    if (secret_len > 0 && !r.read_bytes(reinterpret_cast<uint8_t *>(secret.data()), secret_len)) {
        if (!secret.empty()) {
            volatile char *vp = secret.data();
            for (size_t i = 0; i < secret.size(); ++i) {
                vp[i] = 0;
            }
        }
        out = {};
        return false;
    }
    if (secret.empty() && send_sas == 0) {
        out = {};
        return false;
    }
    out.kind = static_cast<pf_unlock_kind>(kind);
    out.send_sas = (send_sas != 0);
    out.secret_utf8 = std::move(secret);
    if (r.remaining() >= 4u) {
        r.read_u32(out.request_id);
    }
    return true;
}

std::vector<uint8_t> encode_unlock_result(const UnlockResultMsg &msg)
{
    const size_t dlen = std::min<size_t>(msg.detail.size(), 255u);
    std::vector<uint8_t> p;
    p.reserve(7 + dlen);
    p.push_back(static_cast<uint8_t>(msg.status));
    write_u16(p, static_cast<uint16_t>(dlen));
    p.insert(p.end(), msg.detail.begin(), msg.detail.begin() + static_cast<std::ptrdiff_t>(dlen));
    if (msg.request_id != 0) {
        write_u32(p, msg.request_id);
    }
    return wrap_frame(ControlMessageType::unlock_result, p);
}

bool decode_unlock_result(const uint8_t *payload, size_t len, UnlockResultMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t status = 0;
    uint16_t dlen = 0;
    if (!r.read_u8(status) || !r.read_u16(dlen) || dlen > 255u || status > PF_UNLOCK_STATUS_BUSY) {
        out = {};
        return false;
    }
    out.detail.resize(dlen);
    if (dlen > 0 && !r.read_bytes(reinterpret_cast<uint8_t *>(out.detail.data()), dlen)) {
        out = {};
        return false;
    }
    out.status = static_cast<pf_unlock_status>(status);
    if (r.remaining() >= 4u) {
        r.read_u32(out.request_id);
    }
    return true;
}

std::vector<uint8_t> encode_agent_session(const uint8_t *payload, size_t len)
{
    if (payload == nullptr || len == 0 || len > kMaxControlPayload) {
        return {};
    }
    std::vector<uint8_t> body(payload, payload + len);
    return wrap_frame(ControlMessageType::agent_session, body);
}

bool is_safe_relative_transfer_path(const std::string &rel)
{
    if (rel.empty() || rel.size() > kMaxFileRelPathBytes) {
        return false;
    }
    if (rel.front() == '/' || rel.front() == '\\' || rel.back() == '/' || rel.back() == '\\') {
        return false;
    }
    if (rel.find(':') != std::string::npos || rel.find('\0') != std::string::npos) {
        return false;
    }
    size_t seg_start = 0;
    while (seg_start <= rel.size()) {
        size_t sep = rel.find_first_of("/\\", seg_start);
        const size_t seg_len = (sep == std::string::npos ? rel.size() : sep) - seg_start;
        if (seg_len == 0) {
            return false;
        }
        const std::string seg = rel.substr(seg_start, seg_len);
        if (seg == "." || seg == "..") {
            return false;
        }
        for (unsigned char ch : seg) {
            if (ch < 0x20u || ch == '<' || ch == '>' || ch == '"' || ch == '|' || ch == '?' || ch == '*') {
                return false;
            }
        }
        if (sep == std::string::npos) {
            break;
        }
        seg_start = sep + 1;
    }
    return true;
}

std::vector<uint8_t> encode_set_privacy_screen(const SetPrivacyScreenMsg &msg)
{
    std::vector<uint8_t> p = {static_cast<uint8_t>(msg.enabled ? 1u : 0u)};
    return wrap_frame(ControlMessageType::set_privacy_screen, p);
}

bool decode_set_privacy_screen(const uint8_t *payload, size_t len, SetPrivacyScreenMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t en = 0;
    if (!r.read_u8(en) || en > 1u || !r.at_end()) {
        return false;
    }
    out.enabled = (en != 0);
    return true;
}

std::vector<uint8_t> encode_privacy_state(const PrivacyStateMsg &msg)
{
    std::vector<uint8_t> p = {static_cast<uint8_t>(msg.supported ? 1u : 0u),
                              static_cast<uint8_t>(msg.enabled ? 1u : 0u)};
    return wrap_frame(ControlMessageType::privacy_state, p);
}

bool decode_privacy_state(const uint8_t *payload, size_t len, PrivacyStateMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint8_t sup = 0;
    uint8_t en = 0;
    if (!r.read_u8(sup) || !r.read_u8(en) || sup > 1u || en > 1u || !r.at_end()) {
        return false;
    }
    out.supported = (sup != 0);
    out.enabled = (en != 0);
    return true;
}

std::vector<uint8_t> encode_file_clipboard_manifest(const FileClipboardManifestMsg &msg)
{
    if (msg.manifest_id == 0 || msg.entries.empty() || msg.entries.size() > kMaxFileManifestEntries) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(10 + msg.entries.size() * 48);
    write_u64(p, msg.manifest_id);
    write_u16(p, static_cast<uint16_t>(msg.entries.size()));
    for (const auto &e : msg.entries) {
        if (!is_safe_relative_transfer_path(e.rel_path_utf8)) {
            return {};
        }
        write_u8(p, e.is_dir ? 1u : 0u);
        write_u64(p, e.is_dir ? 0ull : e.size_bytes);
        write_u64(p, e.mtime_unix_sec);
        write_u16(p, static_cast<uint16_t>(e.rel_path_utf8.size()));
        write_bytes(p, reinterpret_cast<const uint8_t *>(e.rel_path_utf8.data()), e.rel_path_utf8.size());
        if (p.size() > kMaxControlPayload) {
            return {};
        }
    }
    return wrap_frame(ControlMessageType::file_clipboard_manifest, p);
}

bool decode_file_clipboard_manifest(const uint8_t *payload, size_t len, FileClipboardManifestMsg &out)
{
    out = {};
    Reader r(payload, len);
    uint16_t count = 0;
    if (!r.read_u64(out.manifest_id) || !r.read_u16(count) || out.manifest_id == 0 || count == 0
        || count > kMaxFileManifestEntries) {
        out = {};
        return false;
    }
    out.entries.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        FileManifestEntry e{};
        uint8_t dir_flag = 0;
        uint16_t path_len = 0;
        if (!r.read_u8(dir_flag) || dir_flag > 1u || !r.read_u64(e.size_bytes) || !r.read_u64(e.mtime_unix_sec)
            || !r.read_u16(path_len) || path_len == 0 || path_len > kMaxFileRelPathBytes) {
            out = {};
            return false;
        }
        e.is_dir = (dir_flag != 0);
        e.rel_path_utf8.resize(path_len);
        if (!r.read_bytes(reinterpret_cast<uint8_t *>(e.rel_path_utf8.data()), path_len)
            || !is_safe_relative_transfer_path(e.rel_path_utf8)) {
            out = {};
            return false;
        }
        out.entries.push_back(std::move(e));
    }
    if (!r.at_end()) {
        out = {};
        return false;
    }
    return true;
}

std::vector<uint8_t> encode_file_pull_request(const FilePullRequestMsg &msg)
{
    if (msg.request_id == 0 || msg.manifest_id == 0) {
        return {};
    }
    std::vector<uint8_t> p;
    p.reserve(20);
    write_u64(p, msg.request_id);
    write_u64(p, msg.manifest_id);
    write_u32(p, msg.entry_index);
    return wrap_frame(ControlMessageType::file_pull_request, p);
}

bool decode_file_pull_request(const uint8_t *payload, size_t len, FilePullRequestMsg &out)
{
    out = {};
    Reader r(payload, len);
    if (!r.read_u64(out.request_id) || !r.read_u64(out.manifest_id) || !r.read_u32(out.entry_index) || !r.at_end()
        || out.request_id == 0 || out.manifest_id == 0) {
        out = {};
        return false;
    }
    return true;
}

std::vector<uint8_t> encode_bulk_clipboard_png_header(uint64_t png_bytes)
{
    if (png_bytes == 0 || png_bytes > kMaxClipboardPngBytes) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(13);
    out.insert(out.end(), {'P', 'F', 'B', '1'});
    write_u8(out, static_cast<uint8_t>(BulkStreamKind::clipboard_png));
    write_u64(out, png_bytes);
    return out;
}

std::vector<uint8_t> encode_bulk_dropped_file_header(const BulkStreamHeader &hdr)
{
    if (!is_safe_relative_transfer_path(hdr.rel_path_utf8) || hdr.batch_id == 0 || hdr.batch_total_files == 0) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(48 + hdr.rel_path_utf8.size());
    out.insert(out.end(), {'P', 'F', 'B', '1'});
    write_u8(out, static_cast<uint8_t>(BulkStreamKind::dropped_file));
    write_u64(out, hdr.batch_id);
    write_u32(out, hdr.file_index);
    write_u32(out, hdr.batch_total_files);
    write_u64(out, hdr.total_batch_bytes);
    write_u64(out, hdr.is_dir ? 0ull : hdr.payload_bytes);
    write_u64(out, hdr.mtime_unix_sec);
    write_u8(out, hdr.is_dir ? 1u : 0u);
    write_u16(out, static_cast<uint16_t>(hdr.rel_path_utf8.size()));
    write_bytes(out, reinterpret_cast<const uint8_t *>(hdr.rel_path_utf8.data()), hdr.rel_path_utf8.size());
    return out;
}

std::vector<uint8_t> encode_bulk_pulled_file_header(const BulkStreamHeader &hdr)
{
    if (hdr.request_id == 0 || hdr.manifest_id == 0) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(34);
    out.insert(out.end(), {'P', 'F', 'B', '1'});
    write_u8(out, static_cast<uint8_t>(BulkStreamKind::pulled_file));
    write_u64(out, hdr.request_id);
    write_u64(out, hdr.manifest_id);
    write_u32(out, hdr.entry_index);
    write_u8(out, hdr.status);
    write_u64(out, hdr.status == 0 ? hdr.payload_bytes : 0ull);
    return out;
}

BulkHeaderParseResult decode_bulk_stream_header(const uint8_t *data, size_t len, BulkStreamHeader &out,
                                                size_t &consumed_bytes)
{
    out = {};
    consumed_bytes = 0;
    if (len < 5) {
        return BulkHeaderParseResult::need_more;
    }
    if (data[0] != 'P' || data[1] != 'F' || data[2] != 'B' || data[3] != '1') {
        return BulkHeaderParseResult::invalid;
    }
    const uint8_t kind = data[4];
    Reader r(data + 5, len - 5);
    if (kind == static_cast<uint8_t>(BulkStreamKind::clipboard_png)) {
        if (len < 13) {
            return BulkHeaderParseResult::need_more;
        }
        uint64_t bytes = 0;
        if (!r.read_u64(bytes) || bytes == 0 || bytes > kMaxClipboardPngBytes) {
            return BulkHeaderParseResult::invalid;
        }
        out.kind = BulkStreamKind::clipboard_png;
        out.payload_bytes = bytes;
        consumed_bytes = 13;
        return BulkHeaderParseResult::ok;
    }
    if (kind == static_cast<uint8_t>(BulkStreamKind::dropped_file)) {
        if (len < 5 + 43) {
            return BulkHeaderParseResult::need_more;
        }
        uint8_t is_dir_flag = 0;
        uint16_t path_len = 0;
        if (!r.read_u64(out.batch_id) || !r.read_u32(out.file_index) || !r.read_u32(out.batch_total_files)
            || !r.read_u64(out.total_batch_bytes) || !r.read_u64(out.payload_bytes) || !r.read_u64(out.mtime_unix_sec)
            || !r.read_u8(is_dir_flag) || !r.read_u16(path_len)) {
            return BulkHeaderParseResult::invalid;
        }
        if (out.batch_id == 0 || out.batch_total_files == 0 || is_dir_flag > 1u || path_len == 0
            || path_len > kMaxFileRelPathBytes) {
            return BulkHeaderParseResult::invalid;
        }
        if (len < 5 + 43 + static_cast<size_t>(path_len)) {
            return BulkHeaderParseResult::need_more;
        }
        out.kind = BulkStreamKind::dropped_file;
        out.is_dir = (is_dir_flag != 0);
        if (out.is_dir && out.payload_bytes != 0) {
            return BulkHeaderParseResult::invalid;
        }
        out.rel_path_utf8.resize(path_len);
        if (!r.read_bytes(reinterpret_cast<uint8_t *>(out.rel_path_utf8.data()), path_len)
            || !is_safe_relative_transfer_path(out.rel_path_utf8)) {
            return BulkHeaderParseResult::invalid;
        }
        consumed_bytes = 5 + 43 + static_cast<size_t>(path_len);
        return BulkHeaderParseResult::ok;
    }
    if (kind == static_cast<uint8_t>(BulkStreamKind::pulled_file)) {
        if (len < 5 + 29) {
            return BulkHeaderParseResult::need_more;
        }
        if (!r.read_u64(out.request_id) || !r.read_u64(out.manifest_id) || !r.read_u32(out.entry_index)
            || !r.read_u8(out.status) || !r.read_u64(out.payload_bytes)) {
            return BulkHeaderParseResult::invalid;
        }
        if (out.request_id == 0 || out.manifest_id == 0 || (out.status != 0 && out.payload_bytes != 0)) {
            return BulkHeaderParseResult::invalid;
        }
        out.kind = BulkStreamKind::pulled_file;
        consumed_bytes = 5 + 29;
        return BulkHeaderParseResult::ok;
    }
    return BulkHeaderParseResult::invalid;
}

void InboundBulkStreamDemux::on_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin,
                                     const HeaderCallback &on_header, const PayloadCallback &on_payload)
{
    auto &slot = streams_[stream_id];
    if (slot.discard) {
        if (fin) {
            streams_.erase(stream_id);
        }
        return;
    }

    if (!slot.header_parsed) {
        if (slot.header_buf.empty()) {
            size_t consumed = 0;
            const BulkHeaderParseResult res = decode_bulk_stream_header(data, len, slot.header, consumed);
            if (res == BulkHeaderParseResult::ok) {
                slot.header_parsed = true;
                if (on_header && !on_header(stream_id, slot.header)) {
                    if (fin) {
                        streams_.erase(stream_id);
                    } else {
                        slot.discard = true;
                    }
                    return;
                }
                const size_t rem = len - consumed;
                if (on_payload) {
                    on_payload(stream_id, slot.header, (rem > 0 && data != nullptr) ? (data + consumed) : nullptr, rem,
                               fin);
                }
                if (fin) {
                    streams_.erase(stream_id);
                }
                return;
            }
            if (res == BulkHeaderParseResult::invalid || len >= kMaxHeaderBufferBytes || fin) {
                if (fin) {
                    streams_.erase(stream_id);
                } else {
                    slot.discard = true;
                }
                return;
            }
            if (len > 0 && data != nullptr) {
                slot.header_buf.assign(data, data + len);
            }
            return;
        }

        size_t take = 0;
        if (len > 0 && data != nullptr && slot.header_buf.size() < kMaxHeaderBufferBytes) {
            take = std::min(len, kMaxHeaderBufferBytes - slot.header_buf.size());
            slot.header_buf.insert(slot.header_buf.end(), data, data + take);
        }
        size_t consumed = 0;
        const BulkHeaderParseResult res =
            decode_bulk_stream_header(slot.header_buf.data(), slot.header_buf.size(), slot.header, consumed);
        if (res == BulkHeaderParseResult::ok) {
            slot.header_parsed = true;
            if (on_header && !on_header(stream_id, slot.header)) {
                std::vector<uint8_t>().swap(slot.header_buf);
                if (fin) {
                    streams_.erase(stream_id);
                } else {
                    slot.discard = true;
                }
                return;
            }
            const size_t buf_rem = slot.header_buf.size() - consumed;
            const size_t tail_rem = len - take;
            if (on_payload) {
                if (tail_rem == 0) {
                    on_payload(stream_id, slot.header, buf_rem > 0 ? (slot.header_buf.data() + consumed) : nullptr,
                               buf_rem, fin);
                } else {
                    if (buf_rem > 0) {
                        on_payload(stream_id, slot.header, slot.header_buf.data() + consumed, buf_rem, false);
                    }
                    on_payload(stream_id, slot.header, data + take, tail_rem, fin);
                }
            }
            std::vector<uint8_t>().swap(slot.header_buf);
            if (fin) {
                streams_.erase(stream_id);
            }
            return;
        }
        if (res == BulkHeaderParseResult::invalid || slot.header_buf.size() >= kMaxHeaderBufferBytes || fin) {
            std::vector<uint8_t>().swap(slot.header_buf);
            if (fin) {
                streams_.erase(stream_id);
            } else {
                slot.discard = true;
            }
            return;
        }
        return;
    }

    if (on_payload) {
        on_payload(stream_id, slot.header, data, len, fin);
    }
    if (fin) {
        streams_.erase(stream_id);
    }
}

void InboundBulkStreamDemux::on_closed(int64_t stream_id, bool aborted, const AbortedCallback &on_aborted)
{
    auto it = streams_.find(stream_id);
    const bool was_incomplete = (it != streams_.end());
    const bool was_accepted = was_incomplete && it->second.header_parsed && !it->second.discard;
    if (was_incomplete) {
        streams_.erase(it);
    }
    if ((aborted || was_accepted) && on_aborted) {
        on_aborted(stream_id);
    }
}

void InboundBulkStreamDemux::clear()
{
    streams_.clear();
}

bool ControlFrameDecoder::feed(const uint8_t *data, size_t len)
{
    if (len == 0) {
        return true;
    }
    if (buffer_.size() + len > kMaxBufferedBytes) {
        return false;
    }
    buffer_.insert(buffer_.end(), data, data + len);
    return true;
}

bool ControlFrameDecoder::next(DecodedControlFrame &out, bool &protocol_error)
{
    protocol_error = false;
    if (buffer_.size() < kControlFrameHeaderSize) {
        return false;
    }
    const uint8_t type = buffer_[0];
    const uint8_t flags = buffer_[1];
    if ((flags & 0xF0u) != 0) {
        protocol_error = true;
        return false;
    }
    const uint32_t payload_len = (static_cast<uint32_t>(flags & 0x0Fu) << 16)
        | (static_cast<uint32_t>(buffer_[2]) << 8) | static_cast<uint32_t>(buffer_[3]);
    if (payload_len > kMaxControlPayload) {
        protocol_error = true;
        return false;
    }
    const size_t total = kControlFrameHeaderSize + payload_len;
    if (buffer_.size() < total) {
        return false;
    }
    out.type = static_cast<ControlMessageType>(type);
    out.flags = flags;
    out.payload.assign(buffer_.begin() + kControlFrameHeaderSize, buffer_.begin() + total);
    buffer_.erase(buffer_.begin(), buffer_.begin() + total);
    // 消费完大控制帧（如 256 KiB 剪贴板文本或大光标）后释放高水位容量，避免永久滞留数百 KiB。
    if (buffer_.empty() && buffer_.capacity() > 16384u) {
        std::vector<uint8_t>().swap(buffer_);
    }
    return true;
}

} // namespace pf::net
