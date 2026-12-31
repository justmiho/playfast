// 纯标准 C++20 视频码流精确可见宽高解析器（H.264 / HEVC Annex-B SPS & AV1 Sequence Header OBU）。
// 零平台依赖，供 Android AMediaCodec 精确初始化与输出尺寸校验及桌面单元测试共用。
#pragma once

#include "playfast/core.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pf {

namespace bitstream_detail {

struct BitReader {
    const uint8_t *data = nullptr;
    size_t size = 0;
    size_t bit_pos = 0;

    bool has(size_t bits) const { return bit_pos + bits <= size * 8u; }

    bool read_bit(uint32_t &out)
    {
        if (bit_pos >= size * 8u) {
            return false;
        }
        out = (data[bit_pos >> 3] >> (7u - (bit_pos & 7u))) & 1u;
        ++bit_pos;
        return true;
    }

    bool read_bits(uint32_t count, uint32_t &out)
    {
        if (count > 32u || !has(count)) {
            return false;
        }
        uint32_t v = 0;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t b = 0;
            if (!read_bit(b)) {
                return false;
            }
            v = (v << 1) | b;
        }
        out = v;
        return true;
    }

    bool skip_bits(size_t count)
    {
        if (!has(count)) {
            return false;
        }
        bit_pos += count;
        return true;
    }

    bool read_ue(uint32_t &out)
    {
        uint32_t zeros = 0;
        uint32_t b = 0;
        while (true) {
            if (!read_bit(b)) {
                return false;
            }
            if (b != 0) {
                break;
            }
            if (++zeros > 31u) {
                return false;
            }
        }
        if (zeros == 0) {
            out = 0;
            return true;
        }
        uint32_t suffix = 0;
        if (!read_bits(zeros, suffix)) {
            return false;
        }
        out = ((1u << zeros) - 1u) + suffix;
        return true;
    }

    bool read_se(int32_t &out)
    {
        uint32_t ue = 0;
        if (!read_ue(ue)) {
            return false;
        }
        const int32_t mag = static_cast<int32_t>((ue + 1u) >> 1);
        out = (ue & 1u) != 0 ? mag : -mag;
        return true;
    }

    bool read_uvlc(uint32_t &out)
    {
        uint32_t zeros = 0;
        uint32_t b = 0;
        while (true) {
            if (!read_bit(b)) {
                return false;
            }
            if (b != 0) {
                break;
            }
            if (++zeros > 31u) {
                out = 0xFFFFFFFFu;
                return true;
            }
        }
        if (zeros == 0) {
            out = 0;
            return true;
        }
        uint32_t value = 0;
        if (!read_bits(zeros, value)) {
            return false;
        }
        out = value + (1u << zeros) - 1u;
        return true;
    }
};

inline std::vector<uint8_t> unescape_rbsp(const uint8_t *data, size_t size)
{
    std::vector<uint8_t> out;
    out.reserve(size);
    int zeros = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t b = data[i];
        if (zeros >= 2 && b == 0x03u) {
            zeros = 0;
            continue;
        }
        out.push_back(b);
        zeros = (b == 0x00u) ? (zeros + 1) : 0;
    }
    return out;
}

inline void skip_h264_scaling_list(BitReader &br, int size)
{
    int last_scale = 8;
    int next_scale = 8;
    for (int j = 0; j < size; ++j) {
        if (next_scale != 0) {
            int32_t delta = 0;
            if (!br.read_se(delta)) {
                return;
            }
            next_scale = (last_scale + delta + 256) % 256;
        }
        last_scale = (next_scale == 0) ? last_scale : next_scale;
    }
}

inline bool parse_h264_sps_rbsp(const std::vector<uint8_t> &rbsp, uint32_t &out_w, uint32_t &out_h)
{
    if (rbsp.size() < 4) {
        return false;
    }
    BitReader br{rbsp.data(), rbsp.size(), 0};
    uint32_t profile_idc = 0;
    uint32_t tmp = 0;
    if (!br.read_bits(8, profile_idc) || !br.read_bits(8, tmp) || !br.read_bits(8, tmp)) {
        return false;
    }
    uint32_t sps_id = 0;
    if (!br.read_ue(sps_id)) {
        return false;
    }

    uint32_t chroma_format_idc = 1;
    uint32_t separate_colour_plane_flag = 0;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || profile_idc == 244 || profile_idc == 44
        || profile_idc == 83 || profile_idc == 86 || profile_idc == 118 || profile_idc == 128 || profile_idc == 138
        || profile_idc == 139 || profile_idc == 134 || profile_idc == 135) {
        if (!br.read_ue(chroma_format_idc)) {
            return false;
        }
        if (chroma_format_idc == 3 && !br.read_bit(separate_colour_plane_flag)) {
            return false;
        }
        uint32_t bit_depth_luma = 0;
        uint32_t bit_depth_chroma = 0;
        uint32_t qpprime = 0;
        uint32_t scaling_present = 0;
        if (!br.read_ue(bit_depth_luma) || !br.read_ue(bit_depth_chroma) || !br.read_bit(qpprime)
            || !br.read_bit(scaling_present)) {
            return false;
        }
        if (scaling_present != 0) {
            const int count = (chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < count; ++i) {
                uint32_t list_present = 0;
                if (!br.read_bit(list_present)) {
                    return false;
                }
                if (list_present != 0) {
                    skip_h264_scaling_list(br, i < 6 ? 16 : 64);
                }
            }
        }
    }

    uint32_t log2_max_frame_num = 0;
    uint32_t pic_order_cnt_type = 0;
    if (!br.read_ue(log2_max_frame_num) || !br.read_ue(pic_order_cnt_type)) {
        return false;
    }
    if (pic_order_cnt_type == 0) {
        uint32_t log2_max_poc = 0;
        if (!br.read_ue(log2_max_poc)) {
            return false;
        }
    } else if (pic_order_cnt_type == 1) {
        uint32_t delta_always_zero = 0;
        int32_t se_tmp = 0;
        uint32_t num_ref_frames_in_cycle = 0;
        if (!br.read_bit(delta_always_zero) || !br.read_se(se_tmp) || !br.read_se(se_tmp)
            || !br.read_ue(num_ref_frames_in_cycle)) {
            return false;
        }
        for (uint32_t i = 0; i < num_ref_frames_in_cycle; ++i) {
            if (!br.read_se(se_tmp)) {
                return false;
            }
        }
    }

    uint32_t max_num_ref_frames = 0;
    uint32_t gaps_allowed = 0;
    uint32_t pic_width_in_mbs_minus1 = 0;
    uint32_t pic_height_in_map_units_minus1 = 0;
    uint32_t frame_mbs_only_flag = 0;
    if (!br.read_ue(max_num_ref_frames) || !br.read_bit(gaps_allowed) || !br.read_ue(pic_width_in_mbs_minus1)
        || !br.read_ue(pic_height_in_map_units_minus1) || !br.read_bit(frame_mbs_only_flag)) {
        return false;
    }
    if (frame_mbs_only_flag == 0 && !br.read_bit(tmp)) {
        return false;
    }
    uint32_t direct_8x8 = 0;
    uint32_t frame_cropping_flag = 0;
    if (!br.read_bit(direct_8x8) || !br.read_bit(frame_cropping_flag)) {
        return false;
    }

    uint32_t crop_left = 0;
    uint32_t crop_right = 0;
    uint32_t crop_top = 0;
    uint32_t crop_bottom = 0;
    if (frame_cropping_flag != 0) {
        if (!br.read_ue(crop_left) || !br.read_ue(crop_right) || !br.read_ue(crop_top) || !br.read_ue(crop_bottom)) {
            return false;
        }
    }

    uint32_t sub_w = 1;
    uint32_t sub_h = 1;
    if (separate_colour_plane_flag == 0) {
        if (chroma_format_idc == 1) {
            sub_w = 2;
            sub_h = 2;
        } else if (chroma_format_idc == 2) {
            sub_w = 2;
            sub_h = 1;
        }
    }
    const uint32_t crop_unit_x = sub_w;
    const uint32_t crop_unit_y = sub_h * (2u - frame_mbs_only_flag);
    const uint32_t coded_w = (pic_width_in_mbs_minus1 + 1u) * 16u;
    const uint32_t coded_h = (2u - frame_mbs_only_flag) * (pic_height_in_map_units_minus1 + 1u) * 16u;
    const uint32_t trim_w = (crop_left + crop_right) * crop_unit_x;
    const uint32_t trim_h = (crop_top + crop_bottom) * crop_unit_y;
    if (trim_w >= coded_w || trim_h >= coded_h) {
        return false;
    }
    out_w = coded_w - trim_w;
    out_h = coded_h - trim_h;
    return out_w > 0 && out_h > 0;
}

inline bool parse_hevc_sps_rbsp(const std::vector<uint8_t> &rbsp, uint32_t &out_w, uint32_t &out_h)
{
    if (rbsp.size() < 16) {
        return false;
    }
    BitReader br{rbsp.data(), rbsp.size(), 0};
    uint32_t vps_id = 0;
    uint32_t max_sub_layers_minus1 = 0;
    uint32_t temporal_nesting = 0;
    if (!br.read_bits(4, vps_id) || !br.read_bits(3, max_sub_layers_minus1) || !br.read_bit(temporal_nesting)) {
        return false;
    }

    // profile_tier_level(1, max_sub_layers_minus1): 固定 12 字节通用头。
    if (!br.skip_bits(96)) {
        return false;
    }
    if (max_sub_layers_minus1 > 0) {
        uint8_t sub_profile_present[8]{};
        uint8_t sub_level_present[8]{};
        for (uint32_t i = 0; i < max_sub_layers_minus1 && i < 8u; ++i) {
            uint32_t sp = 0;
            uint32_t sl = 0;
            if (!br.read_bit(sp) || !br.read_bit(sl)) {
                return false;
            }
            sub_profile_present[i] = static_cast<uint8_t>(sp);
            sub_level_present[i] = static_cast<uint8_t>(sl);
        }
        for (uint32_t i = max_sub_layers_minus1; i < 8u; ++i) {
            if (!br.skip_bits(2)) {
                return false;
            }
        }
        for (uint32_t i = 0; i < max_sub_layers_minus1 && i < 8u; ++i) {
            if (sub_profile_present[i] != 0 && !br.skip_bits(88)) {
                return false;
            }
            if (sub_level_present[i] != 0 && !br.skip_bits(8)) {
                return false;
            }
        }
    }

    uint32_t sps_id = 0;
    uint32_t chroma_format_idc = 0;
    if (!br.read_ue(sps_id) || !br.read_ue(chroma_format_idc)) {
        return false;
    }
    if (chroma_format_idc == 3 && !br.skip_bits(1)) {
        return false;
    }

    uint32_t pic_w = 0;
    uint32_t pic_h = 0;
    uint32_t conf_window_flag = 0;
    if (!br.read_ue(pic_w) || !br.read_ue(pic_h) || !br.read_bit(conf_window_flag)) {
        return false;
    }
    uint32_t win_left = 0;
    uint32_t win_right = 0;
    uint32_t win_top = 0;
    uint32_t win_bottom = 0;
    if (conf_window_flag != 0) {
        if (!br.read_ue(win_left) || !br.read_ue(win_right) || !br.read_ue(win_top) || !br.read_ue(win_bottom)) {
            return false;
        }
    }

    uint32_t sub_w = (chroma_format_idc == 1 || chroma_format_idc == 2) ? 2u : 1u;
    uint32_t sub_h = (chroma_format_idc == 1) ? 2u : 1u;
    const uint32_t trim_w = (win_left + win_right) * sub_w;
    const uint32_t trim_h = (win_top + win_bottom) * sub_h;
    if (trim_w >= pic_w || trim_h >= pic_h) {
        return false;
    }
    out_w = pic_w - trim_w;
    out_h = pic_h - trim_h;
    return out_w > 0 && out_h > 0;
}

inline bool read_leb128_obu(const uint8_t *data, size_t size, size_t &pos, uint64_t &out)
{
    out = 0;
    for (int i = 0; i < 8; ++i) {
        if (pos >= size) {
            return false;
        }
        const uint8_t byte = data[pos++];
        out |= static_cast<uint64_t>(byte & 0x7Fu) << (i * 7);
        if ((byte & 0x80u) == 0) {
            return true;
        }
    }
    return false;
}

inline bool parse_av1_seq_header_payload(const uint8_t *payload, size_t size, uint32_t &out_w, uint32_t &out_h)
{
    if (payload == nullptr || size < 4) {
        return false;
    }
    BitReader br{payload, size, 0};
    uint32_t seq_profile = 0;
    uint32_t still_picture = 0;
    uint32_t reduced_still = 0;
    if (!br.read_bits(3, seq_profile) || !br.read_bit(still_picture) || !br.read_bit(reduced_still)) {
        return false;
    }
    if (reduced_still != 0) {
        if (!br.skip_bits(5)) {
            return false;
        }
    } else {
        uint32_t timing_info_present = 0;
        if (!br.read_bit(timing_info_present)) {
            return false;
        }
        uint32_t decoder_model_present = 0;
        uint32_t buffer_delay_len_minus_1 = 0;
        if (timing_info_present != 0) {
            // num_units_in_display_tick (32) + time_scale (32)
            if (!br.skip_bits(64)) {
                return false;
            }
            uint32_t equal_picture_interval = 0;
            if (!br.read_bit(equal_picture_interval)) {
                return false;
            }
            if (equal_picture_interval != 0) {
                uint32_t ignored = 0;
                if (!br.read_uvlc(ignored)) {
                    return false;
                }
            }
            if (!br.read_bit(decoder_model_present)) {
                return false;
            }
            if (decoder_model_present != 0) {
                if (!br.read_bits(5, buffer_delay_len_minus_1)) {
                    return false;
                }
                // num_units_in_decoding_tick (32) + frame_presentation (5) + frame_output (5)
                if (!br.skip_bits(42)) {
                    return false;
                }
            }
        }
        uint32_t initial_display_delay_present = 0;
        uint32_t operating_points_cnt_minus_1 = 0;
        if (!br.read_bit(initial_display_delay_present) || !br.read_bits(5, operating_points_cnt_minus_1)) {
            return false;
        }
        for (uint32_t i = 0; i <= operating_points_cnt_minus_1; ++i) {
            // operating_point_idc (12) + seq_level_idx (5)
            uint32_t idc = 0;
            uint32_t level_idx = 0;
            if (!br.read_bits(12, idc) || !br.read_bits(5, level_idx)) {
                return false;
            }
            if (level_idx > 7u && !br.skip_bits(1)) {
                return false;
            }
            if (decoder_model_present != 0) {
                uint32_t dm_present_for_op = 0;
                if (!br.read_bit(dm_present_for_op)) {
                    return false;
                }
                if (dm_present_for_op != 0) {
                    const size_t n = buffer_delay_len_minus_1 + 1u;
                    if (!br.skip_bits(n + n + 1u)) {
                        return false;
                    }
                }
            }
            if (initial_display_delay_present != 0) {
                uint32_t delay_present = 0;
                if (!br.read_bit(delay_present)) {
                    return false;
                }
                if (delay_present != 0 && !br.skip_bits(4)) {
                    return false;
                }
            }
        }
    }

    uint32_t width_bits_minus_1 = 0;
    uint32_t height_bits_minus_1 = 0;
    if (!br.read_bits(4, width_bits_minus_1) || !br.read_bits(4, height_bits_minus_1)) {
        return false;
    }
    uint32_t max_w_minus_1 = 0;
    uint32_t max_h_minus_1 = 0;
    if (!br.read_bits(width_bits_minus_1 + 1u, max_w_minus_1)
        || !br.read_bits(height_bits_minus_1 + 1u, max_h_minus_1)) {
        return false;
    }
    out_w = max_w_minus_1 + 1u;
    out_h = max_h_minus_1 + 1u;
    return out_w > 0 && out_h > 0;
}

} // namespace bitstream_detail

inline bool parse_bitstream_dimensions(pf_codec codec, const uint8_t *data, size_t size, uint32_t &out_width,
                                       uint32_t &out_height)
{
    if (data == nullptr || size < 4) {
        return false;
    }
    if (codec == PF_CODEC_AV1) {
        size_t pos = 0;
        while (pos < size) {
            const uint8_t hdr = data[pos++];
            if ((hdr & 0x80u) != 0) {
                return false;
            }
            const uint8_t obu_type = (hdr >> 3) & 0x0Fu;
            const bool has_ext = (hdr & 0x04u) != 0;
            const bool has_size = (hdr & 0x02u) != 0;
            if (has_ext) {
                if (pos >= size) {
                    return false;
                }
                ++pos;
            }
            if (!has_size) {
                if (obu_type == 1u) {
                    return bitstream_detail::parse_av1_seq_header_payload(data + pos, size - pos, out_width,
                                                                          out_height);
                }
                return false;
            }
            uint64_t payload_len = 0;
            if (!bitstream_detail::read_leb128_obu(data, size, pos, payload_len) || payload_len > size - pos) {
                return false;
            }
            if (obu_type == 1u) {
                return bitstream_detail::parse_av1_seq_header_payload(data + pos, static_cast<size_t>(payload_len),
                                                                      out_width, out_height);
            }
            pos += static_cast<size_t>(payload_len);
        }
        return false;
    }

    // Annex-B 扫描（H.264 SPS=7, HEVC SPS=33）
    size_t i = 0;
    size_t nal_payload = 0;
    bool in_nal = false;
    auto try_parse_nal = [&](size_t start, size_t end) -> bool {
        if (end <= start) {
            return false;
        }
        if (codec == PF_CODEC_H264 && (data[start] & 0x1Fu) == 7u && end - start > 1u) {
            const auto rbsp = bitstream_detail::unescape_rbsp(data + start + 1u, end - start - 1u);
            return bitstream_detail::parse_h264_sps_rbsp(rbsp, out_width, out_height);
        }
        if (codec == PF_CODEC_HEVC && ((data[start] >> 1) & 0x3Fu) == 33u && end - start > 2u) {
            const auto rbsp = bitstream_detail::unescape_rbsp(data + start + 2u, end - start - 2u);
            return bitstream_detail::parse_hevc_sps_rbsp(rbsp, out_width, out_height);
        }
        return false;
    };

    while (i + 3 <= size) {
        size_t sc_len = 0;
        if (data[i] == 0 && data[i + 1] == 0) {
            if (data[i + 2] == 1) {
                sc_len = 3;
            } else if (i + 4 <= size && data[i + 2] == 0 && data[i + 3] == 1) {
                sc_len = 4;
            }
        }
        if (sc_len == 0) {
            ++i;
            continue;
        }
        if (in_nal && try_parse_nal(nal_payload, i)) {
            return true;
        }
        nal_payload = i + sc_len;
        in_nal = true;
        i += sc_len;
    }
    if (in_nal && try_parse_nal(nal_payload, size)) {
        return true;
    }
    return false;
}

} // namespace pf
