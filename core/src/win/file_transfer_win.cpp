#include "file_transfer_win.h"

#include "../log.h"
#include "desktop_util.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <set>

namespace pf::win {

namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr uint8_t kPngSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
constexpr size_t kStreamChunkBytes = 64 * 1024;
constexpr int64_t kPullStallTimeoutMs = 15000;

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    ScopedComInit() { hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
    ~ScopedComInit()
    {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
    bool ok() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
};

std::wstring utf8_to_wide(const std::string &utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(const std::wstring &wide)
{
    if (wide.empty()) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                      nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

UINT png_clipboard_format()
{
    static const UINT fmt = RegisterClipboardFormatW(L"PNG");
    return fmt;
}

UINT file_descriptor_clipboard_format()
{
    static const UINT fmt = RegisterClipboardFormatW(L"FileGroupDescriptorW");
    return fmt;
}

UINT file_contents_clipboard_format()
{
    static const UINT fmt = RegisterClipboardFormatW(L"FileContents");
    return fmt;
}

bool open_clipboard_retry(HWND hwnd)
{
    for (int i = 0; i < 8; ++i) {
        if (OpenClipboard(hwnd)) {
            return true;
        }
        Sleep(5);
    }
    return false;
}

uint64_t filetime_to_unix_sec(const FILETIME &ft)
{
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    constexpr uint64_t kEpochDiff = 116444736000000000ULL;
    if (ui.QuadPart <= kEpochDiff) {
        return 0;
    }
    return (ui.QuadPart - kEpochDiff) / 10000000ULL;
}

FILETIME unix_sec_to_filetime(uint64_t sec)
{
    FILETIME ft{};
    if (sec == 0) {
        GetSystemTimeAsFileTime(&ft);
        return ft;
    }
    constexpr uint64_t kEpochDiff = 116444736000000000ULL;
    ULARGE_INTEGER ui{};
    ui.QuadPart = sec * 10000000ULL + kEpochDiff;
    ft.dwLowDateTime = ui.LowPart;
    ft.dwHighDateTime = ui.HighPart;
    return ft;
}

bool encode_wic_source_to_png(IWICImagingFactory *factory, IWICBitmapSource *source, std::vector<uint8_t> &out_png)
{
    out_png.clear();
    if (factory == nullptr || source == nullptr) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) {
        return false;
    }

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv))) {
        return false;
    }
    if (FAILED(conv->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom))) {
        return false;
    }

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
        return false;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) {
        return false;
    }
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        return false;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props)) || FAILED(frame->Initialize(props.Get()))) {
        return false;
    }
    if (FAILED(frame->SetSize(w, h))) {
        return false;
    }
    WICPixelFormatGUID target_pf = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&target_pf))) {
        return false;
    }
    if (FAILED(frame->WriteSource(conv.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        return false;
    }

    STATSTG st{};
    if (FAILED(stream->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0
        || st.cbSize.QuadPart > pf::net::kMaxClipboardPngBytes) {
        return false;
    }
    HGLOBAL hg = nullptr;
    if (FAILED(GetHGlobalFromStream(stream.Get(), &hg)) || hg == nullptr) {
        return false;
    }
    const void *ptr = GlobalLock(hg);
    if (ptr == nullptr) {
        return false;
    }
    out_png.resize(static_cast<size_t>(st.cbSize.QuadPart));
    std::memcpy(out_png.data(), ptr, out_png.size());
    GlobalUnlock(hg);
    return out_png.size() >= sizeof(kPngSignature)
        && std::memcmp(out_png.data(), kPngSignature, sizeof(kPngSignature)) == 0;
}

bool try_encode_dib32_to_png(IWICImagingFactory *factory, const uint8_t *dib_bytes, size_t dib_size,
                             std::vector<uint8_t> &out_png)
{
    if (dib_bytes == nullptr || dib_size < sizeof(BITMAPINFOHEADER)) {
        return false;
    }
    const auto *bih = reinterpret_cast<const BITMAPINFOHEADER *>(dib_bytes);
    if (bih->biSize < sizeof(BITMAPINFOHEADER) || bih->biWidth <= 0 || bih->biWidth > 16384 || bih->biHeight == 0
        || std::abs(bih->biHeight) > 16384 || bih->biBitCount != 32) {
        return false;
    }
    if (bih->biCompression != BI_RGB && bih->biCompression != BI_BITFIELDS) {
        return false;
    }
    size_t pixel_offset = bih->biSize;
    if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) {
        pixel_offset += 12;
    }
    if (bih->biClrUsed > 0) {
        pixel_offset += static_cast<size_t>(bih->biClrUsed) * 4u;
    }
    const UINT w = static_cast<UINT>(bih->biWidth);
    const UINT h = static_cast<UINT>(std::abs(bih->biHeight));
    const size_t stride = static_cast<size_t>(w) * 4u;
    const size_t needed = stride * static_cast<size_t>(h);
    if (pixel_offset > dib_size || dib_size - pixel_offset < needed) {
        return false;
    }

    const uint8_t *src_pixels = dib_bytes + pixel_offset;
    std::vector<uint8_t> top_down(needed);
    bool any_nonzero_alpha = false;
    for (UINT y = 0; y < h; ++y) {
        const UINT src_row = (bih->biHeight > 0) ? (h - 1u - y) : y;
        const uint8_t *row_ptr = src_pixels + static_cast<size_t>(src_row) * stride;
        uint8_t *dst_ptr = top_down.data() + static_cast<size_t>(y) * stride;
        std::memcpy(dst_ptr, row_ptr, stride);
        if (!any_nonzero_alpha) {
            for (size_t x = 3; x < stride; x += 4) {
                if (dst_ptr[x] != 0) {
                    any_nonzero_alpha = true;
                    break;
                }
            }
        }
    }
    // 部分 GDI 截图工具生成的 32bpp BI_RGB 位图把 Alpha 通道全置 0；此时补齐不透明 0xFF 防止粘贴成全透明图片。
    if (!any_nonzero_alpha) {
        for (size_t i = 3; i < top_down.size(); i += 4) {
            top_down[i] = 0xFFu;
        }
    }

    ComPtr<IWICBitmap> bmp;
    if (FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, static_cast<UINT>(stride),
                                               static_cast<UINT>(top_down.size()), top_down.data(), &bmp))) {
        return false;
    }
    return encode_wic_source_to_png(factory, bmp.Get(), out_png);
}

bool is_running_as_system_process()
{
    return current_process_integrity_rid() >= SECURITY_MANDATORY_SYSTEM_RID;
}

class ScopedUserImpersonation {
public:
    explicit ScopedUserImpersonation(HANDLE user_token)
    {
        if (user_token != nullptr) {
            impersonating_ = (ImpersonateLoggedOnUser(user_token) != FALSE);
        }
    }
    ~ScopedUserImpersonation()
    {
        if (impersonating_) {
            RevertToSelf();
        }
    }
    bool ok(bool required) const { return !required || impersonating_; }

private:
    bool impersonating_ = false;
};

bool resolve_safe_drop_root_dir(std::wstring &out_dir, HANDLE &out_user_token, bool &out_need_impersonation)
{
    out_dir.clear();
    out_user_token = nullptr;
    out_need_impersonation = false;

    if (is_current_session_locked()) {
        return false;
    }
    const std::string desk = current_input_desktop_name();
    if (!desk.empty() && _stricmp(desk.c_str(), "Default") != 0) {
        return false;
    }

    if (is_running_as_system_process()) {
        out_need_impersonation = true;
        DWORD sid = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &sid) || sid == 0) {
            sid = WTSGetActiveConsoleSessionId();
        }
        if (sid == 0xFFFFFFFFu || !WTSQueryUserToken(sid, &out_user_token) || out_user_token == nullptr) {
            out_user_token = nullptr;
            return false;
        }
    }

    PWSTR known_dl = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, out_user_token, &known_dl);
    if (FAILED(hr) || known_dl == nullptr || known_dl[0] == L'\0') {
        if (known_dl) CoTaskMemFree(known_dl);
        if (out_user_token) {
            CloseHandle(out_user_token);
            out_user_token = nullptr;
        }
        return false;
    }

    fs::path base(known_dl);
    CoTaskMemFree(known_dl);
    fs::path target = base / L"Playfast";

    {
        ScopedUserImpersonation imp(out_user_token);
        if (!imp.ok(out_need_impersonation)) {
            if (out_user_token) {
                CloseHandle(out_user_token);
                out_user_token = nullptr;
            }
            return false;
        }
        std::error_code ec;
        fs::create_directories(target, ec);
        if (ec || !fs::is_directory(target, ec)) {
            if (out_user_token) {
                CloseHandle(out_user_token);
                out_user_token = nullptr;
            }
            return false;
        }
        const DWORD attr = GetFileAttributesW(target.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            if (out_user_token) {
                CloseHandle(out_user_token);
                out_user_token = nullptr;
            }
            return false;
        }
    }

    out_dir = target.wstring();
    return true;
}

std::wstring pick_unique_child_name(const fs::path &parent_dir, const std::wstring &desired_name)
{
    std::error_code ec;
    if (!fs::exists(parent_dir / desired_name, ec)) {
        return desired_name;
    }
    const fs::path p(desired_name);
    const std::wstring stem = p.stem().wstring();
    const std::wstring ext = p.extension().wstring();
    for (int i = 1; i <= 9999; ++i) {
        const std::wstring cand = stem + L" (" + std::to_wstring(i) + L")" + ext;
        if (!fs::exists(parent_dir / cand, ec)) {
            return cand;
        }
    }
    return stem + L"_" + std::to_wstring(GetTickCount64()) + ext;
}

bool ensure_safe_subdirectories(const fs::path &root_dir, const fs::path &target_parent)
{
    std::error_code ec;
    fs::path cur = root_dir;
    const fs::path rel = target_parent.lexically_relative(root_dir);
    if (rel.empty() || rel == L".") {
        return true;
    }
    for (const auto &part : rel) {
        const std::wstring s = part.wstring();
        if (s.empty() || s == L"." || s == L"..") {
            return false;
        }
        cur /= part;
        if (!fs::exists(cur, ec)) {
            if (!CreateDirectoryW(cur.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                return false;
            }
        }
        const DWORD attr = GetFileAttributesW(cur.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0
            || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return false;
        }
    }
    return true;
}

int64_t steady_ms_now()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

UINT playfast_internal_files_clipboard_format()
{
    static const UINT fmt = RegisterClipboardFormatW(L"PlayfastVirtualOrDropFiles");
    return fmt;
}

bool has_clipboard_image_without_text()
{
    if (IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(CF_HDROP)) {
        return false;
    }
    return IsClipboardFormatAvailable(png_clipboard_format()) || IsClipboardFormatAvailable(CF_DIBV5)
        || IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP);
}

bool read_clipboard_image_as_png(HWND hwnd, std::vector<uint8_t> &out_png, uint32_t &out_seq)
{
    out_png.clear();
    out_seq = GetClipboardSequenceNumber();
    if (!has_clipboard_image_without_text()) {
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        return false;
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        return false;
    }

    if (!open_clipboard_retry(hwnd)) {
        return false;
    }

    bool ok = false;
    const UINT png_fmt = png_clipboard_format();
    if (IsClipboardFormatAvailable(png_fmt)) {
        HANDLE h = GetClipboardData(png_fmt);
        if (h != nullptr) {
            const SIZE_T sz = GlobalSize(h);
            const auto *ptr = static_cast<const uint8_t *>(GlobalLock(h));
            if (ptr != nullptr && sz >= sizeof(kPngSignature) && sz <= pf::net::kMaxClipboardPngBytes
                && std::memcmp(ptr, kPngSignature, sizeof(kPngSignature)) == 0) {
                out_png.assign(ptr, ptr + sz);
                ok = true;
            }
            if (ptr != nullptr) {
                GlobalUnlock(h);
            }
        }
    }

    if (!ok && (IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_DIB))) {
        HANDLE h = GetClipboardData(IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : CF_DIB);
        if (h != nullptr) {
            const SIZE_T sz = GlobalSize(h);
            const auto *ptr = static_cast<const uint8_t *>(GlobalLock(h));
            if (ptr != nullptr && sz >= sizeof(BITMAPINFOHEADER)) {
                ok = try_encode_dib32_to_png(factory.Get(), ptr, sz, out_png);
            }
            if (ptr != nullptr) {
                GlobalUnlock(h);
            }
        }
    }

    if (!ok && IsClipboardFormatAvailable(CF_BITMAP)) {
        auto hbmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
        if (hbmp != nullptr) {
            ComPtr<IWICBitmap> wic_bmp;
            if (SUCCEEDED(factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapIgnoreAlpha, &wic_bmp))) {
                ok = encode_wic_source_to_png(factory.Get(), wic_bmp.Get(), out_png);
            }
        }
    }

    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return ok && !out_png.empty();
}

bool write_clipboard_png(HWND hwnd, const std::vector<uint8_t> &png_bytes, uint32_t &out_seq)
{
    out_seq = 0;
    if (png_bytes.size() < sizeof(kPngSignature) || png_bytes.size() > pf::net::kMaxClipboardPngBytes
        || std::memcmp(png_bytes.data(), kPngSignature, sizeof(kPngSignature)) != 0) {
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        return false;
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        return false;
    }

    ComPtr<IWICStream> wic_stream;
    if (FAILED(factory->CreateStream(&wic_stream))
        || FAILED(wic_stream->InitializeFromMemory(const_cast<BYTE *>(png_bytes.data()),
                                                   static_cast<DWORD>(png_bytes.size())))) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(wic_stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) {
        return false;
    }

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv))
        || FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
        return false;
    }

    const size_t stride = static_cast<size_t>(w) * 4u;
    const size_t pixel_bytes = stride * static_cast<size_t>(h);
    std::vector<uint8_t> top_down(pixel_bytes);
    if (FAILED(conv->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(top_down.size()),
                                top_down.data()))) {
        return false;
    }

    HGLOBAL hpng = GlobalAlloc(GMEM_MOVEABLE, png_bytes.size());
    if (hpng == nullptr) {
        return false;
    }
    void *png_dst = GlobalLock(hpng);
    if (png_dst == nullptr) {
        GlobalFree(hpng);
        return false;
    }
    std::memcpy(png_dst, png_bytes.data(), png_bytes.size());
    GlobalUnlock(hpng);

    const size_t dib_total = sizeof(BITMAPV5HEADER) + pixel_bytes;
    HGLOBAL hdib = GlobalAlloc(GMEM_MOVEABLE, dib_total);
    if (hdib == nullptr) {
        GlobalFree(hpng);
        return false;
    }
    auto *dib_dst = static_cast<uint8_t *>(GlobalLock(hdib));
    if (dib_dst == nullptr) {
        GlobalFree(hdib);
        GlobalFree(hpng);
        return false;
    }
    std::memset(dib_dst, 0, sizeof(BITMAPV5HEADER));
    auto *v5 = reinterpret_cast<BITMAPV5HEADER *>(dib_dst);
    v5->bV5Size = sizeof(BITMAPV5HEADER);
    v5->bV5Width = static_cast<LONG>(w);
    v5->bV5Height = static_cast<LONG>(h); // Bottom-up DIB for maximum Win32 GDI compatibility
    v5->bV5Planes = 1;
    v5->bV5BitCount = 32;
    v5->bV5Compression = BI_BITFIELDS;
    v5->bV5SizeImage = static_cast<DWORD>(pixel_bytes);
    v5->bV5RedMask = 0x00FF0000u;
    v5->bV5GreenMask = 0x0000FF00u;
    v5->bV5BlueMask = 0x000000FFu;
    v5->bV5AlphaMask = 0xFF000000u;
    v5->bV5CSType = LCS_sRGB;

    uint8_t *dst_pixels = dib_dst + sizeof(BITMAPV5HEADER);
    for (UINT y = 0; y < h; ++y) {
        const uint8_t *src_row = top_down.data() + static_cast<size_t>(h - 1u - y) * stride;
        std::memcpy(dst_pixels + static_cast<size_t>(y) * stride, src_row, stride);
    }
    GlobalUnlock(hdib);

    if (!open_clipboard_retry(hwnd)) {
        GlobalFree(hdib);
        GlobalFree(hpng);
        return false;
    }
    if (!EmptyClipboard()) {
        CloseClipboard();
        GlobalFree(hdib);
        GlobalFree(hpng);
        return false;
    }

    const bool set_png_ok = (SetClipboardData(png_clipboard_format(), hpng) != nullptr);
    if (!set_png_ok) {
        GlobalFree(hpng);
    }
    const bool set_dib_ok = (SetClipboardData(CF_DIBV5, hdib) != nullptr);
    if (!set_dib_ok) {
        GlobalFree(hdib);
    }
    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return set_png_ok || set_dib_ok;
}

bool read_clipboard_hdrop_paths(HWND hwnd, std::vector<std::wstring> &out_paths, uint32_t &out_seq)
{
    out_paths.clear();
    out_seq = GetClipboardSequenceNumber();
    if (!IsClipboardFormatAvailable(CF_HDROP)) {
        return false;
    }
    // 跳过 Playfast 自己挂载的远端虚拟文件 IDataObject 或拖拽刚落盘写入的 CF_HDROP，彻底杜绝回环。
    if (IsClipboardFormatAvailable(playfast_internal_files_clipboard_format())) {
        return false;
    }
    if (!open_clipboard_retry(hwnd)) {
        return false;
    }
    if (IsClipboardFormatAvailable(playfast_internal_files_clipboard_format())) {
        CloseClipboard();
        return false;
    }

    auto hdrop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    if (hdrop != nullptr) {
        const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
        for (UINT i = 0; i < count && out_paths.size() < pf::net::kMaxFileManifestEntries; ++i) {
            const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
            if (len == 0 || len > 4096) {
                continue;
            }
            std::wstring path(static_cast<size_t>(len) + 1, L'\0');
            const UINT got = DragQueryFileW(hdrop, i, path.data(), len + 1);
            if (got > 0) {
                path.resize(got);
                out_paths.push_back(std::move(path));
            }
        }
    }
    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return !out_paths.empty();
}

bool write_clipboard_hdrop_paths(HWND hwnd, const std::vector<std::wstring> &paths, bool mark_internal,
                                 uint32_t &out_seq)
{
    out_seq = 0;
    if (paths.empty()) {
        return false;
    }
    size_t total_wchars = 1; // 末尾双 '\0'
    for (const auto &p : paths) {
        if (!p.empty()) {
            total_wchars += p.size() + 1;
        }
    }
    if (total_wchars <= 1) {
        return false;
    }

    const size_t total_bytes = sizeof(DROPFILES) + total_wchars * sizeof(wchar_t);
    HGLOBAL hdrop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total_bytes);
    if (hdrop == nullptr) {
        return false;
    }
    auto *raw = static_cast<uint8_t *>(GlobalLock(hdrop));
    if (raw == nullptr) {
        GlobalFree(hdrop);
        return false;
    }
    auto *df = reinterpret_cast<DROPFILES *>(raw);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    auto *dst = reinterpret_cast<wchar_t *>(raw + sizeof(DROPFILES));
    for (const auto &p : paths) {
        if (p.empty()) continue;
        std::memcpy(dst, p.data(), p.size() * sizeof(wchar_t));
        dst += p.size();
        *dst++ = L'\0';
    }
    *dst = L'\0';
    GlobalUnlock(hdrop);

    HGLOBAL hmark = nullptr;
    if (mark_internal) {
        hmark = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(uint32_t));
        if (hmark != nullptr) {
            if (auto *mp = static_cast<uint32_t *>(GlobalLock(hmark))) {
                *mp = 0x5046464Du;
                GlobalUnlock(hmark);
            }
        }
    }

    if (!open_clipboard_retry(hwnd)) {
        if (hmark) GlobalFree(hmark);
        GlobalFree(hdrop);
        return false;
    }
    if (!EmptyClipboard()) {
        CloseClipboard();
        if (hmark) GlobalFree(hmark);
        GlobalFree(hdrop);
        return false;
    }
    const bool ok = (SetClipboardData(CF_HDROP, hdrop) != nullptr);
    if (!ok) {
        GlobalFree(hdrop);
    }
    if (hmark != nullptr) {
        if (SetClipboardData(playfast_internal_files_clipboard_format(), hmark) == nullptr) {
            GlobalFree(hmark);
        }
    }
    CloseClipboard();
    out_seq = GetClipboardSequenceNumber();
    return ok;
}

bool build_transfer_entries_from_wpaths(const std::vector<std::wstring> &root_paths,
                                        std::vector<LocalResolvedFileEntry> &out_entries,
                                        uint64_t &out_total_bytes)
{
    out_entries.clear();
    out_total_bytes = 0;
    if (root_paths.empty()) {
        return false;
    }

    std::set<std::wstring> used_root_names;
    auto make_unique_root_name = [&](const std::wstring &base_name) -> std::wstring {
        std::wstring cand = base_name;
        std::wstring low = cand;
        std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        if (used_root_names.insert(low).second) {
            return cand;
        }
        const fs::path bp(base_name);
        const std::wstring stem = bp.stem().wstring();
        const std::wstring ext = bp.extension().wstring();
        for (int i = 1; i <= 9999; ++i) {
            cand = stem + L" (" + std::to_wstring(i) + L")" + ext;
            low = cand;
            std::transform(low.begin(), low.end(), low.begin(), ::towlower);
            if (used_root_names.insert(low).second) {
                return cand;
            }
        }
        return base_name;
    };

    auto push_single_item = [&](const fs::path &full_p, const std::string &rel_utf8,
                                const WIN32_FILE_ATTRIBUTE_DATA &fad) {
        if (out_entries.size() >= pf::net::kMaxFileManifestEntries) {
            return;
        }
        if (!pf::net::is_safe_relative_transfer_path(rel_utf8)) {
            return;
        }
        const bool is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const uint64_t sz = is_dir
            ? 0ull
            : ((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow));
        LocalResolvedFileEntry item;
        item.meta.is_dir = is_dir;
        item.meta.size_bytes = sz;
        item.meta.mtime_unix_sec = filetime_to_unix_sec(fad.ftLastWriteTime);
        item.meta.rel_path_utf8 = rel_utf8;
        item.local_full_path = full_p.wstring();
        out_entries.push_back(std::move(item));
        out_total_bytes += sz;
    };

    for (const auto &raw_root : root_paths) {
        if (out_entries.size() >= pf::net::kMaxFileManifestEntries) {
            break;
        }
        if (raw_root.empty()) {
            continue;
        }
        fs::path root_p(raw_root);
        if (root_p.filename().empty()) {
            root_p = root_p.parent_path();
        }
        const std::wstring base_name = root_p.filename().wstring();
        if (base_name.empty()) {
            continue;
        }

        WIN32_FILE_ATTRIBUTE_DATA root_fad{};
        if (!GetFileAttributesExW(root_p.c_str(), GetFileExInfoStandard, &root_fad)) {
            continue;
        }
        if ((root_fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }

        const std::wstring root_alias = make_unique_root_name(base_name);
        const std::string root_rel_utf8 = wide_to_utf8(root_alias);
        push_single_item(root_p, root_rel_utf8, root_fad);

        if ((root_fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            std::error_code ec;
            fs::recursive_directory_iterator it(root_p, fs::directory_options::skip_permission_denied, ec);
            const fs::recursive_directory_iterator end;
            while (!ec && it != end && out_entries.size() < pf::net::kMaxFileManifestEntries) {
                const fs::path cur_p = it->path();
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (!GetFileAttributesExW(cur_p.c_str(), GetFileExInfoStandard, &fad)
                    || (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    it.disable_recursion_pending();
                    it.increment(ec);
                    continue;
                }
                const fs::path sub_rel = cur_p.lexically_relative(root_p);
                std::string rel_utf8 = root_rel_utf8 + "/" + wide_to_utf8(sub_rel.generic_wstring());
                push_single_item(cur_p, rel_utf8, fad);
                it.increment(ec);
            }
        }
    }

    return !out_entries.empty();
}

bool build_transfer_entries_from_utf8_paths(const std::vector<std::string> &utf8_paths,
                                            std::vector<LocalResolvedFileEntry> &out_entries,
                                            uint64_t &out_total_bytes)
{
    std::vector<std::wstring> wpaths;
    wpaths.reserve(utf8_paths.size());
    for (const auto &u : utf8_paths) {
        const std::wstring w = utf8_to_wide(u);
        if (!w.empty()) {
            wpaths.push_back(w);
        }
    }
    return build_transfer_entries_from_wpaths(wpaths, out_entries, out_total_bytes);
}

uint64_t LocalFileManifestRegistry::register_entries(const std::vector<LocalResolvedFileEntry> &entries,
                                                     pf::net::FileClipboardManifestMsg &out_manifest)
{
    out_manifest = {};
    if (entries.empty()) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t id = next_id_++;
    Snapshot snap;
    snap.manifest_id = id;
    snap.entries = entries;
    if (snapshots_.size() >= 3) {
        snapshots_.erase(snapshots_.begin());
    }
    snapshots_.push_back(snap);

    out_manifest.manifest_id = id;
    out_manifest.entries.reserve(entries.size());
    for (const auto &e : entries) {
        out_manifest.entries.push_back(e.meta);
    }
    return id;
}

bool LocalFileManifestRegistry::resolve_entry(uint64_t manifest_id, uint32_t entry_index,
                                              LocalResolvedFileEntry &out_entry) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &s : snapshots_) {
        if (s.manifest_id == manifest_id) {
            if (entry_index < s.entries.size()) {
                out_entry = s.entries[entry_index];
                return true;
            }
            return false;
        }
    }
    return false;
}

void LocalFileManifestRegistry::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    snapshots_.clear();
}

pf::net::BulkChunkPullFn make_bulk_file_reader_pull_fn(std::vector<uint8_t> stream_header,
                                                       const std::wstring &local_path, bool is_dir,
                                                       uint64_t expected_bytes,
                                                       std::function<void(uint64_t)> on_bytes_sent)
{
    struct ReaderState {
        std::vector<uint8_t> header;
        std::wstring path;
        bool is_dir = false;
        uint64_t remaining = 0;
        HANDLE hfile = INVALID_HANDLE_VALUE;
        bool opened = false;
        bool header_emitted = false;
        std::function<void(uint64_t)> on_bytes;

        ~ReaderState()
        {
            if (hfile != INVALID_HANDLE_VALUE) {
                CloseHandle(hfile);
            }
        }
    };

    auto st = std::make_shared<ReaderState>();
    st->header = std::move(stream_header);
    st->path = local_path;
    st->is_dir = is_dir;
    st->remaining = is_dir ? 0ull : expected_bytes;
    st->on_bytes = std::move(on_bytes_sent);

    return [st](std::vector<uint8_t> &out_chunk, bool &out_eof) -> bool {
        out_chunk.clear();
        out_eof = false;
        if (!st->opened) {
            st->opened = true;
            if (!st->is_dir && st->remaining > 0) {
                const DWORD attr = GetFileAttributesW(st->path.c_str());
                if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0
                    || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    return false;
                }
                st->hfile = CreateFileW(st->path.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (st->hfile == INVALID_HANDLE_VALUE) {
                    return false;
                }
            }
        }

        if (!st->header_emitted) {
            st->header_emitted = true;
            out_chunk = std::move(st->header);
            if (st->is_dir || st->remaining == 0) {
                out_eof = true;
                return true;
            }
        }

        if (st->remaining == 0) {
            out_eof = true;
            return true;
        }
        if (st->hfile == INVALID_HANDLE_VALUE) {
            return false;
        }

        const size_t prefix = out_chunk.size();
        const DWORD to_read = static_cast<DWORD>(std::min<uint64_t>(st->remaining, kStreamChunkBytes));
        out_chunk.resize(prefix + to_read);
        DWORD got = 0;
        if (!ReadFile(st->hfile, out_chunk.data() + prefix, to_read, &got, nullptr) || got == 0) {
            out_chunk.clear();
            return false;
        }
        out_chunk.resize(prefix + got);
        st->remaining -= got;
        if (st->on_bytes) {
            st->on_bytes(got);
        }
        if (st->remaining == 0) {
            CloseHandle(st->hfile);
            st->hfile = INVALID_HANDLE_VALUE;
            out_eof = true;
        }
        return true;
    };
}

pf::net::BulkChunkPullFn make_bulk_memory_pull_fn(std::vector<uint8_t> stream_header,
                                                  std::vector<uint8_t> payload)
{
    struct MemState {
        std::vector<uint8_t> header;
        std::vector<uint8_t> body;
        size_t offset = 0;
        bool header_done = false;
    };
    auto st = std::make_shared<MemState>();
    st->header = std::move(stream_header);
    st->body = std::move(payload);

    return [st](std::vector<uint8_t> &out_chunk, bool &out_eof) -> bool {
        out_chunk.clear();
        out_eof = false;
        if (!st->header_done) {
            st->header_done = true;
            out_chunk = std::move(st->header);
        }
        if (st->offset < st->body.size()) {
            const size_t room = kStreamChunkBytes > out_chunk.size() ? (kStreamChunkBytes - out_chunk.size()) : 16384;
            const size_t take = std::min(room, st->body.size() - st->offset);
            out_chunk.insert(out_chunk.end(), st->body.begin() + static_cast<std::ptrdiff_t>(st->offset),
                             st->body.begin() + static_cast<std::ptrdiff_t>(st->offset + take));
            st->offset += take;
        }
        if (st->offset >= st->body.size()) {
            std::vector<uint8_t>().swap(st->body);
            out_eof = true;
        }
        return true;
    };
}

// ============================================================================
// RemotePullCoordinator & OLE Virtual IDataObject / IStream
// ============================================================================

RemotePullCoordinator::RemotePullCoordinator(SendPullRequestFn send_req) : send_req_(std::move(send_req)) {}

RemotePullCoordinator::~RemotePullCoordinator()
{
    shutdown();
}

uint64_t RemotePullCoordinator::start_pull(uint64_t manifest_id, uint32_t entry_index)
{
    wchar_t temp_dir[MAX_PATH]{};
    const DWORD dlen = GetTempPathW(MAX_PATH, temp_dir);
    if (dlen == 0 || dlen >= MAX_PATH) {
        return 0;
    }
    wchar_t temp_file[MAX_PATH]{};
    if (GetTempFileNameW(temp_dir, L"pfc", 0, temp_file) == 0) {
        return 0;
    }
    HANDLE h = CreateFileW(temp_file, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DeleteFileW(temp_file);
        return 0;
    }

    uint64_t req_id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) {
            CloseHandle(h);
            return 0;
        }
        req_id = next_req_id_++;
        auto slot = std::make_shared<PullSlot>();
        slot->request_id = req_id;
        slot->temp_file = h;
        slot->last_progress_tick_ms = steady_ms_now();
        slots_[req_id] = std::move(slot);
    }

    pf::net::FilePullRequestMsg req;
    req.request_id = req_id;
    req.manifest_id = manifest_id;
    req.entry_index = entry_index;
    if (!send_req_ || !send_req_(req)) {
        release_pull(req_id);
        return 0;
    }
    return req_id;
}

bool RemotePullCoordinator::read_pull_bytes(uint64_t request_id, uint64_t offset, void *dst, uint32_t want,
                                            uint32_t &out_got)
{
    out_got = 0;
    if (want == 0) {
        return true;
    }
    if (dst == nullptr) {
        return false;
    }

    std::unique_lock<std::mutex> lock(mutex_);
    auto it = slots_.find(request_id);
    if (it == slots_.end()) {
        return false;
    }
    std::shared_ptr<PullSlot> slot = it->second;

    while (!closed_ && !slot->failed && slot->written_bytes <= offset && !slot->finished) {
        cv_.wait_for(lock, std::chrono::milliseconds(500));
        auto cur_it = slots_.find(request_id);
        if (cur_it == slots_.end()) {
            return false;
        }
        if (steady_ms_now() - slot->last_progress_tick_ms > kPullStallTimeoutMs) {
            slot->failed = true;
            break;
        }
    }

    if (closed_ || slot->failed || slot->temp_file == INVALID_HANDLE_VALUE) {
        return false;
    }
    if (offset >= slot->written_bytes) {
        // slot->finished == true -> 干净 EOF
        out_got = 0;
        return true;
    }

    const uint32_t avail = static_cast<uint32_t>(
        std::min<uint64_t>(want, slot->written_bytes - offset));
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(slot->temp_file, pos, nullptr, FILE_BEGIN)) {
        return false;
    }
    DWORD got = 0;
    if (!ReadFile(slot->temp_file, dst, avail, &got, nullptr)) {
        return false;
    }
    out_got = got;
    return true;
}

void RemotePullCoordinator::release_pull(uint64_t request_id)
{
    HANDLE to_close = INVALID_HANDLE_VALUE;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto it = slots_.find(request_id); it != slots_.end()) {
            to_close = it->second->temp_file;
            it->second->temp_file = INVALID_HANDLE_VALUE;
            slots_.erase(it);
        }
        for (auto sit = stream_to_req_.begin(); sit != stream_to_req_.end();) {
            if (sit->second == request_id) {
                sit = stream_to_req_.erase(sit);
            } else {
                ++sit;
            }
        }
    }
    if (to_close != INVALID_HANDLE_VALUE) {
        CloseHandle(to_close);
    }
}

void RemotePullCoordinator::on_remote_pull_header(int64_t stream_id, const pf::net::BulkStreamHeader &hdr)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slots_.find(hdr.request_id);
    if (it == slots_.end()) {
        return;
    }
    stream_to_req_[stream_id] = hdr.request_id;
    PullSlot &slot = *it->second;
    slot.header_received = true;
    slot.last_progress_tick_ms = steady_ms_now();
    if (hdr.status != 0) {
        slot.failed = true;
        slot.finished = true;
    } else {
        slot.expected_bytes = hdr.payload_bytes;
        if (hdr.payload_bytes == 0) {
            slot.finished = true;
        }
    }
    cv_.notify_all();
}

void RemotePullCoordinator::on_remote_pull_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto sit = stream_to_req_.find(stream_id);
    if (sit == stream_to_req_.end()) {
        return;
    }
    auto it = slots_.find(sit->second);
    if (it == slots_.end()) {
        stream_to_req_.erase(sit);
        return;
    }
    PullSlot &slot = *it->second;
    slot.last_progress_tick_ms = steady_ms_now();
    if (len > 0 && !slot.failed && slot.temp_file != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(slot.written_bytes);
        DWORD written = 0;
        if (!SetFilePointerEx(slot.temp_file, pos, nullptr, FILE_BEGIN)
            || !WriteFile(slot.temp_file, data, static_cast<DWORD>(len), &written, nullptr)
            || written != static_cast<DWORD>(len)) {
            slot.failed = true;
        } else {
            slot.written_bytes += written;
        }
    }
    if (fin) {
        if (slot.written_bytes != slot.expected_bytes) {
            slot.failed = true;
        }
        slot.finished = true;
        stream_to_req_.erase(sit);
    }
    cv_.notify_all();
}

void RemotePullCoordinator::on_remote_stream_closed(int64_t stream_id, bool aborted)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto sit = stream_to_req_.find(stream_id);
    if (sit == stream_to_req_.end()) {
        return;
    }
    if (auto it = slots_.find(sit->second); it != slots_.end()) {
        if (aborted || !it->second->finished) {
            it->second->failed = true;
            it->second->finished = true;
        }
    }
    stream_to_req_.erase(sit);
    cv_.notify_all();
}

void RemotePullCoordinator::shutdown()
{
    std::vector<HANDLE> to_close;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        for (auto &kv : slots_) {
            kv.second->failed = true;
            kv.second->finished = true;
            if (kv.second->temp_file != INVALID_HANDLE_VALUE) {
                to_close.push_back(kv.second->temp_file);
                kv.second->temp_file = INVALID_HANDLE_VALUE;
            }
        }
        slots_.clear();
        stream_to_req_.clear();
    }
    cv_.notify_all();
    for (HANDLE h : to_close) {
        CloseHandle(h);
    }
}

namespace {

class RemotePullStream final : public IStream {
public:
    RemotePullStream(std::shared_ptr<RemotePullCoordinator> coord, uint64_t manifest_id, uint32_t entry_index,
                     uint64_t size_bytes)
        : coord_(std::move(coord)), manifest_id_(manifest_id), entry_index_(entry_index), size_bytes_(size_bytes)
    {
    }

    ~RemotePullStream()
    {
        if (req_id_ != 0 && coord_) {
            coord_->release_pull(req_id_);
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream) {
            *ppv = static_cast<IStream *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Read(void *pv, ULONG cb, ULONG *pcbRead) override
    {
        if (pcbRead) *pcbRead = 0;
        if (cb == 0) return S_OK;
        if (pv == nullptr) return STG_E_INVALIDPOINTER;
        if (size_bytes_ == 0 || cursor_ >= size_bytes_) {
            return S_FALSE;
        }
        if (!coord_) return E_ABORT;
        if (!started_) {
            started_ = true;
            req_id_ = coord_->start_pull(manifest_id_, entry_index_);
            if (req_id_ == 0) {
                return E_FAIL;
            }
        }
        uint32_t got = 0;
        if (!coord_->read_pull_bytes(req_id_, cursor_, pv, cb, got)) {
            return E_ABORT;
        }
        cursor_ += got;
        if (pcbRead) *pcbRead = got;
        return got == 0 ? S_FALSE : S_OK;
    }

    HRESULT STDMETHODCALLTYPE Write(const void *, ULONG, ULONG *) override { return STG_E_ACCESSDENIED; }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER *plibNewPosition) override
    {
        int64_t base = 0;
        if (dwOrigin == STREAM_SEEK_SET) {
            base = 0;
        } else if (dwOrigin == STREAM_SEEK_CUR) {
            base = static_cast<int64_t>(cursor_);
        } else if (dwOrigin == STREAM_SEEK_END) {
            base = static_cast<int64_t>(size_bytes_);
        } else {
            return STG_E_INVALIDFUNCTION;
        }
        const int64_t next = base + dlibMove.QuadPart;
        if (next < 0) return STG_E_INVALIDFUNCTION;
        cursor_ = static_cast<uint64_t>(next);
        if (plibNewPosition) plibNewPosition->QuadPart = cursor_;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream *pstm, ULARGE_INTEGER cb, ULARGE_INTEGER *pcbRead,
                                     ULARGE_INTEGER *pcbWritten) override
    {
        if (pstm == nullptr) return STG_E_INVALIDPOINTER;
        uint64_t rem = cb.QuadPart;
        uint64_t total_r = 0, total_w = 0;
        std::vector<uint8_t> buf(kStreamChunkBytes);
        while (rem > 0) {
            const ULONG ask = static_cast<ULONG>(std::min<uint64_t>(rem, buf.size()));
            ULONG got = 0;
            const HRESULT hr = Read(buf.data(), ask, &got);
            if (FAILED(hr)) return hr;
            if (got == 0) break;
            total_r += got;
            ULONG wr = 0;
            const HRESULT whr = pstm->Write(buf.data(), got, &wr);
            if (FAILED(whr)) return whr;
            total_w += wr;
            rem -= got;
        }
        if (pcbRead) pcbRead->QuadPart = total_r;
        if (pcbWritten) pcbWritten->QuadPart = total_w;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG *pstatstg, DWORD) override
    {
        if (pstatstg == nullptr) return STG_E_INVALIDPOINTER;
        std::memset(pstatstg, 0, sizeof(*pstatstg));
        pstatstg->type = STGTY_STREAM;
        pstatstg->cbSize.QuadPart = size_bytes_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream **) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> ref_{1};
    std::shared_ptr<RemotePullCoordinator> coord_;
    uint64_t manifest_id_ = 0;
    uint32_t entry_index_ = 0;
    uint64_t size_bytes_ = 0;
    uint64_t req_id_ = 0;
    uint64_t cursor_ = 0;
    bool started_ = false;
};

class BasicFormatEtcEnum final : public IEnumFORMATETC {
public:
    explicit BasicFormatEtcEnum(std::vector<FORMATETC> fmts, size_t idx = 0)
        : fmts_(std::move(fmts)), idx_(idx)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumFORMATETC) {
            *ppv = static_cast<IEnumFORMATETC *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC *rgelt, ULONG *pceltFetched) override
    {
        if (pceltFetched) *pceltFetched = 0;
        if (celt == 0) return S_OK;
        if (!rgelt || (celt > 1 && !pceltFetched)) return E_INVALIDARG;
        ULONG fetched = 0;
        while (fetched < celt && idx_ < fmts_.size()) {
            rgelt[fetched] = fmts_[idx_++];
            rgelt[fetched].ptd = nullptr;
            ++fetched;
        }
        if (pceltFetched) *pceltFetched = fetched;
        return fetched == celt ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override
    {
        idx_ = std::min(fmts_.size(), idx_ + static_cast<size_t>(celt));
        return idx_ < fmts_.size() ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override
    {
        idx_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC **ppenum) override
    {
        if (!ppenum) return E_POINTER;
        *ppenum = new BasicFormatEtcEnum(fmts_, idx_);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::vector<FORMATETC> fmts_;
    size_t idx_ = 0;
};

class RemoteFileDataObject final : public IDataObject {
public:
    RemoteFileDataObject(pf::net::FileClipboardManifestMsg manifest, std::shared_ptr<RemotePullCoordinator> coord)
        : manifest_(std::move(manifest)), coord_(std::move(coord))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC *pfe, STGMEDIUM *pmed) override
    {
        if (!pfe || !pmed) return E_INVALIDARG;
        std::memset(pmed, 0, sizeof(*pmed));

        const UINT cf_desc = file_descriptor_clipboard_format();
        const UINT cf_cont = file_contents_clipboard_format();
        const UINT cf_mark = playfast_internal_files_clipboard_format();

        if (pfe->cfFormat == cf_mark && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(uint32_t));
            if (!hg) return E_OUTOFMEMORY;
            pmed->tymed = TYMED_HGLOBAL;
            pmed->hGlobal = hg;
            return S_OK;
        }

        if (pfe->cfFormat == cf_desc && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            const size_t n = manifest_.entries.size();
            if (n == 0) return DV_E_FORMATETC;
            const size_t bytes = sizeof(UINT) + n * sizeof(FILEDESCRIPTORW);
            HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
            if (!hg) return E_OUTOFMEMORY;
            auto *fgd = static_cast<FILEGROUPDESCRIPTORW *>(GlobalLock(hg));
            if (!fgd) {
                GlobalFree(hg);
                return E_OUTOFMEMORY;
            }
            fgd->cItems = static_cast<UINT>(n);
            for (size_t i = 0; i < n; ++i) {
                const auto &e = manifest_.entries[i];
                FILEDESCRIPTORW &fd = fgd->fgd[i];
                fd.dwFlags = FD_ATTRIBUTES | FD_WRITESTIME | FD_PROGRESSUI | (e.is_dir ? 0u : FD_FILESIZE);
                fd.dwFileAttributes = e.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                fd.ftLastWriteTime = unix_sec_to_filetime(e.mtime_unix_sec);
                fd.nFileSizeHigh = static_cast<DWORD>(e.size_bytes >> 32);
                fd.nFileSizeLow = static_cast<DWORD>(e.size_bytes & 0xFFFFFFFFull);
                std::wstring wrel = utf8_to_wide(e.rel_path_utf8);
                std::replace(wrel.begin(), wrel.end(), L'/', L'\\');
                if (wrel.size() >= MAX_PATH) {
                    wrel.resize(MAX_PATH - 1);
                }
                std::memcpy(fd.cFileName, wrel.data(), wrel.size() * sizeof(wchar_t));
                fd.cFileName[wrel.size()] = L'\0';
            }
            GlobalUnlock(hg);
            pmed->tymed = TYMED_HGLOBAL;
            pmed->hGlobal = hg;
            return S_OK;
        }

        if (pfe->cfFormat == cf_cont && (pfe->tymed & TYMED_ISTREAM) != 0) {
            if (pfe->lindex < 0 || static_cast<size_t>(pfe->lindex) >= manifest_.entries.size()) {
                return DV_E_LINDEX;
            }
            const auto &e = manifest_.entries[static_cast<size_t>(pfe->lindex)];
            pmed->tymed = TYMED_ISTREAM;
            pmed->pstm = new RemotePullStream(coord_, manifest_.manifest_id, static_cast<uint32_t>(pfe->lindex),
                                              e.is_dir ? 0ull : e.size_bytes);
            return S_OK;
        }

        if (pfe->cfFormat == cf_cont && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            if (pfe->lindex < 0 || static_cast<size_t>(pfe->lindex) >= manifest_.entries.size()) {
                return DV_E_LINDEX;
            }
            return pull_single_entry_to_hglobal(static_cast<uint32_t>(pfe->lindex), pmed);
        }

        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *pfe) override
    {
        if (!pfe) return E_INVALIDARG;
        if (pfe->cfFormat == playfast_internal_files_clipboard_format() && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            return S_OK;
        }
        if (pfe->cfFormat == file_descriptor_clipboard_format() && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            return S_OK;
        }
        if (pfe->cfFormat == file_contents_clipboard_format()
            && (pfe->tymed & (TYMED_ISTREAM | TYMED_HGLOBAL)) != 0) {
            if (pfe->lindex == -1 || (pfe->lindex >= 0 && static_cast<size_t>(pfe->lindex) < manifest_.entries.size())) {
                return S_OK;
            }
            return DV_E_LINDEX;
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *, FORMATETC *pout) override
    {
        if (!pout) return E_INVALIDARG;
        pout->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC *, STGMEDIUM *, BOOL) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC **ppenum) override
    {
        if (!ppenum) return E_POINTER;
        if (dwDirection != DATADIR_GET) {
            *ppenum = nullptr;
            return E_NOTIMPL;
        }
        std::vector<FORMATETC> fmts;
        fmts.push_back(FORMATETC{static_cast<CLIPFORMAT>(file_descriptor_clipboard_format()), nullptr,
                                 DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        fmts.push_back(FORMATETC{static_cast<CLIPFORMAT>(file_contents_clipboard_format()), nullptr, DVASPECT_CONTENT,
                                 0, TYMED_ISTREAM | TYMED_HGLOBAL});
        fmts.push_back(FORMATETC{static_cast<CLIPFORMAT>(playfast_internal_files_clipboard_format()), nullptr,
                                 DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        *ppenum = new BasicFormatEtcEnum(std::move(fmts));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *, DWORD, IAdviseSink *, DWORD *) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    static constexpr uint64_t kMaxHGlobalPullBytes = 64ull * 1024ull * 1024ull;

    HRESULT pull_single_entry_to_hglobal(uint32_t entry_index, STGMEDIUM *pmed)
    {
        if (!coord_ || entry_index >= manifest_.entries.size()) {
            return E_FAIL;
        }
        const auto &e = manifest_.entries[entry_index];
        if (e.is_dir || e.size_bytes > kMaxHGlobalPullBytes) {
            return DV_E_TYMED;
        }
        const size_t alloc_sz = std::max<size_t>(1u, static_cast<size_t>(e.size_bytes));
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, alloc_sz);
        if (!hg) return E_OUTOFMEMORY;
        if (e.size_bytes > 0) {
            auto *dst = static_cast<uint8_t *>(GlobalLock(hg));
            if (!dst) {
                GlobalFree(hg);
                return E_OUTOFMEMORY;
            }
            const uint64_t req_id = coord_->start_pull(manifest_.manifest_id, entry_index);
            if (req_id == 0) {
                GlobalUnlock(hg);
                GlobalFree(hg);
                return E_FAIL;
            }
            uint64_t off = 0;
            bool ok = true;
            while (off < e.size_bytes) {
                const uint32_t want =
                    static_cast<uint32_t>(std::min<uint64_t>(kStreamChunkBytes, e.size_bytes - off));
                uint32_t got = 0;
                if (!coord_->read_pull_bytes(req_id, off, dst + off, want, got) || got == 0) {
                    ok = false;
                    break;
                }
                off += got;
            }
            coord_->release_pull(req_id);
            GlobalUnlock(hg);
            if (!ok) {
                GlobalFree(hg);
                return E_ABORT;
            }
        }
        pmed->tymed = TYMED_HGLOBAL;
        pmed->hGlobal = hg;
        return S_OK;
    }

    std::atomic<ULONG> ref_{1};
    pf::net::FileClipboardManifestMsg manifest_;
    std::shared_ptr<RemotePullCoordinator> coord_;
};

} // namespace

IDataObject *create_virtual_file_data_object(const pf::net::FileClipboardManifestMsg &manifest,
                                             std::shared_ptr<RemotePullCoordinator> coordinator)
{
    if (manifest.manifest_id == 0 || manifest.entries.empty() || !coordinator) {
        return nullptr;
    }
    return new RemoteFileDataObject(manifest, std::move(coordinator));
}

// ============================================================================
// DroppedFileReceiver
// ============================================================================

DroppedFileReceiver::DroppedFileReceiver(BatchCompletedFn on_batch_completed)
    : on_batch_completed_(std::move(on_batch_completed))
{
}

DroppedFileReceiver::~DroppedFileReceiver()
{
    reset();
}

bool DroppedFileReceiver::begin_stream(int64_t stream_id, const pf::net::BulkStreamHeader &hdr)
{
    if (hdr.kind != pf::net::BulkStreamKind::dropped_file || !pf::net::is_safe_relative_transfer_path(hdr.rel_path_utf8)) {
        return false;
    }

    std::wstring drop_root;
    HANDLE user_tok = nullptr;
    bool need_imp = false;
    if (!resolve_safe_drop_root_dir(drop_root, user_tok, need_imp)) {
        pf::log(PF_LOG_WARNING, "file drop rejected: interactive desktop locked or Downloads unavailable");
        return false;
    }

    struct TokenCloser {
        HANDLE h = nullptr;
        ~TokenCloser()
        {
            if (h) CloseHandle(h);
        }
    } closer{user_tok};

    std::wstring wrel = utf8_to_wide(hdr.rel_path_utf8);
    std::replace(wrel.begin(), wrel.end(), L'/', L'\\');
    const size_t slash = wrel.find(L'\\');
    const std::wstring top_seg = (slash == std::wstring::npos) ? wrel : wrel.substr(0, slash);
    const std::wstring rest_seg = (slash == std::wstring::npos) ? std::wstring{} : wrel.substr(slash + 1);

    std::unique_lock<std::mutex> lock(mutex_);
    BatchState &batch = batches_[hdr.batch_id];
    if (batch.total_files == 0) {
        batch.total_files = hdr.batch_total_files;
        batch.batch_root_dir = drop_root;
    }

    ScopedUserImpersonation imp(user_tok);
    if (!imp.ok(need_imp)) {
        return false;
    }

    std::wstring mapped_top;
    if (auto it = batch.root_name_remap.find(top_seg); it != batch.root_name_remap.end()) {
        mapped_top = it->second;
    } else {
        mapped_top = pick_unique_child_name(fs::path(batch.batch_root_dir), top_seg);
        batch.root_name_remap[top_seg] = mapped_top;
    }

    const fs::path root_path(batch.batch_root_dir);
    const fs::path top_full = root_path / mapped_top;
    const fs::path final_full = rest_seg.empty() ? top_full : (top_full / rest_seg);

    if (hdr.is_dir) {
        if (!ensure_safe_subdirectories(root_path, final_full)) {
            return false;
        }
        ActiveDropStream ds;
        ds.hdr = hdr;
        ds.final_path = final_full.wstring();
        ds.top_level_path = top_full.wstring();
        active_streams_[stream_id] = std::move(ds);
        return true;
    }

    if (!ensure_safe_subdirectories(root_path, final_full.parent_path())) {
        return false;
    }

    const std::wstring part_full = final_full.wstring() + L".pfpart";
    HANDLE hf = CreateFileW(part_full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        return false;
    }

    ActiveDropStream ds;
    ds.hdr = hdr;
    ds.file_handle = hf;
    ds.user_token = closer.h;
    closer.h = nullptr;
    ds.need_impersonation = need_imp;
    ds.part_path = part_full;
    ds.final_path = final_full.wstring();
    ds.top_level_path = top_full.wstring();
    active_streams_[stream_id] = std::move(ds);
    return true;
}

bool DroppedFileReceiver::write_stream_chunk(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
{
    std::wstring completed_top;
    uint64_t completed_batch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = active_streams_.find(stream_id);
        if (it == active_streams_.end()) {
            return false;
        }
        ActiveDropStream &ds = it->second;
        auto cleanup_failed_stream = [&]() {
            if (ds.file_handle != INVALID_HANDLE_VALUE) {
                CloseHandle(ds.file_handle);
                ds.file_handle = INVALID_HANDLE_VALUE;
            }
            if (!ds.part_path.empty()) {
                ScopedUserImpersonation imp(ds.user_token);
                if (imp.ok(ds.need_impersonation)) {
                    DeleteFileW(ds.part_path.c_str());
                }
            }
            if (ds.user_token != nullptr) {
                CloseHandle(ds.user_token);
                ds.user_token = nullptr;
            }
            active_streams_.erase(it);
        };

        if (!ds.hdr.is_dir && len > 0) {
            if (ds.file_handle == INVALID_HANDLE_VALUE || ds.written_bytes + len > ds.hdr.payload_bytes) {
                cleanup_failed_stream();
                return false;
            }
            DWORD wr = 0;
            if (!WriteFile(ds.file_handle, data, static_cast<DWORD>(len), &wr, nullptr)
                || wr != static_cast<DWORD>(len)) {
                cleanup_failed_stream();
                return false;
            }
            ds.written_bytes += wr;
        }

        if (fin) {
            if (!ds.hdr.is_dir) {
                if (ds.written_bytes != ds.hdr.payload_bytes) {
                    cleanup_failed_stream();
                    return false;
                }
                if (ds.file_handle != INVALID_HANDLE_VALUE) {
                    const FILETIME ft = unix_sec_to_filetime(ds.hdr.mtime_unix_sec);
                    SetFileTime(ds.file_handle, nullptr, nullptr, &ft);
                    CloseHandle(ds.file_handle);
                    ds.file_handle = INVALID_HANDLE_VALUE;
                }
                bool moved = false;
                {
                    ScopedUserImpersonation imp(ds.user_token);
                    if (imp.ok(ds.need_impersonation)) {
                        moved = (MoveFileExW(ds.part_path.c_str(), ds.final_path.c_str(), MOVEFILE_REPLACE_EXISTING)
                                 != FALSE);
                    }
                }
                if (!moved) {
                    cleanup_failed_stream();
                    return false;
                }
                if (ds.user_token != nullptr) {
                    CloseHandle(ds.user_token);
                    ds.user_token = nullptr;
                }
            }
            completed_batch = ds.hdr.batch_id;
            completed_top = ds.top_level_path;
            active_streams_.erase(it);
        }
    }

    if (completed_batch != 0) {
        finalize_file_in_batch(completed_batch, completed_top);
    }
    return true;
}

void DroppedFileReceiver::finalize_file_in_batch(uint64_t batch_id, const std::wstring &top_level_path)
{
    std::vector<std::wstring> ready_paths;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto bit = batches_.find(batch_id);
        if (bit == batches_.end()) {
            return;
        }
        BatchState &b = bit->second;
        if (!top_level_path.empty()
            && std::find(b.top_level_paths.begin(), b.top_level_paths.end(), top_level_path)
                == b.top_level_paths.end()) {
            b.top_level_paths.push_back(top_level_path);
        }
        ++b.completed_files;
        if (b.completed_files >= b.total_files) {
            ready_paths = std::move(b.top_level_paths);
            batches_.erase(bit);
        }
    }
    if (!ready_paths.empty() && on_batch_completed_) {
        on_batch_completed_(ready_paths);
    }
}

void DroppedFileReceiver::abort_stream(int64_t stream_id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = active_streams_.find(stream_id);
    if (it == active_streams_.end()) {
        return;
    }
    if (it->second.file_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(it->second.file_handle);
    }
    if (!it->second.part_path.empty()) {
        ScopedUserImpersonation imp(it->second.user_token);
        if (imp.ok(it->second.need_impersonation)) {
            DeleteFileW(it->second.part_path.c_str());
        }
    }
    if (it->second.user_token != nullptr) {
        CloseHandle(it->second.user_token);
    }
    active_streams_.erase(it);
}

void DroppedFileReceiver::reset()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &kv : active_streams_) {
        if (kv.second.file_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(kv.second.file_handle);
        }
        if (!kv.second.part_path.empty()) {
            ScopedUserImpersonation imp(kv.second.user_token);
            if (imp.ok(kv.second.need_impersonation)) {
                DeleteFileW(kv.second.part_path.c_str());
            }
        }
        if (kv.second.user_token != nullptr) {
            CloseHandle(kv.second.user_token);
        }
    }
    active_streams_.clear();
    batches_.clear();
}

} // namespace pf::win
