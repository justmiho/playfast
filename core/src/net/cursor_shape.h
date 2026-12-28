// 光标形状规范化、RGBA32 游程压缩（RLE）与双端同步 LRU 缓存。
// 平台无关，纯 C++ 实现，供采集端转码、QUIC 控制面传输与接收端解码复用。
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace pf::net {

constexpr uint32_t kMaxCursorDimension = 256;
constexpr size_t kCursorCacheCapacity = 16;

constexpr uint8_t kCursorFlagVisible = 0x01;
constexpr uint8_t kCursorFlagHasImage = 0x02;
constexpr uint8_t kCursorFlagRle = 0x04;
constexpr uint8_t kCursorFlagRelative = 0x08;

struct CursorShapeMsg;

struct NormalizedCursor {
    bool visible = true;
    bool relative_mode = false;
    bool has_shape = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t hotspot_x = 0;
    uint32_t hotspot_y = 0;
    uint64_t shape_hash = 0;
    std::vector<uint8_t> rgba; // width * height * 4，字节序 [R, G, B, A]（非预乘）
};

// 判断带有有效位图形状的光标是否全像素透明（alpha 全为 0）；部分 3D/FPS 游戏用空白透明光标隐藏指针。
bool is_cursor_fully_transparent(const NormalizedCursor &cursor);

// 基于形状尺寸、热点和 RGBA 像素计算 64 位 FNV-1a 哈希（保证非 0）。
uint64_t compute_cursor_hash(uint32_t width, uint32_t height, uint32_t hotspot_x, uint32_t hotspot_y,
                             const uint8_t *rgba, size_t rgba_size);

// DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR（32-bit BGRA）-> RGBA32。
bool normalize_color_cursor(uint32_t width, uint32_t height, uint32_t pitch, uint32_t hotspot_x, uint32_t hotspot_y,
                            const uint8_t *src, size_t src_size, NormalizedCursor &out);

// DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME（1bpp AND + XOR，raw_height 为实际高度的 2 倍）-> RGBA32。
// 反色（AND=1, XOR=1）像素映射为黑芯 + 1px 透明邻域白色描边，确保深浅背景均清晰可读。
bool normalize_monochrome_cursor(uint32_t width, uint32_t raw_height, uint32_t pitch, uint32_t hotspot_x,
                                 uint32_t hotspot_y, const uint8_t *src, size_t src_size, NormalizedCursor &out);

// DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR（32-bit BGR + Mask）-> RGBA32。
// Mask==0x00 为不透明 RGB；Mask!=0x00 且 RGB==0 为透明；Mask!=0x00 且 RGB!=0 为反色像素（加高对比度描边）。
bool normalize_masked_color_cursor(uint32_t width, uint32_t height, uint32_t pitch, uint32_t hotspot_x,
                                   uint32_t hotspot_y, const uint8_t *src, size_t src_size, NormalizedCursor &out);

// 极简无损 RGBA32 像素级游程编解码：
//   - 首字节 bit7 == 1：重复游程，count = (b & 0x7F) + 1（1..128），后跟 1 个 4 字节 RGBA 像素。
//   - 首字节 bit7 == 0：字面游程，count = b + 1（1..128），后跟 count 个 4 字节 RGBA 像素。
void rle_encode_rgba32(const uint8_t *rgba, size_t pixel_count, std::vector<uint8_t> &out);
bool rle_decode_rgba32(const uint8_t *src, size_t src_len, size_t pixel_count, std::vector<uint8_t> &out);

// 发送端跟踪器：去重相同光标状态，并用 16 槽 LRU 追踪当前会话中对端已缓存的 shape_hash，
// 命中缓存时只发不含像素的 15 字节控制帧，实现零带宽、瞬时切光标。
class CursorTxTracker {
public:
    void reset();

    // 若与上次发给当前对端的状态一致，返回 false（无需发送）；否则构造待发送消息返回 true。
    bool prepare(const NormalizedCursor &cursor, CursorShapeMsg &out_msg);

private:
    bool touch_cache(uint64_t hash);
    void insert_cache(uint64_t hash);

    bool last_sent_valid_ = false;
    bool last_sent_visible_ = false;
    bool last_sent_relative_ = false;
    uint64_t last_sent_hash_ = 0;
    std::deque<uint64_t> lru_; // front = MRU, back = LRU
};

// 接收端缓存：与发送端严格镜像的 16 槽 LRU（依赖 QUIC 控制流有序可靠投递）。
class CursorRxCache {
public:
    void reset();

    // 解码收到的光标控制消息并产出最新规范化光标。畸形或缓存缺失时返回 false。
    bool apply(const CursorShapeMsg &msg, NormalizedCursor &out);

private:
    struct Entry {
        uint64_t hash = 0;
        NormalizedCursor shape;
    };

    NormalizedCursor *find_and_promote(uint64_t hash);
    void insert_or_update(const NormalizedCursor &shape);

    std::deque<Entry> lru_; // front = MRU, back = LRU
    NormalizedCursor current_{};
    bool has_current_ = false;
};

} // namespace pf::net
