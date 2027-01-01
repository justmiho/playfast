// Windows 双向文本剪贴板监听与安全写入器。
//
// 特点：
//   - 独立后台线程维护一个 HWND_MESSAGE 隐藏窗口，通过 AddClipboardFormatListener 接收 WM_CLIPBOARDUPDATE；
//   - set_remote_text() 将远端发来的 UTF-8 文本投递到同一后台线程执行写入，既不阻塞 QUIC 控制线程，
//     又与 WM_CLIPBOARDUPDATE 严格串行，配合 ClipboardEchoFilter 彻底消除双向死循环；
//   - OpenClipboard 遇短暂占用时短退避重试（最多 ~40 ms），失败仅记录日志不影响会话；
//   - UTF-8 <-> UTF-16 (CF_UNICODETEXT) 完整转换，单次文本上限 kMaxClipboardBytes（256 KiB）。
#pragma once

#include "../net/clipboard_filter.h"
#include "file_transfer_win.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace pf::win {

class ClipboardMonitor {
public:
    using ChangeCallback = std::function<void(const std::string &utf8_text)>;
    using ImageChangeCallback = std::function<void(std::vector<uint8_t> png_bytes)>;
    using FilesChangeCallback = std::function<void(const std::vector<std::wstring> &local_paths)>;

    ClipboardMonitor() = default;
    ~ClipboardMonitor();

    ClipboardMonitor(const ClipboardMonitor &) = delete;
    ClipboardMonitor &operator=(const ClipboardMonitor &) = delete;

    // 启动后台消息线程开始监听本机剪贴板文本变化。
    // follow_input_desktop 为 true 时（SYSTEM 服务模式），定期检测当前输入桌面变化并在需要时切到新桌面重建消息窗。
    bool start(ChangeCallback on_local_change, bool follow_input_desktop, std::string &error);
    bool start_extended(ChangeCallback on_local_text, ImageChangeCallback on_local_png,
                        FilesChangeCallback on_local_files, bool follow_input_desktop, std::string &error);

    // 优雅停止并 join 后台线程。
    void stop();

    // 将远端收到的 UTF-8 文本异步写入本机剪贴板，自动标记防回声。非阻塞、线程安全。
    void set_remote_text(std::string utf8_text);
    // 将远端收到的无损 PNG 图片异步写入本机剪贴板（双写 PNG 与 CF_DIBV5），自动标记防回声。
    void set_remote_png(std::vector<uint8_t> png_bytes);
    // 将远端 Ctrl+C 复制的文件清单挂载为本机 OLE 虚拟文件剪贴板（按需 Ctrl+V 流式拉取）。
    void set_remote_file_manifest(pf::net::FileClipboardManifestMsg manifest,
                                  std::shared_ptr<RemotePullCoordinator> coordinator);
    // 拖拽文件落盘完成后顺手将本地文件路径写入 CF_HDROP 剪贴板（带内部防回环标记）。
    void set_local_dropped_files(std::vector<std::wstring> local_paths);

    bool running() const { return running_.load(std::memory_order_acquire); }

private:
    enum class PendingKind : uint8_t {
        none = 0,
        text = 1,
        png = 2,
        remote_files = 3,
        dropped_hdrop = 4,
    };

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void thread_main();
    void handle_clipboard_update(HWND hwnd);
    void handle_pending_remote_write(HWND hwnd);

    ChangeCallback callback_;
    ImageChangeCallback image_callback_;
    FilesChangeCallback files_callback_;
    bool follow_input_desktop_ = false;
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> running_{false};
    std::thread thread_;
    pf::net::ClipboardEchoFilter echo_filter_;
    pf::net::ClipboardEchoFilter image_echo_filter_;
    uint32_t last_hdrop_seq_ = 0;

    mutable std::mutex mutex_;
    HWND hwnd_ = nullptr;
    DWORD thread_id_ = 0;
    PendingKind pending_kind_ = PendingKind::none;
    std::string pending_write_text_;
    std::vector<uint8_t> pending_write_png_;
    pf::net::FileClipboardManifestMsg pending_manifest_;
    std::shared_ptr<RemotePullCoordinator> pending_pull_coord_;
    std::vector<std::wstring> pending_dropped_paths_;
    IDataObject *active_virtual_obj_ = nullptr;
};

} // namespace pf::win
