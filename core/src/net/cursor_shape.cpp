#include "cursor_shape.h"

#include "control_protocol.h"

#include <algorithm>
#include <cstring>

namespace pf::net {

namespace {

// 给所有标记为反色（XOR）的像素四周的纯透明像素补 1px 白色描边，
// 让单色 I-beam、十字准星在纯黑与纯白背景上都清晰可见，且不覆盖原本不透明的像素。
void apply_xor_outline(uint32_t width, uint32_t height, const std::vector<uint8_t> &xor_mask,
                       std::vector<uint8_t> &rgba)
{
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t idx = static_cast<size_t>(y) * width + x;
            if (xor_mask[idx] == 0) {
                continue;
            }
            for (int d = 0; d < 8; ++d) {
                const int nx = static_cast<int>(x) + kDx[d];
                const int ny = static_cast<int>(y) + kDy[d];
                if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) || ny >= static_cast<int>(height)) {
                    continue;
                }
                const size_t nidx = static_cast<size_t>(ny) * width + static_cast<size_t>(nx);
                if (xor_mask[nidx] != 0) {
                    continue;
                }
                uint8_t *dst = rgba.data() + nidx * 4;
                if (dst[3] == 0) {
                    dst[0] = 255;
                    dst[1] = 255;
                    dst[2] = 255;
                    dst[3] = 255;
                }
            }
        }
    }
}

uint32_t clamp_hotspot(uint32_t hot, uint32_t limit)
{
    if (limit == 0) {
        return 0;
    }
    return hot < limit ? hot : (limit - 1);
}

bool pixels_equal(const uint8_t *a, const uint8_t *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

} // namespace

bool is_cursor_fully_transparent(const NormalizedCursor &cursor)
{
    if (!cursor.has_shape || cursor.width == 0 || cursor.height == 0
        || cursor.rgba.size() != static_cast<size_t>(cursor.width) * cursor.height * 4) {
        return false;
    }
    for (size_t i = 3; i < cursor.rgba.size(); i += 4) {
        if (cursor.rgba[i] != 0) {
            return false;
        }
    }
    return true;
}

uint64_t compute_cursor_hash(uint32_t width, uint32_t height, uint32_t hotspot_x, uint32_t hotspot_y,
                             const uint8_t *rgba, size_t rgba_size)
{
    uint64_t h = 14695981039346656037ull;
    const auto mix_byte = [&h](uint8_t b) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ull;
    };
    const auto mix_u32 = [&mix_byte](uint32_t v) {
        mix_byte(static_cast<uint8_t>(v & 0xFFu));
        mix_byte(static_cast<uint8_t>((v >> 8) & 0xFFu));
        mix_byte(static_cast<uint8_t>((v >> 16) & 0xFFu));
        mix_byte(static_cast<uint8_t>((v >> 24) & 0xFFu));
    };

    mix_u32(width);
    mix_u32(height);
    mix_u32(hotspot_x);
    mix_u32(hotspot_y);
    if (rgba != nullptr) {
        for (size_t i = 0; i < rgba_size; ++i) {
            mix_byte(rgba[i]);
        }
    }
    return h != 0 ? h : 1ull;
}

bool normalize_color_cursor(uint32_t width, uint32_t height, uint32_t pitch, uint32_t hotspot_x, uint32_t hotspot_y,
                            const uint8_t *src, size_t src_size, NormalizedCursor &out)
{
    if (src == nullptr || width == 0 || height == 0 || width > kMaxCursorDimension || height > kMaxCursorDimension) {
        return false;
    }
    const size_t min_row = static_cast<size_t>(width) * 4;
    if (pitch < min_row || static_cast<size_t>(pitch) * (height - 1) + min_row > src_size) {
        return false;
    }

    out.visible = true;
    out.has_shape = true;
    out.width = width;
    out.height = height;
    out.hotspot_x = clamp_hotspot(hotspot_x, width);
    out.hotspot_y = clamp_hotspot(hotspot_y, height);
    out.rgba.resize(static_cast<size_t>(width) * height * 4);

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row_in = src + static_cast<size_t>(y) * pitch;
        uint8_t *row_out = out.rgba.data() + static_cast<size_t>(y) * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = row_in + static_cast<size_t>(x) * 4;
            uint8_t *q = row_out + static_cast<size_t>(x) * 4;
            // BGRA -> RGBA
            q[0] = p[2];
            q[1] = p[1];
            q[2] = p[0];
            q[3] = p[3];
        }
    }

    out.shape_hash =
        compute_cursor_hash(out.width, out.height, out.hotspot_x, out.hotspot_y, out.rgba.data(), out.rgba.size());
    return true;
}

bool normalize_monochrome_cursor(uint32_t width, uint32_t raw_height, uint32_t pitch, uint32_t hotspot_x,
                                 uint32_t hotspot_y, const uint8_t *src, size_t src_size, NormalizedCursor &out)
{
    if (src == nullptr || width == 0 || raw_height < 2 || (raw_height & 1u) != 0) {
        return false;
    }
    const uint32_t height = raw_height / 2;
    if (width > kMaxCursorDimension || height > kMaxCursorDimension) {
        return false;
    }
    const size_t min_row = (static_cast<size_t>(width) + 7) / 8;
    if (pitch < min_row || static_cast<size_t>(pitch) * (raw_height - 1) + min_row > src_size) {
        return false;
    }

    out.visible = true;
    out.has_shape = true;
    out.width = width;
    out.height = height;
    out.hotspot_x = clamp_hotspot(hotspot_x, width);
    out.hotspot_y = clamp_hotspot(hotspot_y, height);
    out.rgba.assign(static_cast<size_t>(width) * height * 4, 0u);

    std::vector<uint8_t> xor_mask(static_cast<size_t>(width) * height, 0u);
    bool has_xor = false;

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *and_row = src + static_cast<size_t>(y) * pitch;
        const uint8_t *xor_row = src + static_cast<size_t>(y + height) * pitch;
        uint8_t *dst_row = out.rgba.data() + static_cast<size_t>(y) * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t bit = static_cast<uint8_t>(0x80u >> (x & 7u));
            const bool and_bit = (and_row[x >> 3] & bit) != 0;
            const bool xor_bit = (xor_row[x >> 3] & bit) != 0;
            uint8_t *q = dst_row + static_cast<size_t>(x) * 4;

            if (and_bit && !xor_bit) {
                // 透明
                q[0] = 0;
                q[1] = 0;
                q[2] = 0;
                q[3] = 0;
            } else if (!and_bit && !xor_bit) {
                // 黑色不透明
                q[0] = 0;
                q[1] = 0;
                q[2] = 0;
                q[3] = 255;
            } else if (!and_bit && xor_bit) {
                // 白色不透明
                q[0] = 255;
                q[1] = 255;
                q[2] = 255;
                q[3] = 255;
            } else {
                // AND=1, XOR=1：屏幕反色，绘制黑色核心并在后处理给透明邻域加白边
                q[0] = 0;
                q[1] = 0;
                q[2] = 0;
                q[3] = 255;
                xor_mask[static_cast<size_t>(y) * width + x] = 1u;
                has_xor = true;
            }
        }
    }

    if (has_xor) {
        apply_xor_outline(width, height, xor_mask, out.rgba);
    }

    out.shape_hash =
        compute_cursor_hash(out.width, out.height, out.hotspot_x, out.hotspot_y, out.rgba.data(), out.rgba.size());
    return true;
}

bool normalize_masked_color_cursor(uint32_t width, uint32_t height, uint32_t pitch, uint32_t hotspot_x,
                                   uint32_t hotspot_y, const uint8_t *src, size_t src_size, NormalizedCursor &out)
{
    if (src == nullptr || width == 0 || height == 0 || width > kMaxCursorDimension || height > kMaxCursorDimension) {
        return false;
    }
    const size_t min_row = static_cast<size_t>(width) * 4;
    if (pitch < min_row || static_cast<size_t>(pitch) * (height - 1) + min_row > src_size) {
        return false;
    }

    out.visible = true;
    out.has_shape = true;
    out.width = width;
    out.height = height;
    out.hotspot_x = clamp_hotspot(hotspot_x, width);
    out.hotspot_y = clamp_hotspot(hotspot_y, height);
    out.rgba.assign(static_cast<size_t>(width) * height * 4, 0u);

    std::vector<uint8_t> xor_mask(static_cast<size_t>(width) * height, 0u);
    bool has_xor = false;

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row_in = src + static_cast<size_t>(y) * pitch;
        uint8_t *row_out = out.rgba.data() + static_cast<size_t>(y) * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = row_in + static_cast<size_t>(x) * 4;
            uint8_t *q = row_out + static_cast<size_t>(x) * 4;
            const uint8_t b = p[0];
            const uint8_t g = p[1];
            const uint8_t r = p[2];
            const uint8_t mask = p[3];

            if (mask == 0) {
                q[0] = r;
                q[1] = g;
                q[2] = b;
                q[3] = 255;
            } else if (r == 0 && g == 0 && b == 0) {
                // XOR 0 = 保持背景（完全透明）
                q[0] = 0;
                q[1] = 0;
                q[2] = 0;
                q[3] = 0;
            } else {
                // 反色像素：高亮纯白反色绘制黑芯+白边，其余彩色反色保留原色+白边
                const bool pure_invert = (r == 255 && g == 255 && b == 255);
                q[0] = pure_invert ? 0u : r;
                q[1] = pure_invert ? 0u : g;
                q[2] = pure_invert ? 0u : b;
                q[3] = 255;
                xor_mask[static_cast<size_t>(y) * width + x] = 1u;
                has_xor = true;
            }
        }
    }

    if (has_xor) {
        apply_xor_outline(width, height, xor_mask, out.rgba);
    }

    out.shape_hash =
        compute_cursor_hash(out.width, out.height, out.hotspot_x, out.hotspot_y, out.rgba.data(), out.rgba.size());
    return true;
}

void rle_encode_rgba32(const uint8_t *rgba, size_t pixel_count, std::vector<uint8_t> &out)
{
    out.clear();
    if (rgba == nullptr || pixel_count == 0) {
        return;
    }
    out.reserve(pixel_count); // 典型光标压缩比远大于 4x

    size_t i = 0;
    while (i < pixel_count) {
        // 先检查是否形成至少 2 个相同像素的重复游程
        size_t run = 1;
        while (i + run < pixel_count && run < 128 && pixels_equal(rgba + i * 4, rgba + (i + run) * 4)) {
            ++run;
        }
        if (run >= 2) {
            out.push_back(static_cast<uint8_t>(0x80u | static_cast<uint8_t>(run - 1)));
            const uint8_t *px = rgba + i * 4;
            out.insert(out.end(), px, px + 4);
            i += run;
            continue;
        }

        // 否则收集连续的非重复字面像素，直到遇到 2 个以上重复或满 128 个
        const size_t lit_start = i;
        size_t lit = 1;
        while (lit_start + lit < pixel_count && lit < 128) {
            const size_t pos = lit_start + lit;
            if (pos + 1 < pixel_count && pixels_equal(rgba + pos * 4, rgba + (pos + 1) * 4)) {
                break;
            }
            ++lit;
        }
        out.push_back(static_cast<uint8_t>(lit - 1));
        out.insert(out.end(), rgba + lit_start * 4, rgba + (lit_start + lit) * 4);
        i = lit_start + lit;
    }
}

bool rle_decode_rgba32(const uint8_t *src, size_t src_len, size_t pixel_count, std::vector<uint8_t> &out)
{
    out.clear();
    if (pixel_count == 0 || pixel_count > static_cast<size_t>(kMaxCursorDimension) * kMaxCursorDimension) {
        return false;
    }
    if (src == nullptr && src_len != 0) {
        return false;
    }
    out.resize(pixel_count * 4);

    size_t pos = 0;
    size_t dst_px = 0;
    while (pos < src_len) {
        const uint8_t ctrl = src[pos++];
        const size_t count = static_cast<size_t>(ctrl & 0x7Fu) + 1;
        if (dst_px + count > pixel_count) {
            out.clear();
            return false;
        }
        if ((ctrl & 0x80u) != 0) {
            if (pos + 4 > src_len) {
                out.clear();
                return false;
            }
            const uint8_t *px = src + pos;
            pos += 4;
            for (size_t k = 0; k < count; ++k) {
                std::memcpy(out.data() + (dst_px + k) * 4, px, 4);
            }
        } else {
            const size_t bytes = count * 4;
            if (pos + bytes > src_len) {
                out.clear();
                return false;
            }
            std::memcpy(out.data() + dst_px * 4, src + pos, bytes);
            pos += bytes;
        }
        dst_px += count;
    }
    if (dst_px != pixel_count) {
        out.clear();
        return false;
    }
    return true;
}

void CursorTxTracker::reset()
{
    last_sent_valid_ = false;
    last_sent_visible_ = false;
    last_sent_relative_ = false;
    last_sent_hash_ = 0;
    lru_.clear();
}

bool CursorTxTracker::touch_cache(uint64_t hash)
{
    for (auto it = lru_.begin(); it != lru_.end(); ++it) {
        if (*it == hash) {
            if (it != lru_.begin()) {
                lru_.erase(it);
                lru_.push_front(hash);
            }
            return true;
        }
    }
    return false;
}

void CursorTxTracker::insert_cache(uint64_t hash)
{
    if (touch_cache(hash)) {
        return;
    }
    if (lru_.size() >= kCursorCacheCapacity) {
        lru_.pop_back();
    }
    lru_.push_front(hash);
}

bool CursorTxTracker::prepare(const NormalizedCursor &cursor, CursorShapeMsg &out_msg)
{
    out_msg = {};

    if (!cursor.visible) {
        if (last_sent_valid_ && !last_sent_visible_ && last_sent_relative_ == cursor.relative_mode) {
            return false;
        }
        out_msg.visible = false;
        out_msg.relative_mode = cursor.relative_mode;
        out_msg.has_image = false;
        out_msg.rle_compressed = false;
        out_msg.shape_hash = cursor.has_shape ? cursor.shape_hash : last_sent_hash_;
        last_sent_valid_ = true;
        last_sent_visible_ = false;
        last_sent_relative_ = cursor.relative_mode;
        return true;
    }

    if (!cursor.has_shape || cursor.width == 0 || cursor.height == 0
        || cursor.rgba.size() != static_cast<size_t>(cursor.width) * cursor.height * 4) {
        // 允许在尚未拿到 DXGI 形状位图时立即把可见性/退出相对模式同步给对端（例如游戏中途连入后按 Tab 恢复光标）。
        if (last_sent_valid_ && last_sent_visible_ && last_sent_relative_ == cursor.relative_mode
            && last_sent_hash_ == 0) {
            return false;
        }
        out_msg.visible = true;
        out_msg.relative_mode = cursor.relative_mode;
        out_msg.has_image = false;
        out_msg.rle_compressed = false;
        out_msg.shape_hash = 0;
        last_sent_valid_ = true;
        last_sent_visible_ = true;
        last_sent_relative_ = cursor.relative_mode;
        last_sent_hash_ = 0;
        return true;
    }

    const uint64_t hash = cursor.shape_hash != 0
        ? cursor.shape_hash
        : compute_cursor_hash(cursor.width, cursor.height, cursor.hotspot_x, cursor.hotspot_y, cursor.rgba.data(),
                              cursor.rgba.size());

    if (last_sent_valid_ && last_sent_visible_ && last_sent_relative_ == cursor.relative_mode
        && last_sent_hash_ == hash) {
        return false;
    }

    out_msg.visible = true;
    out_msg.relative_mode = cursor.relative_mode;
    out_msg.shape_hash = hash;

    if (touch_cache(hash)) {
        out_msg.has_image = false;
        out_msg.rle_compressed = false;
    } else {
        insert_cache(hash);
        out_msg.has_image = true;
        out_msg.width = static_cast<uint16_t>(cursor.width);
        out_msg.height = static_cast<uint16_t>(cursor.height);
        out_msg.hotspot_x = static_cast<uint16_t>(clamp_hotspot(cursor.hotspot_x, cursor.width));
        out_msg.hotspot_y = static_cast<uint16_t>(clamp_hotspot(cursor.hotspot_y, cursor.height));

        std::vector<uint8_t> compressed;
        rle_encode_rgba32(cursor.rgba.data(), static_cast<size_t>(cursor.width) * cursor.height, compressed);
        if (!compressed.empty() && compressed.size() < cursor.rgba.size()) {
            out_msg.rle_compressed = true;
            out_msg.pixel_data = std::move(compressed);
        } else {
            out_msg.rle_compressed = false;
            out_msg.pixel_data = cursor.rgba;
        }
    }

    last_sent_valid_ = true;
    last_sent_visible_ = true;
    last_sent_relative_ = cursor.relative_mode;
    last_sent_hash_ = hash;
    return true;
}

void CursorRxCache::reset()
{
    lru_.clear();
    current_ = {};
    has_current_ = false;
}

NormalizedCursor *CursorRxCache::find_and_promote(uint64_t hash)
{
    for (auto it = lru_.begin(); it != lru_.end(); ++it) {
        if (it->hash == hash) {
            if (it != lru_.begin()) {
                Entry e = std::move(*it);
                lru_.erase(it);
                lru_.push_front(std::move(e));
            }
            return &lru_.front().shape;
        }
    }
    return nullptr;
}

void CursorRxCache::insert_or_update(const NormalizedCursor &shape)
{
    if (NormalizedCursor *existing = find_and_promote(shape.shape_hash); existing != nullptr) {
        *existing = shape;
        return;
    }
    if (lru_.size() >= kCursorCacheCapacity) {
        lru_.pop_back();
    }
    Entry e;
    e.hash = shape.shape_hash;
    e.shape = shape;
    lru_.push_front(std::move(e));
}

bool CursorRxCache::apply(const CursorShapeMsg &msg, NormalizedCursor &out)
{
    if (!msg.visible) {
        if (has_current_) {
            current_.visible = false;
            current_.relative_mode = msg.relative_mode;
        } else {
            current_ = {};
            current_.visible = false;
            current_.relative_mode = msg.relative_mode;
        }
        has_current_ = true;
        out = current_;
        return true;
    }

    if (msg.has_image) {
        if (msg.width == 0 || msg.height == 0 || msg.width > kMaxCursorDimension || msg.height > kMaxCursorDimension) {
            return false;
        }
        const size_t pixel_count = static_cast<size_t>(msg.width) * msg.height;
        const size_t expected_bytes = pixel_count * 4;
        std::vector<uint8_t> rgba;
        if (msg.rle_compressed) {
            if (!rle_decode_rgba32(msg.pixel_data.data(), msg.pixel_data.size(), pixel_count, rgba)) {
                return false;
            }
        } else {
            if (msg.pixel_data.size() != expected_bytes) {
                return false;
            }
            rgba = msg.pixel_data;
        }

        NormalizedCursor decoded;
        decoded.visible = true;
        decoded.relative_mode = msg.relative_mode;
        decoded.has_shape = true;
        decoded.width = msg.width;
        decoded.height = msg.height;
        decoded.hotspot_x = clamp_hotspot(msg.hotspot_x, msg.width);
        decoded.hotspot_y = clamp_hotspot(msg.hotspot_y, msg.height);
        decoded.rgba = std::move(rgba);
        decoded.shape_hash = msg.shape_hash != 0
            ? msg.shape_hash
            : compute_cursor_hash(decoded.width, decoded.height, decoded.hotspot_x, decoded.hotspot_y,
                                  decoded.rgba.data(), decoded.rgba.size());

        insert_or_update(decoded);
        current_ = decoded;
        has_current_ = true;
        out = current_;
        return true;
    }

    // visible == true 且 has_image == false：优先从 16 槽 LRU 按 shape_hash 命中恢复；
    // 若 shape_hash == 0，有缓存形状则恢复该形状可见性，否则以系统默认可见光标退出隐藏/相对模式。
    if (msg.shape_hash != 0) {
        NormalizedCursor *cached = find_and_promote(msg.shape_hash);
        if (cached == nullptr) {
            return false;
        }
        current_ = *cached;
        current_.visible = true;
        current_.relative_mode = msg.relative_mode;
        has_current_ = true;
        out = current_;
        return true;
    }
    if (has_current_ && current_.has_shape) {
        current_.visible = true;
        current_.relative_mode = msg.relative_mode;
        out = current_;
        return true;
    }
    current_ = {};
    current_.visible = true;
    current_.has_shape = false;
    current_.relative_mode = msg.relative_mode;
    has_current_ = true;
    out = current_;
    return true;
}

} // namespace pf::net
