#include "amf_decoder.h"

#include "../log.h"
#include "../net/control_protocol.h"
#include "hw_encoder.h"

#ifdef _MSC_VER
#  pragma warning(push)
#  pragma warning(disable : 4100 4263 4264)
#endif
#include <AMF/components/Component.h>
#include <AMF/components/ComponentCaps.h>
#include <AMF/components/VideoDecoderUVD.h>
#include <AMF/core/Factory.h>
#ifdef _MSC_VER
#  pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pf::win {

namespace {

const char *amf_dec_result_name(AMF_RESULT res)
{
    switch (res) {
    case AMF_OK:
        return "OK";
    case AMF_FAIL:
        return "FAIL";
    case AMF_UNEXPECTED:
        return "UNEXPECTED";
    case AMF_ACCESS_DENIED:
        return "ACCESS_DENIED";
    case AMF_INVALID_ARG:
        return "INVALID_ARG";
    case AMF_OUT_OF_RANGE:
        return "OUT_OF_RANGE";
    case AMF_OUT_OF_MEMORY:
        return "OUT_OF_MEMORY";
    case AMF_INVALID_POINTER:
        return "INVALID_POINTER";
    case AMF_NO_INTERFACE:
        return "NO_INTERFACE";
    case AMF_NOT_IMPLEMENTED:
        return "NOT_IMPLEMENTED";
    case AMF_NOT_SUPPORTED:
        return "NOT_SUPPORTED";
    case AMF_NOT_FOUND:
        return "NOT_FOUND";
    case AMF_ALREADY_INITIALIZED:
        return "ALREADY_INITIALIZED";
    case AMF_NOT_INITIALIZED:
        return "NOT_INITIALIZED";
    case AMF_INVALID_FORMAT:
        return "INVALID_FORMAT";
    case AMF_WRONG_STATE:
        return "WRONG_STATE";
    case AMF_NO_DEVICE:
        return "NO_DEVICE";
    case AMF_DIRECTX_FAILED:
        return "DIRECTX_FAILED";
    case AMF_REPEAT:
        return "REPEAT";
    case AMF_INPUT_FULL:
        return "INPUT_FULL";
    case AMF_EOF:
        return "EOF";
    default:
        return "ERR";
    }
}

std::string amf_dec_error_string(const char *what, AMF_RESULT res)
{
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s: AMF_%s (%d)", what, amf_dec_result_name(res), static_cast<int>(res));
    return buf;
}

bool load_amf_dec_factory(HMODULE &out_dll, amf::AMFFactory *&out_factory, bool &dll_missing, bool &unsupported,
                          std::string &error)
{
    dll_missing = false;
    out_dll = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (out_dll == nullptr) {
        dll_missing = true;
        unsupported = true;
        error = "amfrt64.dll not found in System32";
        return false;
    }

    auto init_fn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(out_dll, AMF_INIT_FUNCTION_NAME));
    auto ver_fn = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(out_dll, AMF_QUERY_VERSION_FUNCTION_NAME));
    if (init_fn == nullptr) {
        FreeLibrary(out_dll);
        out_dll = nullptr;
        dll_missing = true;
        unsupported = true;
        error = "AMFInit entry point missing in amfrt64.dll";
        return false;
    }

    amf_uint64 runtime_ver = AMF_FULL_VERSION;
    if (ver_fn != nullptr) {
        ver_fn(&runtime_ver);
    }

    AMF_RESULT res = init_fn(AMF_FULL_VERSION, &out_factory);
    if (res != AMF_OK && runtime_ver != 0 && runtime_ver != AMF_FULL_VERSION) {
        res = init_fn(runtime_ver, &out_factory);
    }
    if (res != AMF_OK || out_factory == nullptr) {
        FreeLibrary(out_dll);
        out_dll = nullptr;
        out_factory = nullptr;
        unsupported = true;
        error = amf_dec_error_string("AMFInit", res);
        return false;
    }
    return true;
}

void polite_dec_wait(int64_t start_us, int64_t spin_budget_us)
{
    if (now_us() - start_us < spin_budget_us) {
        if (!SwitchToThread()) {
            YieldProcessor();
        }
    } else {
        Sleep(1);
    }
}

// ---- 轻量级序列头解析器（H.264 SPS / HEVC SPS / AV1 OBU_SEQUENCE_HEADER） ----
// 用于在首帧及动态切屏/改分辨率时提取精确裁剪尺寸，并在送入 AMF NV12 解码器前拒绝非 8-bit 4:2:0 码流。

class BitReader {
public:
    BitReader(const uint8_t *data, size_t size) : data_(data), total_bits_(size * 8u) {}

    bool read_bit(uint32_t &out)
    {
        if (bit_pos_ >= total_bits_) {
            return false;
        }
        const uint8_t byte = data_[bit_pos_ >> 3];
        out = (byte >> (7u - (bit_pos_ & 7u))) & 1u;
        ++bit_pos_;
        return true;
    }

    bool read_bits(uint32_t count, uint32_t &out)
    {
        out = 0;
        if (count > 32u || bit_pos_ + count > total_bits_) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t b = 0;
            if (!read_bit(b)) {
                return false;
            }
            out = (out << 1u) | b;
        }
        return true;
    }

    bool skip_bits(size_t count)
    {
        if (bit_pos_ + count > total_bits_) {
            return false;
        }
        bit_pos_ += count;
        return true;
    }

    bool read_ue(uint32_t &out)
    {
        uint32_t leading_zeros = 0;
        uint32_t b = 0;
        while (true) {
            if (!read_bit(b)) {
                return false;
            }
            if (b != 0) {
                break;
            }
            if (++leading_zeros > 31u) {
                return false;
            }
        }
        if (leading_zeros == 0) {
            out = 0;
            return true;
        }
        uint32_t suffix = 0;
        if (!read_bits(leading_zeros, suffix)) {
            return false;
        }
        out = ((1u << leading_zeros) - 1u) + suffix;
        return true;
    }

    bool read_se(int32_t &out)
    {
        uint32_t code = 0;
        if (!read_ue(code)) {
            return false;
        }
        const int32_t mag = static_cast<int32_t>((code + 1u) >> 1u);
        out = (code & 1u) != 0 ? mag : -mag;
        return true;
    }

    bool skip_av1_uvlc()
    {
        uint32_t leading_zeros = 0;
        while (true) {
            uint32_t done = 0;
            if (!read_bit(done)) {
                return false;
            }
            if (done != 0) {
                break;
            }
            ++leading_zeros;
            if (leading_zeros >= 32u) {
                return true;
            }
        }
        return skip_bits(leading_zeros);
    }

private:
    const uint8_t *data_ = nullptr;
    size_t total_bits_ = 0;
    size_t bit_pos_ = 0;
};

void unescape_rbsp(const uint8_t *src, size_t len, std::vector<uint8_t> &rbsp)
{
    rbsp.clear();
    rbsp.reserve(len);
    size_t zeros = 0;
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = src[i];
        if (zeros >= 2 && b == 0x03 && i + 1 < len && src[i + 1] <= 0x03) {
            zeros = 0;
            continue;
        }
        rbsp.push_back(b);
        zeros = (b == 0x00) ? (zeros + 1) : 0;
    }
}

struct SequenceHeaderInfo {
    bool found = false;
    uint32_t width = 0;
    uint32_t height = 0;
};

template <typename Fn>
void for_each_annexb_nal(const uint8_t *data, size_t size, Fn &&fn)
{
    size_t i = 0;
    auto find_start = [&](size_t from, size_t &nal_start, size_t &prefix_pos) -> bool {
        for (size_t p = from; p + 3 <= size; ++p) {
            if (data[p] == 0x00 && data[p + 1] == 0x00) {
                if (data[p + 2] == 0x01) {
                    prefix_pos = (p > from && data[p - 1] == 0x00) ? (p - 1) : p;
                    nal_start = p + 3;
                    return true;
                }
                if (p + 4 <= size && data[p + 2] == 0x00 && data[p + 3] == 0x01) {
                    prefix_pos = p;
                    nal_start = p + 4;
                    return true;
                }
            }
        }
        return false;
    };

    size_t nal_start = 0;
    size_t prefix_pos = 0;
    if (!find_start(0, nal_start, prefix_pos)) {
        return;
    }
    i = nal_start;
    while (i < size) {
        size_t next_nal = 0;
        size_t next_prefix = size;
        const bool has_next = find_start(i, next_nal, next_prefix);
        const size_t nal_end = has_next ? next_prefix : size;
        if (nal_end > i) {
            if (!fn(data + i, nal_end - i)) {
                return;
            }
        }
        if (!has_next) {
            break;
        }
        i = next_nal;
    }
}

bool parse_h264_sps_nal(const uint8_t *nal, size_t nal_len, SequenceHeaderInfo &out, bool &unsupported,
                        std::string &error)
{
    if (nal_len < 4) {
        return false;
    }
    std::vector<uint8_t> rbsp;
    unescape_rbsp(nal + 1, nal_len - 1, rbsp);
    BitReader br(rbsp.data(), rbsp.size());

    uint32_t profile_idc = 0;
    uint32_t constraint_flags = 0;
    uint32_t level_idc = 0;
    uint32_t sps_id = 0;
    if (!br.read_bits(8, profile_idc) || !br.read_bits(8, constraint_flags) || !br.read_bits(8, level_idc)
        || !br.read_ue(sps_id)) {
        return false;
    }

    uint32_t chroma_format_idc = 1;
    uint32_t bit_depth_luma_minus8 = 0;
    uint32_t bit_depth_chroma_minus8 = 0;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || profile_idc == 244 || profile_idc == 44
        || profile_idc == 83 || profile_idc == 86 || profile_idc == 118 || profile_idc == 128 || profile_idc == 138
        || profile_idc == 139 || profile_idc == 134 || profile_idc == 135) {
        if (!br.read_ue(chroma_format_idc)) {
            return false;
        }
        if (chroma_format_idc == 3) {
            uint32_t sep = 0;
            if (!br.read_bit(sep)) {
                return false;
            }
        }
        uint32_t qpprime = 0;
        uint32_t seq_scaling_present = 0;
        if (!br.read_ue(bit_depth_luma_minus8) || !br.read_ue(bit_depth_chroma_minus8) || !br.read_bit(qpprime)
            || !br.read_bit(seq_scaling_present)) {
            return false;
        }
        if (seq_scaling_present != 0) {
            const int list_count = (chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < list_count; ++i) {
                uint32_t present = 0;
                if (!br.read_bit(present)) {
                    return false;
                }
                if (present != 0) {
                    const int sz = (i < 6) ? 16 : 64;
                    int last_scale = 8;
                    int next_scale = 8;
                    for (int j = 0; j < sz; ++j) {
                        if (next_scale != 0) {
                            int32_t delta = 0;
                            if (!br.read_se(delta)) {
                                return false;
                            }
                            next_scale = (last_scale + delta + 256) % 256;
                        }
                        last_scale = (next_scale == 0) ? last_scale : next_scale;
                    }
                }
            }
        }
    }

    if (chroma_format_idc != 1 || bit_depth_luma_minus8 != 0 || bit_depth_chroma_minus8 != 0) {
        unsupported = true;
        error = "AMF H.264 hardware decoder only supports 8-bit YUV 4:2:0";
        return false;
    }

    uint32_t log2_max_fn = 0;
    uint32_t poc_type = 0;
    if (!br.read_ue(log2_max_fn) || !br.read_ue(poc_type)) {
        return false;
    }
    if (poc_type == 0) {
        uint32_t log2_max_poc = 0;
        if (!br.read_ue(log2_max_poc)) {
            return false;
        }
    } else if (poc_type == 1) {
        uint32_t always_zero = 0;
        int32_t off_non_ref = 0;
        int32_t off_t2b = 0;
        uint32_t cycle_cnt = 0;
        if (!br.read_bit(always_zero) || !br.read_se(off_non_ref) || !br.read_se(off_t2b) || !br.read_ue(cycle_cnt)
            || cycle_cnt > 256u) {
            return false;
        }
        for (uint32_t i = 0; i < cycle_cnt; ++i) {
            int32_t off = 0;
            if (!br.read_se(off)) {
                return false;
            }
        }
    } else if (poc_type != 2) {
        return false;
    }

    uint32_t max_num_ref = 0;
    uint32_t gaps_allowed = 0;
    uint32_t pic_w_mbs_m1 = 0;
    uint32_t pic_h_units_m1 = 0;
    uint32_t frame_mbs_only = 0;
    if (!br.read_ue(max_num_ref) || !br.read_bit(gaps_allowed) || !br.read_ue(pic_w_mbs_m1)
        || !br.read_ue(pic_h_units_m1) || !br.read_bit(frame_mbs_only)) {
        return false;
    }
    if (frame_mbs_only == 0) {
        uint32_t mbaff = 0;
        if (!br.read_bit(mbaff)) {
            return false;
        }
    }
    uint32_t direct_8x8 = 0;
    uint32_t frame_cropping = 0;
    if (!br.read_bit(direct_8x8) || !br.read_bit(frame_cropping)) {
        return false;
    }
    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    if (frame_cropping != 0) {
        if (!br.read_ue(crop_l) || !br.read_ue(crop_r) || !br.read_ue(crop_t) || !br.read_ue(crop_b)) {
            return false;
        }
    }

    const uint32_t coded_w = (pic_w_mbs_m1 + 1u) * 16u;
    const uint32_t coded_h = (pic_h_units_m1 + 1u) * 16u * (frame_mbs_only != 0 ? 1u : 2u);
    const uint32_t crop_unit_x = 2u;
    const uint32_t crop_unit_y = 2u * (2u - (frame_mbs_only != 0 ? 1u : 0u));
    const uint32_t sub_w = (crop_l + crop_r) * crop_unit_x;
    const uint32_t sub_h = (crop_t + crop_b) * crop_unit_y;
    if (coded_w <= sub_w || coded_h <= sub_h) {
        return false;
    }

    out.found = true;
    out.width = coded_w - sub_w;
    out.height = coded_h - sub_h;
    return true;
}

bool parse_hevc_sps_nal(const uint8_t *nal, size_t nal_len, SequenceHeaderInfo &out, bool &unsupported,
                        std::string &error)
{
    if (nal_len < 15) {
        return false;
    }
    std::vector<uint8_t> rbsp;
    unescape_rbsp(nal + 2, nal_len - 2, rbsp);
    BitReader br(rbsp.data(), rbsp.size());

    uint32_t vps_id = 0;
    uint32_t max_sub_layers_m1 = 0;
    uint32_t nesting = 0;
    if (!br.read_bits(4, vps_id) || !br.read_bits(3, max_sub_layers_m1) || !br.read_bit(nesting)
        || max_sub_layers_m1 > 6u) {
        return false;
    }

    // profile_tier_level(1, max_sub_layers_m1)：通用层固定 96 bit。
    if (!br.skip_bits(96)) {
        return false;
    }
    std::array<uint32_t, 7> sub_prof{};
    std::array<uint32_t, 7> sub_lvl{};
    for (uint32_t i = 0; i < max_sub_layers_m1; ++i) {
        if (!br.read_bit(sub_prof[i]) || !br.read_bit(sub_lvl[i])) {
            return false;
        }
    }
    if (max_sub_layers_m1 > 0) {
        for (uint32_t i = max_sub_layers_m1; i < 8u; ++i) {
            if (!br.skip_bits(2)) {
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < max_sub_layers_m1; ++i) {
        if (sub_prof[i] != 0 && !br.skip_bits(88)) {
            return false;
        }
        if (sub_lvl[i] != 0 && !br.skip_bits(8)) {
            return false;
        }
    }

    uint32_t sps_id = 0;
    uint32_t chroma_format_idc = 0;
    if (!br.read_ue(sps_id) || !br.read_ue(chroma_format_idc)) {
        return false;
    }
    if (chroma_format_idc == 3) {
        uint32_t sep = 0;
        if (!br.read_bit(sep)) {
            return false;
        }
    }

    uint32_t pic_w = 0;
    uint32_t pic_h = 0;
    uint32_t conf_win = 0;
    if (!br.read_ue(pic_w) || !br.read_ue(pic_h) || !br.read_bit(conf_win) || pic_w == 0 || pic_h == 0) {
        return false;
    }
    uint32_t win_l = 0, win_r = 0, win_t = 0, win_b = 0;
    if (conf_win != 0) {
        if (!br.read_ue(win_l) || !br.read_ue(win_r) || !br.read_ue(win_t) || !br.read_ue(win_b)) {
            return false;
        }
    }

    uint32_t bit_depth_y_m8 = 0;
    uint32_t bit_depth_c_m8 = 0;
    if (!br.read_ue(bit_depth_y_m8) || !br.read_ue(bit_depth_c_m8)) {
        return false;
    }
    if (chroma_format_idc != 1 || bit_depth_y_m8 != 0 || bit_depth_c_m8 != 0) {
        unsupported = true;
        error = "AMF HEVC hardware decoder only supports 8-bit YUV 4:2:0";
        return false;
    }

    const uint32_t sub_w = (win_l + win_r) * 2u;
    const uint32_t sub_h = (win_t + win_b) * 2u;
    if (pic_w <= sub_w || pic_h <= sub_h) {
        return false;
    }

    out.found = true;
    out.width = pic_w - sub_w;
    out.height = pic_h - sub_h;
    return true;
}

bool parse_av1_seq_header_obu(const uint8_t *payload, size_t len, SequenceHeaderInfo &out, bool &unsupported,
                              std::string &error)
{
    BitReader br(payload, len);
    uint32_t seq_profile = 0;
    uint32_t still_picture = 0;
    uint32_t reduced_still = 0;
    if (!br.read_bits(3, seq_profile) || !br.read_bit(still_picture) || !br.read_bit(reduced_still)) {
        return false;
    }
    if (seq_profile != 0) {
        unsupported = true;
        error = "AMF AV1 hardware decoder only supports Main Profile (8-bit YUV 4:2:0)";
        return false;
    }

    if (reduced_still != 0) {
        if (!br.skip_bits(5)) {
            return false;
        }
    } else {
        uint32_t timing_present = 0;
        if (!br.read_bit(timing_present)) {
            return false;
        }
        uint32_t decoder_model_present = 0;
        uint32_t buffer_delay_len_m1 = 0;
        if (timing_present != 0) {
            uint32_t eq_pic_interval = 0;
            if (!br.skip_bits(64) || !br.read_bit(eq_pic_interval)) {
                return false;
            }
            if (eq_pic_interval != 0 && !br.skip_av1_uvlc()) {
                return false;
            }
            if (!br.read_bit(decoder_model_present)) {
                return false;
            }
            if (decoder_model_present != 0) {
                if (!br.read_bits(5, buffer_delay_len_m1) || !br.skip_bits(32 + 5 + 5)) {
                    return false;
                }
            }
        }
        uint32_t init_disp_delay_present = 0;
        uint32_t op_cnt_m1 = 0;
        if (!br.read_bit(init_disp_delay_present) || !br.read_bits(5, op_cnt_m1)) {
            return false;
        }
        for (uint32_t i = 0; i <= op_cnt_m1; ++i) {
            uint32_t seq_lvl = 0;
            if (!br.skip_bits(12) || !br.read_bits(5, seq_lvl)) {
                return false;
            }
            if (seq_lvl > 7u && !br.skip_bits(1)) {
                return false;
            }
            if (decoder_model_present != 0) {
                uint32_t op_dec_model = 0;
                if (!br.read_bit(op_dec_model)) {
                    return false;
                }
                if (op_dec_model != 0) {
                    const size_t n = static_cast<size_t>(buffer_delay_len_m1) + 1u;
                    if (!br.skip_bits(n + n + 1u)) {
                        return false;
                    }
                }
            }
            if (init_disp_delay_present != 0) {
                uint32_t op_disp_delay = 0;
                if (!br.read_bit(op_disp_delay)) {
                    return false;
                }
                if (op_disp_delay != 0 && !br.skip_bits(4)) {
                    return false;
                }
            }
        }
    }

    uint32_t w_bits_m1 = 0;
    uint32_t h_bits_m1 = 0;
    uint32_t max_w_m1 = 0;
    uint32_t max_h_m1 = 0;
    if (!br.read_bits(4, w_bits_m1) || !br.read_bits(4, h_bits_m1) || !br.read_bits(w_bits_m1 + 1u, max_w_m1)
        || !br.read_bits(h_bits_m1 + 1u, max_h_m1)) {
        return false;
    }

    out.found = true;
    out.width = max_w_m1 + 1u;
    out.height = max_h_m1 + 1u;
    return true;
}

bool parse_sequence_header(pf_codec codec, const uint8_t *data, size_t size, SequenceHeaderInfo &out, bool &unsupported,
                           std::string &error)
{
    out = {};
    unsupported = false;
    if (data == nullptr || size == 0) {
        return true;
    }

    if (codec == PF_CODEC_H264) {
        bool ok = true;
        for_each_annexb_nal(data, size, [&](const uint8_t *nal, size_t len) {
            if ((nal[0] & 0x1Fu) == 7u) {
                if (!parse_h264_sps_nal(nal, len, out, unsupported, error) && unsupported) {
                    ok = false;
                }
                return false;
            }
            return true;
        });
        return ok;
    }

    if (codec == PF_CODEC_HEVC) {
        bool ok = true;
        for_each_annexb_nal(data, size, [&](const uint8_t *nal, size_t len) {
            if (len >= 2 && ((nal[0] >> 1u) & 0x3Fu) == 33u) {
                if (!parse_hevc_sps_nal(nal, len, out, unsupported, error) && unsupported) {
                    ok = false;
                }
                return false;
            }
            return true;
        });
        return ok;
    }

    if (codec == PF_CODEC_AV1) {
        size_t pos = 0;
        while (pos < size) {
            const uint8_t hdr = data[pos++];
            if ((hdr & 0x80u) != 0) {
                break;
            }
            const uint8_t obu_type = (hdr >> 3u) & 0x0Fu;
            const bool has_ext = (hdr & 0x04u) != 0;
            const bool has_size = (hdr & 0x02u) != 0;
            if (has_ext) {
                if (pos >= size) {
                    break;
                }
                ++pos;
            }
            size_t obu_size = size - pos;
            if (has_size) {
                uint64_t val = 0;
                bool valid_leb = false;
                for (int i = 0; i < 8 && pos < size; ++i) {
                    const uint8_t b = data[pos++];
                    val |= static_cast<uint64_t>(b & 0x7Fu) << (i * 7);
                    if ((b & 0x80u) == 0) {
                        valid_leb = true;
                        break;
                    }
                }
                if (!valid_leb || val > size - pos) {
                    break;
                }
                obu_size = static_cast<size_t>(val);
            }
            if (obu_type == 1u) {
                if (!parse_av1_seq_header_obu(data + pos, obu_size, out, unsupported, error) && unsupported) {
                    return false;
                }
                break;
            }
            pos += obu_size;
        }
        return true;
    }

    return true;
}

bool check_decoder_hw_caps(amf::AMFComponent *comp, uint32_t &min_w, uint32_t &max_w, uint32_t &min_h, uint32_t &max_h,
                           std::string &why)
{
    amf::AMFCapsPtr caps;
    const AMF_RESULT res = comp->GetCaps(&caps);
    if (res != AMF_OK || caps == nullptr) {
        why = amf_dec_error_string("AMFDecoder::GetCaps", res);
        return false;
    }
    if (caps->GetAccelerationType() != amf::AMF_ACCEL_HARDWARE) {
        why = "AMF video decoder component is not hardware-accelerated (refusing software decode)";
        return false;
    }
    min_w = 16;
    max_w = 8192;
    min_h = 16;
    max_h = 8192;
    amf::AMFIOCapsPtr in_caps;
    if (caps->GetInputCaps(&in_caps) == AMF_OK && in_caps != nullptr) {
        amf_int32 mnx = 0, mxx = 0, mny = 0, mxy = 0;
        in_caps->GetWidthRange(&mnx, &mxx);
        in_caps->GetHeightRange(&mny, &mxy);
        if (mnx > 0) {
            min_w = static_cast<uint32_t>(mnx);
        }
        if (mxx > 0) {
            max_w = static_cast<uint32_t>(mxx);
        }
        if (mny > 0) {
            min_h = static_cast<uint32_t>(mny);
        }
        if (mxy > 0) {
            max_h = static_cast<uint32_t>(mxy);
        }
    }
    return true;
}

class AmfDecoder final : public VideoDecoder {
public:
    ~AmfDecoder() override { close(); }

    bool init(ComPtr<ID3D11Device> device, pf_codec codec, uint32_t reference_window, bool &dll_missing,
              bool &unsupported, std::string &error)
    {
        dll_missing = false;
        unsupported = false;
        if (device == nullptr) {
            error = "D3D11 device is null";
            return false;
        }
        std::string adapter_name;
        if (get_d3d11_device_vendor_id(device.Get(), &adapter_name) != 0x1002) {
            unsupported = true;
            error = "D3D11 adapter '" + adapter_name + "' is not an AMD GPU";
            return false;
        }

        switch (codec) {
        case PF_CODEC_H264:
            comp_id_ = AMFVideoDecoderUVD_H264_AVC;
            codec_label_ = "H.264";
            break;
        case PF_CODEC_HEVC:
            comp_id_ = AMFVideoDecoderHW_H265_HEVC;
            codec_label_ = "HEVC";
            break;
        case PF_CODEC_AV1:
            comp_id_ = AMFVideoDecoderHW_AV1;
            codec_label_ = "AV1";
            break;
        default:
            unsupported = true;
            error = "unknown video codec";
            return false;
        }

        device_ = std::move(device);
        device_->GetImmediateContext(&d3d_ctx_);
        ComPtr<ID3D11Multithread> mt;
        if (d3d_ctx_ && SUCCEEDED(d3d_ctx_.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        codec_ = codec;
        reference_window_ = std::max<uint32_t>(reference_window, 1u);

        if (!load_amf_dec_factory(dll_, factory_, dll_missing, unsupported, error)) {
            close();
            return false;
        }

        AMF_RESULT res = factory_->CreateContext(&context_);
        if (res != AMF_OK || context_ == nullptr) {
            error = amf_dec_error_string("AMFFactory::CreateContext(decode)", res);
            close();
            return false;
        }
        res = context_->InitDX11(device_.Get());
        if (res != AMF_OK) {
            unsupported = (res == AMF_NO_DEVICE || res == AMF_NOT_SUPPORTED || res == AMF_DIRECTX_FAILED);
            error = amf_dec_error_string("AMFContext::InitDX11(decode)", res);
            close();
            return false;
        }

        // 先按常见 1080p（自动夹在硬件支持范围内）完成一次硬解初始化验证：
        //   1. 立即淘汰不含真实 VCN 硬解单元的虚拟显示适配器或不支持该 codec 的核显（保证 create 阶段准确报 unsupported）；
        //   2. 若首个关键帧就是 1080p 则零额外初始化开销直接开解，其他分辨率在收到序列头时自动按实际尺寸重建。
        amf::AMFComponentPtr probe_comp;
        res = factory_->CreateComponent(context_, comp_id_, &probe_comp);
        if (res != AMF_OK || probe_comp == nullptr) {
            unsupported = true;
            error = std::string("AMD GPU does not support AMF hardware decode for ") + codec_label_ + " ("
                + amf_dec_error_string("CreateComponent", res) + ")";
            close();
            return false;
        }
        if (!check_decoder_hw_caps(probe_comp, min_w_, max_w_, min_h_, max_h_, error)) {
            probe_comp->Terminate();
            probe_comp = nullptr;
            unsupported = true;
            close();
            return false;
        }
        probe_comp->Terminate();
        probe_comp = nullptr;

        // 延迟到首帧解析出 SPS/序列头实际分辨率后再创建与初始化 AMF 组件，避免启动先按 1080p 预分配再销毁。
        width_ = 0;
        height_ = 0;
        return true;
    }

    bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                std::string &error) override
    {
        got_frame = false;
        if (context_ == nullptr || factory_ == nullptr) {
            error = "AMF decoder is not initialized";
            return false;
        }
        if (data == nullptr || size == 0) {
            return true;
        }

        SequenceHeaderInfo seq;
        bool seq_unsupported = false;
        if (!parse_sequence_header(codec_, data, size, seq, seq_unsupported, error)) {
            return false;
        }
        if (seq.found) {
            if (seq.width < min_w_ || seq.width > max_w_ || seq.height < min_h_ || seq.height > max_h_) {
                char msg[160];
                std::snprintf(msg, sizeof(msg),
                              "bitstream resolution %ux%u outside AMD AMF hardware decode range (%ux%u..%ux%u)",
                              seq.width, seq.height, min_w_, min_h_, max_w_, max_h_);
                error = msg;
                return false;
            }
            if (decoder_ == nullptr || seq.width != width_ || seq.height != height_) {
                held_surface_ = nullptr;
                bool unsup = false;
                if (!recreate_and_init_component(seq.width, seq.height, unsup, error)) {
                    return false;
                }
            }
            if (!stream_logged_ || seq.width != logged_w_ || seq.height != logged_h_) {
                log(PF_LOG_INFO, "decoder: AMD AMF %s (NV12), %ux%u", codec_label_, width_, height_);
                stream_logged_ = true;
                logged_w_ = width_;
                logged_h_ = height_;
            }
        } else if (!stream_logged_ || decoder_ == nullptr) {
            // 尚未见到序列头（例如中途切流前的残留 P 帧）：静默跳过等待关键帧。
            return true;
        }

        amf::AMFBufferPtr in_buf;
        AMF_RESULT res = context_->AllocBuffer(amf::AMF_MEMORY_HOST, size, &in_buf);
        if (res != AMF_OK || in_buf == nullptr || in_buf->GetNative() == nullptr) {
            error = amf_dec_error_string("AMFContext::AllocBuffer(decode)", res);
            return false;
        }
        std::memcpy(in_buf->GetNative(), data, size);
        in_buf->SetPts(static_cast<amf_pts>(tag));

        amf::AMFDataPtr drained_data;
        const int64_t submit_start_us = now_us();
        while (true) {
            res = decoder_->SubmitInput(in_buf);
            if (res == AMF_OK) {
                break;
            }
            if (res == AMF_INPUT_FULL || res == AMF_REPEAT) {
                amf::AMFDataPtr tmp;
                if (decoder_->QueryOutput(&tmp) == AMF_OK && tmp != nullptr) {
                    drained_data = std::move(tmp);
                }
                if (now_us() - submit_start_us > 100'000) {
                    error = amf_dec_error_string("AMFDecoder::SubmitInput(timeout)", res);
                    return false;
                }
                polite_dec_wait(submit_start_us, 1500);
                continue;
            }
            error = amf_dec_error_string("AMFDecoder::SubmitInput", res);
            return false;
        }
        in_buf = nullptr;

        amf::AMFDataPtr out_data;
        const int64_t query_start_us = now_us();
        while (true) {
            res = decoder_->QueryOutput(&out_data);
            if (res == AMF_OK && out_data != nullptr) {
                break;
            }
            if (res == AMF_EOF) {
                break;
            }
            if (res != AMF_REPEAT && res != AMF_OK) {
                error = amf_dec_error_string("AMFDecoder::QueryOutput", res);
                return false;
            }
            if (now_us() - query_start_us > 60'000) {
                break;
            }
            polite_dec_wait(query_start_us, 2000);
        }

        if (out_data == nullptr) {
            out_data = std::move(drained_data);
        }
        if (out_data == nullptr) {
            return true;
        }

        amf::AMFSurfacePtr surface(out_data);
        if (surface == nullptr) {
            error = "AMF decoder returned non-surface output";
            return false;
        }
        amf::AMFPlane *plane = surface->GetPlaneAt(0);
        auto *src_tex = plane != nullptr ? static_cast<ID3D11Texture2D *>(plane->GetNative()) : nullptr;
        if (src_tex == nullptr) {
            error = "AMF decoded DX11 surface has null ID3D11Texture2D";
            return false;
        }

        D3D11_TEXTURE2D_DESC src_desc{};
        src_tex->GetDesc(&src_desc);
        if (src_desc.Format != DXGI_FORMAT_NV12) {
            error = "AMF decoded surface is not DXGI_FORMAT_NV12";
            return false;
        }

        const uint32_t plane_w = (plane->GetWidth() > 0) ? static_cast<uint32_t>(plane->GetWidth()) : src_desc.Width;
        const uint32_t plane_h = (plane->GetHeight() > 0) ? static_cast<uint32_t>(plane->GetHeight()) : src_desc.Height;
        const uint32_t crop_w = std::min<uint32_t>(width_ != 0 ? width_ : plane_w, src_desc.Width);
        const uint32_t crop_h = std::min<uint32_t>(height_ != 0 ? height_ : plane_h, src_desc.Height);
        const int64_t out_tag = static_cast<int64_t>(surface->GetPts());

        if ((src_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 && src_desc.ArraySize == 1) {
            // 显存零拷贝：AMD Adrenalin VCN 表面自带 D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE，直接交给上屏着色器采样。
            held_surface_ = std::move(surface);
            frame = {};
            frame.texture = src_tex;
            frame.array_index = 0;
            frame.width = crop_w;
            frame.height = crop_h;
            frame.tag = out_tag;
            frame.format = PF_FRAME_FORMAT_D3D11_NV12;
            got_frame = true;
            return true;
        }

        // 兜底：若某个驱动版本的解码表面未带 D3D11_BIND_SHADER_RESOURCE，在 GPU 显存内做一次零 CPU 拷贝。
        ComPtr<ID3D11Texture2D> &dst_tex = srv_ring_[next_slot_++ % srv_ring_.size()];
        D3D11_TEXTURE2D_DESC existing{};
        if (dst_tex) {
            dst_tex->GetDesc(&existing);
        }
        if (!dst_tex || existing.Width != src_desc.Width || existing.Height != src_desc.Height) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = src_desc.Width;
            td.Height = src_desc.Height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_NV12;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            dst_tex.Reset();
            const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &dst_tex);
            if (FAILED(hr)) {
                error = "CreateTexture2D(AMF NV12 SRV) failed: " + hresult_string(hr);
                return false;
            }
        }
        d3d_ctx_->CopySubresourceRegion(dst_tex.Get(), 0, 0, 0, 0, src_tex, 0, nullptr);
        surface = nullptr;

        frame = {};
        frame.texture = dst_tex.Get();
        frame.array_index = 0;
        frame.width = crop_w;
        frame.height = crop_h;
        frame.tag = out_tag;
        frame.format = PF_FRAME_FORMAT_D3D11_NV12;
        got_frame = true;
        return true;
    }

    uint32_t reference_window() const override { return reference_window_; }
    pf_codec codec() const override { return codec_; }
    const char *name() const override { return "AMD AMF Decode"; }

private:
    bool recreate_and_init_component(uint32_t width, uint32_t height, bool &unsupported, std::string &error)
    {
        if (decoder_ != nullptr) {
            decoder_->Terminate();
            decoder_ = nullptr;
        }
        // 分辨率重建时同步清空旧 srv_ring_，避免旧分辨率拷贝纹理多活一帧。
        for (ComPtr<ID3D11Texture2D> &t : srv_ring_) {
            t.Reset();
        }
        AMF_RESULT res = factory_->CreateComponent(context_, comp_id_, &decoder_);
        if (res != AMF_OK || decoder_ == nullptr) {
            unsupported = true;
            error = amf_dec_error_string("AMFFactory::CreateComponent(decode)", res);
            return false;
        }

        // 零重排超低延迟模式，按实际参考窗口动态配置 DPB 与显存表面池，覆盖长参考窗口与渲染持有帧且不过量预占。
        const uint32_t dpb_size = std::clamp<uint32_t>(reference_window_ + 2u, 4u, 16u);
        const uint32_t pool_size = std::clamp<uint32_t>(dpb_size + 4u, 8u, 24u);
        decoder_->SetProperty(AMF_TIMESTAMP_MODE, static_cast<amf_int64>(AMF_TS_PRESENTATION));
        decoder_->SetProperty(AMF_VIDEO_DECODER_REORDER_MODE,
                              static_cast<amf_int64>(AMF_VIDEO_DECODER_MODE_LOW_LATENCY));
        decoder_->SetProperty(AMF_VIDEO_DECODER_LOW_LATENCY, true);
        decoder_->SetProperty(AMF_VIDEO_DECODER_SURFACE_CPU, false);
        decoder_->SetProperty(AMF_VIDEO_DECODER_DPB_SIZE, static_cast<amf_int64>(dpb_size));
        decoder_->SetProperty(AMF_VIDEO_DECODER_SURFACE_POOL_SIZE, static_cast<amf_int64>(pool_size));

        res = decoder_->Init(amf::AMF_SURFACE_NV12, static_cast<amf_int32>(width), static_cast<amf_int32>(height));
        if (res != AMF_OK) {
            unsupported = (res == AMF_NOT_SUPPORTED || res == AMF_INVALID_FORMAT || res == AMF_NO_DEVICE
                           || res == AMF_DIRECTX_FAILED || res == AMF_FAIL);
            error = amf_dec_error_string("AMFDecoder::Init(NV12)", res);
            decoder_->Terminate();
            decoder_ = nullptr;
            return false;
        }
        width_ = width;
        height_ = height;
        return true;
    }

    void close()
    {
        // 严格顺序：先释放持有的输出表面、解码组件与上下文，最后再 FreeLibrary(amfrt64.dll)。
        held_surface_ = nullptr;
        if (decoder_ != nullptr) {
            decoder_->Terminate();
            decoder_ = nullptr;
        }
        if (context_ != nullptr) {
            context_->Terminate();
            context_ = nullptr;
        }
        factory_ = nullptr;
        if (dll_ != nullptr) {
            FreeLibrary(dll_);
            dll_ = nullptr;
        }
        for (ComPtr<ID3D11Texture2D> &t : srv_ring_) {
            t.Reset();
        }
        d3d_ctx_.Reset();
        device_.Reset();
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> d3d_ctx_;
    HMODULE dll_ = nullptr;
    amf::AMFFactory *factory_ = nullptr;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr decoder_;
    amf::AMFSurfacePtr held_surface_;
    std::array<ComPtr<ID3D11Texture2D>, 2> srv_ring_{};
    size_t next_slot_ = 0;

    const wchar_t *comp_id_ = nullptr;
    const char *codec_label_ = "";
    pf_codec codec_ = PF_CODEC_HEVC;
    uint32_t reference_window_ = 1;
    uint32_t min_w_ = 16;
    uint32_t max_w_ = 8192;
    uint32_t min_h_ = 16;
    uint32_t max_h_ = 8192;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool stream_logged_ = false;
    uint32_t logged_w_ = 0;
    uint32_t logged_h_ = 0;
};

} // namespace

uint32_t probe_amf_decoder_codecs(ComPtr<ID3D11Device> device)
{
    if (device == nullptr || get_d3d11_device_vendor_id(device.Get()) != 0x1002) {
        return 0;
    }

    HMODULE dll = nullptr;
    amf::AMFFactory *factory = nullptr;
    bool dll_missing = false;
    bool unsupported = false;
    std::string error;
    if (!load_amf_dec_factory(dll, factory, dll_missing, unsupported, error)) {
        return 0;
    }

    uint32_t mask = 0;
    {
        amf::AMFContextPtr context;
        if (factory->CreateContext(&context) == AMF_OK && context != nullptr
            && context->InitDX11(device.Get()) == AMF_OK) {
            struct Entry {
                const wchar_t *id;
                uint32_t bit;
            };
            const Entry entries[] = {
                {AMFVideoDecoderUVD_H264_AVC, net::kCodecBitH264},
                {AMFVideoDecoderHW_H265_HEVC, net::kCodecBitHevc},
                {AMFVideoDecoderHW_AV1, net::kCodecBitAv1},
            };
            for (const Entry &e : entries) {
                amf::AMFComponentPtr comp;
                if (factory->CreateComponent(context, e.id, &comp) == AMF_OK && comp != nullptr) {
                    uint32_t min_w = 0, max_w = 0, min_h = 0, max_h = 0;
                    std::string why;
                    // 仅查驱动硬件能力（GetCaps），避免探测期对 3 个 codec 逐一 Init(1280x720) 分配大量解码表面。
                    if (check_decoder_hw_caps(comp, min_w, max_w, min_h, max_h, why)) {
                        mask |= e.bit;
                    }
                    comp->Terminate();
                }
            }
            context->Terminate();
        }
    }

    FreeLibrary(dll);
    return mask;
}

std::unique_ptr<VideoDecoder> create_amf_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                 uint32_t reference_window, bool &unsupported, std::string &error,
                                                 bool *out_dll_missing)
{
    bool dll_missing = false;
    auto decoder = std::make_unique<AmfDecoder>();
    if (!decoder->init(std::move(device), codec, reference_window, dll_missing, unsupported, error)) {
        if (out_dll_missing != nullptr) {
            *out_dll_missing = dll_missing;
        }
        return nullptr;
    }
    if (out_dll_missing != nullptr) {
        *out_dll_missing = false;
    }
    return decoder;
}

} // namespace pf::win
