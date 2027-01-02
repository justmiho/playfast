#pragma once

// playfast 单文件安装器自解压归档格式（追加在安装器 PE 可执行文件末尾）。
//
// 文件物理布局：
//   [0 .. payload_offset)                          : 原始安装器可执行文件 (playfast_installer.exe)
//   [payload_offset .. index_offset)               : 固实分块压缩数据区 (Chunk 0 .. Chunk N-1)
//   [index_offset .. index_offset + index_stored)  : 归档索引表（可选压缩）
//   [EOF - sizeof(ArchiveTrailer) .. EOF)          : 固定 56 字节尾部定位块 ArchiveTrailer

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace pf::inst {

inline constexpr uint32_t kArchiveFormatVersion = 1u;
inline constexpr uint32_t kSolidChunkSize = 4u * 1024u * 1024u; // 4 MiB 固实块

enum class ChunkAlgo : uint8_t {
    None = 0,
    Lzms = 1,
    XpressHuff = 2,
};

inline constexpr uint32_t kTrailerFlagIndexLzms = 1u << 0;

#pragma pack(push, 1)
struct ArchiveTrailer {
    uint8_t magic[8];           // 'P','F','S','E','T','U','P','1'
    uint32_t version;           // kArchiveFormatVersion
    uint32_t flags;             // bit 0: index 是否采用 LZMS 压缩
    uint64_t payload_offset;    // 归档数据起始偏移（即纯净安装器 exe 大小）
    uint64_t index_offset;      // 索引块在文件中的绝对偏移
    uint64_t index_raw_size;    // 索引解压后字节数
    uint64_t index_stored_size; // 索引在文件中存储字节数
    uint32_t index_crc32;       // 索引解压后数据的 CRC32
    uint32_t trailer_crc32;     // 前 52 字节的 CRC32
};
#pragma pack(pop)

static_assert(sizeof(ArchiveTrailer) == 56, "ArchiveTrailer must be 56 bytes");

inline void fill_trailer_magic(uint8_t (&out)[8]) noexcept
{
    out[0] = 'P';
    out[1] = 'F';
    out[2] = 'S';
    out[3] = 'E';
    out[4] = 'T';
    out[5] = 'U';
    out[6] = 'P';
    out[7] = '1';
}

inline bool has_trailer_magic(const uint8_t (&in)[8]) noexcept
{
    uint8_t expected[8]{};
    fill_trailer_magic(expected);
    return std::memcmp(in, expected, sizeof(expected)) == 0;
}

// 标准 IEEE 802.3 CRC-32（无外部依赖）
inline const std::array<uint32_t, 256> &crc32_table() noexcept
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
            }
            t[i] = c;
        }
        return t;
    }();
    return table;
}

inline uint32_t crc32_update(uint32_t crc, const void *data, size_t len) noexcept
{
    const auto &table = crc32_table();
    const auto *bytes = static_cast<const uint8_t *>(data);
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; ++i) {
        c = table[(c ^ bytes[i]) & 0xFFu] ^ (c >> 8u);
    }
    return ~c;
}

inline uint32_t crc32_compute(const void *data, size_t len) noexcept
{
    return crc32_update(0u, data, len);
}

struct ChunkEntry {
    uint64_t file_offset = 0;
    uint32_t raw_size = 0;
    uint32_t stored_size = 0;
    uint32_t raw_crc32 = 0;
    ChunkAlgo algo = ChunkAlgo::None;
};

struct FileEntry {
    std::string rel_path; // UTF-8，统一使用 '/' 分隔
    uint64_t stream_offset = 0;
    uint64_t file_size = 0;
    uint32_t file_crc32 = 0;
};

struct ArchiveIndex {
    uint64_t total_uncompressed_bytes = 0;
    std::vector<ChunkEntry> chunks;
    std::vector<FileEntry> files;
};

namespace detail {

inline void append_u8(std::vector<uint8_t> &buf, uint8_t v)
{
    buf.push_back(v);
}

inline void append_u16(std::vector<uint8_t> &buf, uint16_t v)
{
    const uint8_t b[2] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8u) & 0xFFu),
    };
    buf.insert(buf.end(), b, b + 2);
}

inline void append_u32(std::vector<uint8_t> &buf, uint32_t v)
{
    const uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8u) & 0xFFu),
        static_cast<uint8_t>((v >> 16u) & 0xFFu),
        static_cast<uint8_t>((v >> 24u) & 0xFFu),
    };
    buf.insert(buf.end(), b, b + 4);
}

inline void append_u64(std::vector<uint8_t> &buf, uint64_t v)
{
    for (unsigned shift = 0; shift < 64; shift += 8) {
        buf.push_back(static_cast<uint8_t>((v >> shift) & 0xFFu));
    }
}

inline bool read_u8(const uint8_t *data, size_t size, size_t &pos, uint8_t &out) noexcept
{
    if (pos + 1 > size) {
        return false;
    }
    out = data[pos];
    pos += 1;
    return true;
}

inline bool read_u16(const uint8_t *data, size_t size, size_t &pos, uint16_t &out) noexcept
{
    if (pos + 2 > size) {
        return false;
    }
    out = static_cast<uint16_t>(data[pos]) | static_cast<uint16_t>(static_cast<uint16_t>(data[pos + 1]) << 8u);
    pos += 2;
    return true;
}

inline bool read_u32(const uint8_t *data, size_t size, size_t &pos, uint32_t &out) noexcept
{
    if (pos + 4 > size) {
        return false;
    }
    out = static_cast<uint32_t>(data[pos])
        | (static_cast<uint32_t>(data[pos + 1]) << 8u)
        | (static_cast<uint32_t>(data[pos + 2]) << 16u)
        | (static_cast<uint32_t>(data[pos + 3]) << 24u);
    pos += 4;
    return true;
}

inline bool read_u64(const uint8_t *data, size_t size, size_t &pos, uint64_t &out) noexcept
{
    if (pos + 8 > size) {
        return false;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(data[pos + i]) << (i * 8u);
    }
    out = v;
    pos += 8;
    return true;
}

} // namespace detail

// 校验归档内相对路径安全性，拒绝绝对路径、盘符、反斜杠与 ".." 目录穿越。
inline bool is_safe_relative_path(std::string_view rel_path) noexcept
{
    if (rel_path.empty() || rel_path.size() > 4096) {
        return false;
    }
    if (rel_path.front() == '/' || rel_path.back() == '/') {
        return false;
    }
    for (char ch : rel_path) {
        if (ch == '\0' || ch == '\\' || ch == ':') {
            return false;
        }
    }
    size_t seg_start = 0;
    while (seg_start < rel_path.size()) {
        size_t slash = rel_path.find('/', seg_start);
        if (slash == std::string_view::npos) {
            slash = rel_path.size();
        }
        const std::string_view seg = rel_path.substr(seg_start, slash - seg_start);
        if (seg.empty() || seg == "." || seg == "..") {
            return false;
        }
        seg_start = slash + 1;
    }
    return true;
}

inline std::vector<uint8_t> serialize_archive_index(const ArchiveIndex &index)
{
    std::vector<uint8_t> out;
    out.reserve(32 + index.chunks.size() * 24 + index.files.size() * 64);

    detail::append_u64(out, index.total_uncompressed_bytes);
    detail::append_u32(out, static_cast<uint32_t>(index.chunks.size()));
    detail::append_u32(out, static_cast<uint32_t>(index.files.size()));

    for (const ChunkEntry &c : index.chunks) {
        detail::append_u64(out, c.file_offset);
        detail::append_u32(out, c.raw_size);
        detail::append_u32(out, c.stored_size);
        detail::append_u32(out, c.raw_crc32);
        detail::append_u8(out, static_cast<uint8_t>(c.algo));
        detail::append_u8(out, 0);
        detail::append_u16(out, 0);
    }

    for (const FileEntry &f : index.files) {
        detail::append_u64(out, f.stream_offset);
        detail::append_u64(out, f.file_size);
        detail::append_u32(out, f.file_crc32);
        detail::append_u16(out, static_cast<uint16_t>(f.rel_path.size()));
        out.insert(out.end(), f.rel_path.begin(), f.rel_path.end());
    }

    return out;
}

inline bool deserialize_archive_index(const uint8_t *data, size_t size, ArchiveIndex &out)
{
    out = {};
    size_t pos = 0;
    uint32_t chunk_count = 0;
    uint32_t file_count = 0;

    if (!detail::read_u64(data, size, pos, out.total_uncompressed_bytes)
        || !detail::read_u32(data, size, pos, chunk_count)
        || !detail::read_u32(data, size, pos, file_count)) {
        return false;
    }

    if (chunk_count > 262144u || file_count > 1048576u) {
        return false;
    }

    out.chunks.resize(chunk_count);
    uint64_t chunk_sum = 0;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        ChunkEntry &c = out.chunks[i];
        uint8_t algo = 0;
        uint8_t pad0 = 0;
        uint16_t pad1 = 0;
        if (!detail::read_u64(data, size, pos, c.file_offset)
            || !detail::read_u32(data, size, pos, c.raw_size)
            || !detail::read_u32(data, size, pos, c.stored_size)
            || !detail::read_u32(data, size, pos, c.raw_crc32)
            || !detail::read_u8(data, size, pos, algo)
            || !detail::read_u8(data, size, pos, pad0)
            || !detail::read_u16(data, size, pos, pad1)) {
            return false;
        }
        if (algo > static_cast<uint8_t>(ChunkAlgo::XpressHuff) || c.raw_size == 0 || c.raw_size > 64u * 1024u * 1024u) {
            return false;
        }
        c.algo = static_cast<ChunkAlgo>(algo);
        chunk_sum += c.raw_size;
    }

    if (chunk_sum != out.total_uncompressed_bytes) {
        return false;
    }

    out.files.resize(file_count);
    uint64_t expected_stream_pos = 0;
    for (uint32_t i = 0; i < file_count; ++i) {
        FileEntry &f = out.files[i];
        uint16_t path_len = 0;
        if (!detail::read_u64(data, size, pos, f.stream_offset)
            || !detail::read_u64(data, size, pos, f.file_size)
            || !detail::read_u32(data, size, pos, f.file_crc32)
            || !detail::read_u16(data, size, pos, path_len)) {
            return false;
        }
        if (pos + path_len > size) {
            return false;
        }
        f.rel_path.assign(reinterpret_cast<const char *>(data + pos), path_len);
        pos += path_len;

        if (!is_safe_relative_path(f.rel_path)) {
            return false;
        }
        if (f.stream_offset != expected_stream_pos) {
            return false;
        }
        if (f.file_size > out.total_uncompressed_bytes - expected_stream_pos) {
            return false;
        }
        expected_stream_pos += f.file_size;
    }

    return pos == size && expected_stream_pos == out.total_uncompressed_bytes;
}

} // namespace pf::inst
