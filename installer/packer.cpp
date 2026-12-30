// playfast_packer：将已部署目录固实压缩并封装到 playfast_installer.exe 末尾，生成单文件安装包。
//
// 用法：
//   playfast_packer --stub <playfast_installer.exe> --input-dir <staged_dir> --output <playfast-setup.exe>

#include "archive_format.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <compressapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace pf::inst;

std::string wide_to_utf8(std::wstring_view wide)
{
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

struct InputFileItem {
    fs::path full_path;
    std::string rel_path_utf8;
    uint64_t size = 0;
    uint64_t stream_offset = 0;
};

struct CompressedChunkBuffer {
    uint32_t raw_size = 0;
    uint32_t raw_crc32 = 0;
    ChunkAlgo algo = ChunkAlgo::None;
    std::vector<uint8_t> stored;
};

bool compress_buffer_lzms(const uint8_t *src, size_t src_size, std::vector<uint8_t> &dst)
{
    COMPRESSOR_HANDLE compressor = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &compressor)) {
        return false;
    }
    SIZE_T needed = 0;
    if (!Compress(compressor, src, src_size, nullptr, 0, &needed)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
            CloseCompressor(compressor);
            return false;
        }
    }
    dst.resize(needed);
    SIZE_T compressed_size = 0;
    const BOOL ok = Compress(compressor, src, src_size, dst.data(), dst.size(), &compressed_size);
    CloseCompressor(compressor);
    if (!ok) {
        dst.clear();
        return false;
    }
    dst.resize(compressed_size);
    return true;
}

bool read_file_slice(const fs::path &p, uint64_t offset, uint8_t *dst, size_t count)
{
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return false;
    }
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    in.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(count));
    return in.good() || static_cast<size_t>(in.gcount()) == count;
}

// 从虚拟拼接流 [stream_pos, stream_pos + len) 读取原始块数据
bool assemble_solid_chunk(const std::vector<InputFileItem> &items,
                          uint64_t stream_pos,
                          size_t len,
                          std::vector<uint8_t> &out)
{
    out.resize(len);
    if (len == 0) {
        return true;
    }

    // 二分查找首个结束位置 > stream_pos 的文件
    auto it = std::upper_bound(
        items.begin(), items.end(), stream_pos, [](uint64_t pos, const InputFileItem &item) {
            return pos < (item.stream_offset + item.size);
        });

    size_t filled = 0;
    while (filled < len && it != items.end()) {
        if (it->size == 0) {
            ++it;
            continue;
        }
        const uint64_t cur_stream = stream_pos + filled;
        if (cur_stream < it->stream_offset) {
            return false;
        }
        const uint64_t in_file_offset = cur_stream - it->stream_offset;
        const uint64_t avail = it->size - in_file_offset;
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(avail, len - filled));
        if (!read_file_slice(it->full_path, in_file_offset, out.data() + filled, to_read)) {
            return false;
        }
        filled += to_read;
        if (in_file_offset + to_read >= it->size) {
            ++it;
        }
    }
    return filled == len;
}

bool compute_file_crc32(const fs::path &p, uint64_t expected_size, uint32_t &out_crc)
{
    out_crc = 0;
    if (expected_size == 0) {
        return true;
    }
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return false;
    }
    std::vector<uint8_t> buf(256 * 1024);
    uint64_t total = 0;
    uint32_t crc = 0;
    while (in) {
        in.read(reinterpret_cast<char *>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<size_t>(in.gcount());
        if (got == 0) {
            break;
        }
        crc = crc32_update(crc, buf.data(), got);
        total += got;
    }
    if (total != expected_size) {
        return false;
    }
    out_crc = crc;
    return true;
}

bool strip_existing_payload_if_any(std::vector<uint8_t> &stub_bytes)
{
    if (stub_bytes.size() < sizeof(ArchiveTrailer)) {
        return true;
    }
    ArchiveTrailer tr{};
    std::memcpy(&tr, stub_bytes.data() + (stub_bytes.size() - sizeof(ArchiveTrailer)), sizeof(tr));
    if (!has_trailer_magic(tr.magic)) {
        return true;
    }
    const uint32_t crc = crc32_compute(&tr, sizeof(ArchiveTrailer) - sizeof(uint32_t));
    if (crc == tr.trailer_crc32 && tr.payload_offset > 0 && tr.payload_offset < stub_bytes.size()) {
        stub_bytes.resize(static_cast<size_t>(tr.payload_offset));
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t *argv[])
{
    fs::path stub_path;
    fs::path input_dir;
    fs::path output_path;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--stub" && i + 1 < argc) {
            stub_path = argv[++i];
        } else if (arg == L"--input-dir" && i + 1 < argc) {
            input_dir = argv[++i];
        } else if (arg == L"--output" && i + 1 < argc) {
            output_path = argv[++i];
        } else {
            std::wcerr << L"Usage: playfast_packer --stub <installer.exe> --input-dir <dir> --output <setup.exe>\n";
            return 1;
        }
    }

    if (stub_path.empty() || input_dir.empty() || output_path.empty()) {
        std::wcerr << L"Usage: playfast_packer --stub <installer.exe> --input-dir <dir> --output <setup.exe>\n";
        return 1;
    }

    std::error_code ec;
    if (!fs::is_regular_file(stub_path, ec)) {
        std::wcerr << L"[packer] Stub executable not found: " << stub_path.wstring() << L"\n";
        return 1;
    }
    if (!fs::is_directory(input_dir, ec)) {
        std::wcerr << L"[packer] Input directory not found: " << input_dir.wstring() << L"\n";
        return 1;
    }

    // 1. 读取纯净安装器 stub
    std::vector<uint8_t> stub_bytes;
    {
        std::ifstream in(stub_path, std::ios::binary | std::ios::ate);
        if (!in) {
            std::wcerr << L"[packer] Cannot open stub executable: " << stub_path.wstring() << L"\n";
            return 1;
        }
        const auto sz = static_cast<size_t>(in.tellg());
        stub_bytes.resize(sz);
        in.seekg(0, std::ios::beg);
        if (!in.read(reinterpret_cast<char *>(stub_bytes.data()), static_cast<std::streamsize>(sz))) {
            std::wcerr << L"[packer] Failed reading stub executable.\n";
            return 1;
        }
        strip_existing_payload_if_any(stub_bytes);
    }

    const fs::path abs_output = fs::weakly_canonical(output_path, ec);

    // 2. 扫描输入目录中的所有常规文件并按相对路径字典序排序
    std::vector<InputFileItem> items;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(input_dir, ec)) {
        if (ec) {
            std::wcerr << L"[packer] Directory scan failed.\n";
            return 1;
        }
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const fs::path full = entry.path();
        if (!abs_output.empty() && fs::weakly_canonical(full, ec) == abs_output) {
            continue;
        }
        const fs::path rel = fs::relative(full, input_dir, ec);
        if (ec || rel.empty()) {
            std::wcerr << L"[packer] Cannot compute relative path for: " << full.wstring() << L"\n";
            return 1;
        }
        const std::string rel_utf8 = wide_to_utf8(rel.generic_wstring());
        if (!is_safe_relative_path(rel_utf8)) {
            std::wcerr << L"[packer] Unsafe relative path rejected: " << rel.wstring() << L"\n";
            return 1;
        }
        InputFileItem item;
        item.full_path = full;
        item.rel_path_utf8 = rel_utf8;
        item.size = entry.file_size(ec);
        if (ec) {
            std::wcerr << L"[packer] Cannot query file size: " << full.wstring() << L"\n";
            return 1;
        }
        items.push_back(std::move(item));
    }

    if (items.empty()) {
        std::wcerr << L"[packer] Input directory is empty: " << input_dir.wstring() << L"\n";
        return 1;
    }

    std::sort(items.begin(), items.end(), [](const InputFileItem &a, const InputFileItem &b) {
        return a.rel_path_utf8 < b.rel_path_utf8;
    });

    // 3. 构建文件索引并计算每文件 CRC32
    ArchiveIndex index;
    index.files.resize(items.size());
    uint64_t total_raw = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        items[i].stream_offset = total_raw;
        uint32_t fcrc = 0;
        if (!compute_file_crc32(items[i].full_path, items[i].size, fcrc)) {
            std::wcerr << L"[packer] Failed reading file for CRC32: " << items[i].full_path.wstring() << L"\n";
            return 1;
        }
        FileEntry &fe = index.files[i];
        fe.rel_path = items[i].rel_path_utf8;
        fe.stream_offset = total_raw;
        fe.file_size = items[i].size;
        fe.file_crc32 = fcrc;
        total_raw += items[i].size;
    }
    index.total_uncompressed_bytes = total_raw;

    // 4. 多线程并行固实分块 LZMS 压缩
    const size_t chunk_count = total_raw == 0
        ? 0
        : static_cast<size_t>((total_raw + kSolidChunkSize - 1u) / kSolidChunkSize);
    std::vector<CompressedChunkBuffer> compressed_chunks(chunk_count);

    if (chunk_count > 0) {
        std::atomic<size_t> next_idx{0};
        std::atomic<bool> failed{false};
        const unsigned hw = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
        const size_t worker_count = std::min<size_t>(hw, chunk_count);

        std::vector<std::thread> workers;
        workers.reserve(worker_count);
        for (size_t w = 0; w < worker_count; ++w) {
            workers.emplace_back([&] {
                std::vector<uint8_t> raw_buf;
                std::vector<uint8_t> comp_buf;
                while (!failed.load(std::memory_order_relaxed)) {
                    const size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= chunk_count) {
                        break;
                    }
                    const uint64_t chunk_pos = static_cast<uint64_t>(idx) * kSolidChunkSize;
                    const size_t chunk_len = static_cast<size_t>(
                        std::min<uint64_t>(kSolidChunkSize, total_raw - chunk_pos));
                    if (!assemble_solid_chunk(items, chunk_pos, chunk_len, raw_buf)) {
                        failed.store(true, std::memory_order_relaxed);
                        break;
                    }

                    CompressedChunkBuffer &dst = compressed_chunks[idx];
                    dst.raw_size = static_cast<uint32_t>(chunk_len);
                    dst.raw_crc32 = crc32_compute(raw_buf.data(), raw_buf.size());

                    if (compress_buffer_lzms(raw_buf.data(), raw_buf.size(), comp_buf)
                        && comp_buf.size() < raw_buf.size()) {
                        dst.algo = ChunkAlgo::Lzms;
                        dst.stored = std::move(comp_buf);
                        comp_buf = {};
                    } else {
                        dst.algo = ChunkAlgo::None;
                        dst.stored = raw_buf;
                    }
                }
            });
        }
        for (std::thread &t : workers) {
            t.join();
        }
        if (failed.load()) {
            std::wcerr << L"[packer] Failed assembling solid chunks.\n";
            return 1;
        }
    }

    // 5. 写入最终单文件安装包（先写临时文件再原子重命名）
    if (output_path.has_parent_path()) {
        fs::create_directories(output_path.parent_path(), ec);
    }
    fs::path tmp_out = output_path;
    tmp_out += L".tmp";

    std::ofstream out(tmp_out, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::wcerr << L"[packer] Cannot create output file: " << tmp_out.wstring() << L"\n";
        return 1;
    }

    out.write(reinterpret_cast<const char *>(stub_bytes.data()), static_cast<std::streamsize>(stub_bytes.size()));
    const uint64_t payload_offset = stub_bytes.size();
    uint64_t cursor = payload_offset;

    index.chunks.resize(chunk_count);
    uint64_t total_stored_chunks = 0;
    for (size_t i = 0; i < chunk_count; ++i) {
        const CompressedChunkBuffer &src = compressed_chunks[i];
        ChunkEntry &ce = index.chunks[i];
        ce.file_offset = cursor;
        ce.raw_size = src.raw_size;
        ce.stored_size = static_cast<uint32_t>(src.stored.size());
        ce.raw_crc32 = src.raw_crc32;
        ce.algo = src.algo;

        out.write(reinterpret_cast<const char *>(src.stored.data()), static_cast<std::streamsize>(src.stored.size()));
        cursor += src.stored.size();
        total_stored_chunks += src.stored.size();
    }

    const std::vector<uint8_t> raw_index = serialize_archive_index(index);
    std::vector<uint8_t> comp_index;
    uint32_t flags = 0;
    const std::vector<uint8_t> *index_to_write = &raw_index;
    if (compress_buffer_lzms(raw_index.data(), raw_index.size(), comp_index)
        && comp_index.size() < raw_index.size()) {
        flags |= kTrailerFlagIndexLzms;
        index_to_write = &comp_index;
    }

    const uint64_t index_offset = cursor;
    out.write(reinterpret_cast<const char *>(index_to_write->data()),
              static_cast<std::streamsize>(index_to_write->size()));
    cursor += index_to_write->size();

    ArchiveTrailer trailer{};
    fill_trailer_magic(trailer.magic);
    trailer.version = kArchiveFormatVersion;
    trailer.flags = flags;
    trailer.payload_offset = payload_offset;
    trailer.index_offset = index_offset;
    trailer.index_raw_size = raw_index.size();
    trailer.index_stored_size = index_to_write->size();
    trailer.index_crc32 = crc32_compute(raw_index.data(), raw_index.size());
    trailer.trailer_crc32 = crc32_compute(&trailer, sizeof(ArchiveTrailer) - sizeof(uint32_t));

    out.write(reinterpret_cast<const char *>(&trailer), sizeof(trailer));
    out.flush();
    if (!out.good()) {
        out.close();
        fs::remove(tmp_out, ec);
        std::wcerr << L"[packer] Failed writing output setup file.\n";
        return 1;
    }
    out.close();

    fs::path old_out = output_path;
    old_out += L".old";
    fs::remove(old_out, ec);
    if (fs::exists(output_path, ec)) {
        fs::remove(output_path, ec);
        if (ec) {
            ec.clear();
            fs::rename(output_path, old_out, ec);
        }
    }
    ec.clear();
    fs::rename(tmp_out, output_path, ec);
    if (ec) {
        std::wcerr << L"[packer] Failed renaming temporary file to " << output_path.wstring() << L"\n";
        return 1;
    }

    const double raw_mb = static_cast<double>(total_raw) / (1024.0 * 1024.0);
    const double final_mb = static_cast<double>(cursor + sizeof(trailer)) / (1024.0 * 1024.0);
    const double ratio = total_raw > 0 ? (100.0 * static_cast<double>(total_stored_chunks) / static_cast<double>(total_raw)) : 100.0;
    std::fprintf(stdout,
                 "[packer] Packed %zu files (%.2f MiB -> %.2f MiB setup exe, payload ratio %.1f%%)\n",
                 items.size(),
                 raw_mb,
                 final_mb,
                 ratio);
    return 0;
}
