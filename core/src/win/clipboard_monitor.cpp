#include "clipboard_monitor.h"

#include "../log.h"
#include "../session.h"
#include "desktop_util.h"

#include <ole2.h>

#include <chrono>
#include <cstring>
#include <cwchar>
#include <vector>

namespace pf::win {

namespace {

constexpr wchar_t kClipboardWindowClass[] = L"PlayfastClipboardMonitorWindow";
constexpr UINT kMsgRemoteWrite = WM_APP + 101;
constexpr UINT kMsgStopLoop = WM_APP + 102;
constexpr UINT_PTR kTimerDesktopPoll = 1;
constexpr UINT kDesktopPollMs = 500;

bool open_clipboard_with_retry(HWND hwnd)
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (OpenClipboard(hwnd)) {
            return true;
        }
        Sleep(5);
    }
    return false;
}

bool read_clipboard_utf8(HWND hwnd, std::string &out_utf8, uint32_t &out_seq)
{
    out_utf8.clear();
    out_seq = GetClipboardSequenceNumber();
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return false;
    }
    if (!open_clipboard_with_retry(hwnd)) {
        return false;
    }

    bool ok = false;
    HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
    if (hdata != nullptr) {
        const SIZE_T bytes = GlobalSize(hdata);
        const auto *wide = static_cast<const wchar_t *>(GlobalLock(hdata));
        if (wide != nullptr) {
            const size_t max_wchars = bytes / sizeof(wchar_t);
            const size_t wlen = wcsnlen(wide, max_wchars);
            if (wlen == 0) {
                out_utf8.clear();
                ok = true;
            } else {
                const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(wlen), nullptr, 0, nullptr,
                                                       nullptr);
                if (needed > 0 && static_cast<size_t>(needed) <= pf::net::kMaxClipboardBytes) {
                    out_utf8.resize(static_cast<size_t>(needed));
                    if (WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(wlen), out_utf8.data(), needed, nullptr,
                                            nullptr)
                        == needed) {
                        ok = true;
                    } else {
                        out_utf8.clear();
                    }
                }
            }
            GlobalUnlock(hdata);
        }
    }
    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return ok;
}

bool write_clipboard_utf8(HWND hwnd, const std::string &utf8, uint32_t &out_seq)
{
    out_seq = 0;
    if (utf8.size() > pf::net::kMaxClipboardBytes) {
        return false;
    }

    std::wstring wide;
    if (!utf8.empty()) {
        const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (needed <= 0) {
            return false;
        }
        wide.resize(static_cast<size_t>(needed));
        if (MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed)
            != needed) {
            return false;
        }
    }

    const size_t alloc_bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, alloc_bytes);
    if (hmem == nullptr) {
        return false;
    }
    auto *dst = static_cast<wchar_t *>(GlobalLock(hmem));
    if (dst == nullptr) {
        GlobalFree(hmem);
        return false;
    }
    if (!wide.empty()) {
        std::memcpy(dst, wide.data(), wide.size() * sizeof(wchar_t));
    }
    dst[wide.size()] = L'\0';
    GlobalUnlock(hmem);

    if (!open_clipboard_with_retry(hwnd)) {
        GlobalFree(hmem);
        return false;
    }
    if (!EmptyClipboard()) {
        CloseClipboard();
        GlobalFree(hmem);
        return false;
    }
    if (SetClipboardData(CF_UNICODETEXT, hmem) == nullptr) {
        CloseClipboard();
        GlobalFree(hmem);
        return false;
    }
    // SetClipboardData 成功后 hmem 所有权已移交系统，不得释放。
    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return true;
}

} // namespace

ClipboardMonitor::~ClipboardMonitor()
{
    stop();
}

bool ClipboardMonitor::start(ChangeCallback on_local_change, bool follow_input_desktop, std::string &error)
{
    return start_extended(std::move(on_local_change), {}, {}, follow_input_desktop, error);
}

bool ClipboardMonitor::start_extended(ChangeCallback on_local_text, ImageChangeCallback on_local_png,
                                      FilesChangeCallback on_local_files, bool follow_input_desktop,
                                      std::string &error)
{
    stop();
    callback_ = std::move(on_local_text);
    image_callback_ = std::move(on_local_png);
    files_callback_ = std::move(on_local_files);
    follow_input_desktop_ = follow_input_desktop;
    stop_requested_.store(false, std::memory_order_release);
    echo_filter_.reset();
    image_echo_filter_.reset();
    last_hdrop_seq_ = 0;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        hwnd_ = nullptr;
        thread_id_ = 0;
        pending_kind_ = PendingKind::none;
        std::string().swap(pending_write_text_);
        std::vector<uint8_t>().swap(pending_write_png_);
        pending_manifest_ = {};
        pending_pull_coord_.reset();
        pending_dropped_paths_.clear();
    }

    try {
        thread_ = std::thread(&ClipboardMonitor::thread_main, this);
    } catch (...) {
        error = "failed to spawn clipboard monitor thread";
        return false;
    }

    // 最多等待 300 ms 确认消息线程已就绪（或异常退出）。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (!running_.load(std::memory_order_acquire) && !stop_requested_.load(std::memory_order_acquire)
           && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!running_.load(std::memory_order_acquire)) {
        stop();
        error = "clipboard monitor window failed to initialize";
        return false;
    }
    return true;
}

void ClipboardMonitor::stop()
{
    stop_requested_.store(true, std::memory_order_release);
    HWND hwnd = nullptr;
    DWORD tid = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hwnd = hwnd_;
        tid = thread_id_;
    }
    if (hwnd != nullptr) {
        PostMessageW(hwnd, kMsgStopLoop, 0, 0);
    } else if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hwnd_ = nullptr;
        thread_id_ = 0;
        pending_kind_ = PendingKind::none;
        std::string().swap(pending_write_text_);
        std::vector<uint8_t>().swap(pending_write_png_);
        pending_manifest_ = {};
        pending_pull_coord_.reset();
        pending_dropped_paths_.clear();
    }
}

void ClipboardMonitor::set_remote_text(std::string utf8_text)
{
    if (utf8_text.size() > pf::net::kMaxClipboardBytes) {
        return;
    }
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_write_text_ = std::move(utf8_text);
        pending_kind_ = PendingKind::text;
        hwnd = hwnd_;
    }
    if (hwnd != nullptr) {
        PostMessageW(hwnd, kMsgRemoteWrite, 0, 0);
    }
}

void ClipboardMonitor::set_remote_png(std::vector<uint8_t> png_bytes)
{
    if (png_bytes.empty() || png_bytes.size() > pf::net::kMaxClipboardPngBytes) {
        return;
    }
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_write_png_ = std::move(png_bytes);
        pending_kind_ = PendingKind::png;
        hwnd = hwnd_;
    }
    if (hwnd != nullptr) {
        PostMessageW(hwnd, kMsgRemoteWrite, 0, 0);
    }
}

void ClipboardMonitor::set_remote_file_manifest(pf::net::FileClipboardManifestMsg manifest,
                                                std::shared_ptr<RemotePullCoordinator> coordinator)
{
    if (manifest.manifest_id == 0 || manifest.entries.empty() || !coordinator) {
        return;
    }
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_manifest_ = std::move(manifest);
        pending_pull_coord_ = std::move(coordinator);
        pending_kind_ = PendingKind::remote_files;
        hwnd = hwnd_;
    }
    if (hwnd != nullptr) {
        PostMessageW(hwnd, kMsgRemoteWrite, 0, 0);
    }
}

void ClipboardMonitor::set_local_dropped_files(std::vector<std::wstring> local_paths)
{
    if (local_paths.empty()) {
        return;
    }
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_dropped_paths_ = std::move(local_paths);
        pending_kind_ = PendingKind::dropped_hdrop;
        hwnd = hwnd_;
    }
    if (hwnd != nullptr) {
        PostMessageW(hwnd, kMsgRemoteWrite, 0, 0);
    }
}

LRESULT CALLBACK ClipboardMonitor::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
        if (cs != nullptr) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        return TRUE;
    }
    auto *self = reinterpret_cast<ClipboardMonitor *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
    case WM_CLIPBOARDUPDATE:
        self->handle_clipboard_update(hwnd);
        return 0;
    case kMsgRemoteWrite:
        self->handle_pending_remote_write(hwnd);
        return 0;
    case kMsgStopLoop:
        DestroyWindow(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == kTimerDesktopPoll && self->follow_input_desktop_) {
            const std::string active = current_input_desktop_name();
            const std::string current = current_thread_desktop_name();
            if (!active.empty() && _stricmp(active.c_str(), current.c_str()) != 0) {
                // 需要切换线程桌面：先销毁当前桌面上的窗口退出本轮消息循环，外层切桌面后重建。
                DestroyWindow(hwnd);
            }
        }
        return 0;
    case WM_DESTROY:
        RemoveClipboardFormatListener(hwnd);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void ClipboardMonitor::handle_clipboard_update(HWND hwnd)
{
    if (stop_requested_.load(std::memory_order_acquire)) {
        return;
    }
    // 1. 优先识别本机资源管理器 Ctrl+C 文件列表（CF_HDROP，自动跳过内部虚拟文件与拖拽落盘标记）。
    if (files_callback_ && IsClipboardFormatAvailable(CF_HDROP)) {
        std::vector<std::wstring> paths;
        uint32_t fseq = 0;
        if (read_clipboard_hdrop_paths(hwnd, paths, fseq)) {
            if (fseq == 0 || fseq != last_hdrop_seq_) {
                last_hdrop_seq_ = fseq;
                files_callback_(paths);
            }
        }
        return;
    }
    // 2. 纯图像剪贴板（截图 / 浏览器复制图片等，不含文本以免劫持富文本编辑器/表格文字复制）。
    if (image_callback_ && has_clipboard_image_without_text()) {
        std::vector<uint8_t> png;
        uint32_t iseq = 0;
        if (read_clipboard_image_as_png(hwnd, png, iseq)) {
            const std::string_view view(reinterpret_cast<const char *>(png.data()), png.size());
            if (image_echo_filter_.should_emit_local_change(view, iseq, clock_now_us())) {
                image_callback_(std::move(png));
            }
        }
        return;
    }
    // 3. UTF-8 文本剪贴板。
    if (!callback_) {
        return;
    }
    std::string text;
    uint32_t seq = 0;
    if (!read_clipboard_utf8(hwnd, text, seq)) {
        return;
    }
    if (!echo_filter_.should_emit_local_change(text, seq, clock_now_us())) {
        return;
    }
    callback_(text);
}

void ClipboardMonitor::handle_pending_remote_write(HWND hwnd)
{
    PendingKind kind = PendingKind::none;
    std::string text;
    std::vector<uint8_t> png;
    pf::net::FileClipboardManifestMsg manifest;
    std::shared_ptr<RemotePullCoordinator> coord;
    std::vector<std::wstring> dropped_paths;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_kind_ == PendingKind::none) {
            return;
        }
        kind = pending_kind_;
        pending_kind_ = PendingKind::none;
        if (kind == PendingKind::text) {
            text = std::move(pending_write_text_);
        } else if (kind == PendingKind::png) {
            png = std::move(pending_write_png_);
        } else if (kind == PendingKind::remote_files) {
            manifest = std::move(pending_manifest_);
            coord = std::move(pending_pull_coord_);
        } else if (kind == PendingKind::dropped_hdrop) {
            dropped_paths = std::move(pending_dropped_paths_);
        }
        std::string().swap(pending_write_text_);
        std::vector<uint8_t>().swap(pending_write_png_);
        pending_manifest_ = {};
        pending_pull_coord_.reset();
        pending_dropped_paths_.clear();
    }

    auto clear_prev_virtual_obj = [this]() {
        if (active_virtual_obj_ != nullptr) {
            active_virtual_obj_->Release();
            active_virtual_obj_ = nullptr;
        }
    };

    if (kind == PendingKind::text) {
        clear_prev_virtual_obj();
        uint32_t new_seq = 0;
        if (write_clipboard_utf8(hwnd, text, new_seq)) {
            echo_filter_.note_remote_write(text, new_seq, clock_now_us());
        } else {
            pf::log(PF_LOG_WARNING, "clipboard: failed to write remote text (%zu bytes)", text.size());
        }
    } else if (kind == PendingKind::png) {
        clear_prev_virtual_obj();
        uint32_t new_seq = 0;
        if (write_clipboard_png(hwnd, png, new_seq)) {
            const std::string_view view(reinterpret_cast<const char *>(png.data()), png.size());
            image_echo_filter_.note_remote_write(view, new_seq, clock_now_us());
        } else {
            pf::log(PF_LOG_WARNING, "clipboard: failed to write remote PNG (%zu bytes)", png.size());
        }
    } else if (kind == PendingKind::remote_files) {
        IDataObject *obj = create_virtual_file_data_object(manifest, std::move(coord));
        if (obj != nullptr) {
            if (SUCCEEDED(OleSetClipboard(obj))) {
                clear_prev_virtual_obj();
                active_virtual_obj_ = obj;
                last_hdrop_seq_ = GetClipboardSequenceNumber();
            } else {
                obj->Release();
                pf::log(PF_LOG_WARNING, "clipboard: OleSetClipboard failed for remote file manifest");
            }
        }
    } else if (kind == PendingKind::dropped_hdrop) {
        clear_prev_virtual_obj();
        uint32_t new_seq = 0;
        if (write_clipboard_hdrop_paths(hwnd, dropped_paths, true, new_seq)) {
            last_hdrop_seq_ = new_seq;
        }
    }
}

void ClipboardMonitor::thread_main()
{
    const HRESULT ole_hr = OleInitialize(nullptr);
    const HINSTANCE hinst = GetModuleHandleW(nullptr);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        thread_id_ = GetCurrentThreadId();
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ClipboardMonitor::wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = kClipboardWindowClass;
    RegisterClassExW(&wc);

    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (follow_input_desktop_) {
            std::string desktop_name;
            if (sync_thread_to_input_desktop(&desktop_name)) {
                pf::log(PF_LOG_INFO, "clipboard: switched monitor thread to input desktop '%s'", desktop_name.c_str());
            }
        }

        HWND hwnd = CreateWindowExW(0, kClipboardWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hinst, this);
        if (hwnd == nullptr) {
            if (!follow_input_desktop_) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        if (!AddClipboardFormatListener(hwnd)) {
            DestroyWindow(hwnd);
            if (!follow_input_desktop_) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        if (follow_input_desktop_) {
            SetTimer(hwnd, kTimerDesktopPoll, kDesktopPollMs, nullptr);
        }

        bool has_pending = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hwnd_ = hwnd;
            has_pending = (pending_kind_ != PendingKind::none);
        }
        running_.store(true, std::memory_order_release);

        if (has_pending) {
            PostMessageW(hwnd, kMsgRemoteWrite, 0, 0);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (hwnd_ == hwnd) {
                hwnd_ = nullptr;
            }
        }

        if (!follow_input_desktop_) {
            break;
        }
    }

    if (active_virtual_obj_ != nullptr) {
        if (OleIsCurrentClipboard(active_virtual_obj_) == S_OK) {
            OleSetClipboard(nullptr);
        }
        active_virtual_obj_->Release();
        active_virtual_obj_ = nullptr;
    }
    if (SUCCEEDED(ole_hr)) {
        OleUninitialize();
    }
    running_.store(false, std::memory_order_release);
}

} // namespace pf::win
