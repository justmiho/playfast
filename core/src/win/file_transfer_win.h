// Windows 跨机剪贴板图片（WIC 无损 PNG <-> CF_DIBV5/PNG）、OLE 虚拟文件剪贴板（Ctrl+C / Ctrl+V 按需流式拉取）
// 以及窗口拖拽文件安全落盘（支持 PlayfastService SYSTEM 自动降权至当前交互登录用户 Downloads\Playfast）。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objidl.h>

#include "../net/control_protocol.h"
#include "../net/quic_control.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace pf::win {

// ---------------------------------------------------------------------------
// 1. 剪贴板图片读写（WIC 无损 PNG <-> 系统 PNG / CF_DIBV5）
// ---------------------------------------------------------------------------
bool has_clipboard_image_without_text();
bool read_clipboard_image_as_png(HWND hwnd, std::vector<uint8_t> &out_png, uint32_t &out_seq);
bool write_clipboard_png(HWND hwnd, const std::vector<uint8_t> &png_bytes, uint32_t &out_seq);

// ---------------------------------------------------------------------------
// 2. 本地文件剪贴板（CF_HDROP）与拖拽路径清单构建、分块读取器
// ---------------------------------------------------------------------------
UINT playfast_internal_files_clipboard_format();
bool read_clipboard_hdrop_paths(HWND hwnd, std::vector<std::wstring> &out_paths, uint32_t &out_seq);
bool write_clipboard_hdrop_paths(HWND hwnd, const std::vector<std::wstring> &paths, bool mark_internal,
                                 uint32_t &out_seq);

struct LocalResolvedFileEntry {
    pf::net::FileManifestEntry meta;
    std::wstring local_full_path;
};

// 从一组本地文件或文件夹根路径（UTF-16 或 UTF-8）递归构建安全的传输清单（自动跳过符号链接/重解析点）。
bool build_transfer_entries_from_wpaths(const std::vector<std::wstring> &root_paths,
                                        std::vector<LocalResolvedFileEntry> &out_entries,
                                        uint64_t &out_total_bytes);
bool build_transfer_entries_from_utf8_paths(const std::vector<std::string> &utf8_paths,
                                            std::vector<LocalResolvedFileEntry> &out_entries,
                                            uint64_t &out_total_bytes);

// 维护本机最近通过 Ctrl+C 复制出去的文件清单（最多保留最近 3 份），仅允许对端按 (manifest_id, entry_index)
// 拉取用户明确复制到剪贴板的文件，杜绝任意路径读取风险。
class LocalFileManifestRegistry {
public:
    uint64_t register_entries(const std::vector<LocalResolvedFileEntry> &entries,
                              pf::net::FileClipboardManifestMsg &out_manifest);
    bool resolve_entry(uint64_t manifest_id, uint32_t entry_index, LocalResolvedFileEntry &out_entry) const;
    void clear();

private:
    struct Snapshot {
        uint64_t manifest_id = 0;
        std::vector<LocalResolvedFileEntry> entries;
    };
    mutable std::mutex mutex_;
    uint64_t next_id_ = 1;
    std::vector<Snapshot> snapshots_;
};

// 创建零全量内存缓冲的 64 KiB 流式文件读取回调（供 QuicControlClient/Host::open_bulk_uni_stream 直接拉取）。
pf::net::BulkChunkPullFn make_bulk_file_reader_pull_fn(std::vector<uint8_t> stream_header,
                                                       const std::wstring &local_path, bool is_dir,
                                                       uint64_t expected_bytes,
                                                       std::function<void(uint64_t)> on_bytes_sent = {});

pf::net::BulkChunkPullFn make_bulk_memory_pull_fn(std::vector<uint8_t> stream_header,
                                                  std::vector<uint8_t> payload);

// ---------------------------------------------------------------------------
// 3. 远端虚拟文件剪贴板拉取协调器（OLE IDataObject + 按需 IStream / CF_HDROP 回退）
// ---------------------------------------------------------------------------
class RemotePullCoordinator : public std::enable_shared_from_this<RemotePullCoordinator> {
public:
    using SendPullRequestFn = std::function<bool(const pf::net::FilePullRequestMsg &req)>;

    explicit RemotePullCoordinator(SendPullRequestFn send_req);
    ~RemotePullCoordinator();

    uint64_t start_pull(uint64_t manifest_id, uint32_t entry_index);
    // 阻塞读取已到达的数据块（供 Explorer 后台粘贴线程 IStream::Read 调用，带 15 秒无响应超时防卡死）。
    // 返回 true 表示成功（*out_got == 0 表示正常 EOF），false 表示失败或会话已关闭。
    bool read_pull_bytes(uint64_t request_id, uint64_t offset, void *dst, uint32_t want, uint32_t &out_got);
    void release_pull(uint64_t request_id);

    // 网络线程喂入 BulkStreamKind::pulled_file 数据（使用 FILE_ATTRIBUTE_TEMPORARY | DELETE_ON_CLOSE 临时文件缓冲，
    // 零内存暴涨且永不阻塞 QUIC 接收线程）。
    void on_remote_pull_header(int64_t stream_id, const pf::net::BulkStreamHeader &hdr);
    void on_remote_pull_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin);
    void on_remote_stream_closed(int64_t stream_id, bool aborted);

    void shutdown();

private:
    struct PullSlot {
        uint64_t request_id = 0;
        HANDLE temp_file = INVALID_HANDLE_VALUE;
        uint64_t expected_bytes = 0;
        uint64_t written_bytes = 0;
        int64_t last_progress_tick_ms = 0;
        bool header_received = false;
        bool finished = false;
        bool failed = false;
    };

    SendPullRequestFn send_req_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    uint64_t next_req_id_ = 1;
    bool closed_ = false;
    std::map<uint64_t, std::shared_ptr<PullSlot>> slots_;
    std::map<int64_t, uint64_t> stream_to_req_;
};

// 创建挂载到 OleSetClipboard 的虚拟文件 IDataObject（通过标准 CFSTR_FILEDESCRIPTORW + CFSTR_FILECONTENTS
// 在用户实际按下 Ctrl+V 时按需流式拉取，绝不在 Ctrl+C 阶段抢跑下载或落盘临时目录）。
IDataObject *create_virtual_file_data_object(const pf::net::FileClipboardManifestMsg &manifest,
                                             std::shared_ptr<RemotePullCoordinator> coordinator);

// ---------------------------------------------------------------------------
// 4. 被控端接收拖拽文件安全落盘器（SYSTEM 自动降权写当前交互用户 Downloads\Playfast）
// ---------------------------------------------------------------------------
class DroppedFileReceiver {
public:
    using BatchCompletedFn = std::function<void(const std::vector<std::wstring> &top_level_paths)>;

    explicit DroppedFileReceiver(BatchCompletedFn on_batch_completed = {});
    ~DroppedFileReceiver();

    bool begin_stream(int64_t stream_id, const pf::net::BulkStreamHeader &hdr);
    bool write_stream_chunk(int64_t stream_id, const uint8_t *data, size_t len, bool fin);
    void abort_stream(int64_t stream_id);
    void reset();

private:
    struct ActiveDropStream {
        pf::net::BulkStreamHeader hdr;
        HANDLE file_handle = INVALID_HANDLE_VALUE;
        HANDLE user_token = nullptr;
        bool need_impersonation = false;
        std::wstring part_path;
        std::wstring final_path;
        std::wstring top_level_path;
        uint64_t written_bytes = 0;
    };
    struct BatchState {
        uint32_t total_files = 0;
        uint32_t completed_files = 0;
        std::wstring batch_root_dir;
        std::map<std::wstring, std::wstring> root_name_remap;
        std::vector<std::wstring> top_level_paths;
    };

    void finalize_file_in_batch(uint64_t batch_id, const std::wstring &top_level_path);

    BatchCompletedFn on_batch_completed_;
    std::mutex mutex_;
    std::map<int64_t, ActiveDropStream> active_streams_;
    std::map<uint64_t, BatchState> batches_;
};

} // namespace pf::win
