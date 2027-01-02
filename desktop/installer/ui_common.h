#pragma once

// playfast 安装器与卸载器共用的原生 Win32 / Direct2D 视觉主题、矢量字标、图标加载与进程辅助函数。

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#  define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#  define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#  define DWMWCP_ROUND 2
#endif

namespace pf::ui {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

inline constexpr int kResIdAppIcon = 101;
inline constexpr int kResIdLogoPng = 102;

inline constexpr float kWindowWidthDip = 500.0f;
inline constexpr float kWindowHeightDip = 340.0f;

inline constexpr const wchar_t *kManifestFileName = L".playfast_manifest";
inline constexpr const wchar_t *kUninstallRegSubkey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\playfast";
inline constexpr const wchar_t *kAppRegSubkey = L"Software\\playfast";

// 官方客户端矢量标题字标路径（与 app/CustomTitleBar.qml 及 assets/playfast-wordmark-dark.svg 一致）
inline constexpr const char *kWordmarkSvgPath =
    "M0 0.07 H72.93 C98.84 0.07 107.99 17.65 107.99 33.3 C107.99 48.94 98.84 66.52 72.93 66.52 "
    "H20.48 V98.53 H0 V47.69 H73.73 C82.98 47.69 88.08 42.07 88.08 33.24 C88.08 24.41 82.98 18.79 "
    "73.73 18.79 H0 Z M140.56 0.07 H161.59 V79.62 H233.36 L219.95 98.53 H140.56 Z M248.08 98.53 "
    "L300.17 9.22 C302.84 4.63 306.25 0 315.13 0 C324.01 0 327.41 4.63 330.09 9.22 L382.18 98.53 "
    "H359.05 L315.13 22.58 L271.21 98.53 Z M306.18 69.01 H324.08 L333.61 84.77 H296.65 Z M374.45 "
    "0.07 H400.38 L436.49 42.65 L472.59 0.07 H498.7 L446.91 60.74 V98.53 H426.43 V60.74 Z M530.45 "
    "0.07 H631.98 L618.3 18.93 H530.45 Z M530.45 45.56 H618.47 L605.4 63.97 H550.96 V98.53 H530.45 Z "
    "M634.91 98.53 L687 9.22 C689.68 4.63 693.08 0 701.96 0 C710.84 0 714.25 4.63 716.92 9.22 L769.01 "
    "98.53 H745.88 L701.96 22.58 L658.04 98.53 Z M693.01 69.01 H710.91 L720.44 84.77 H683.48 Z "
    "M891.91 0.07 L878.69 18.82 H817.15 C809.62 18.82 806 23.85 806 29.56 C806 35.26 809.62 40.3 "
    "817.15 40.3 H863.21 C883.88 40.3 895.01 53.52 895.01 69.42 C895.01 85.31 883.88 98.53 863.21 "
    "98.53 H785.88 L799.62 79.64 H865.09 C870.8 79.64 875.25 75.07 875.25 69.33 C875.25 63.6 870.8 "
    "59.02 865.09 59.02 H817.52 C797.11 59.02 786.12 45.08 786.12 29.55 C786.12 14.01 797.11 0.07 "
    "817.52 0.07 Z M910.06 0.07 H1019.94 L1006.81 18.93 H974.03 V98.53 H953.52 V18.93 H910.06 Z";

inline constexpr float kWordmarkSvgViewWidth = 1019.94f;
inline constexpr float kWordmarkSvgViewHeight = 98.53f;

inline std::wstring utf8_to_wide(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string wide_to_utf8(std::wstring_view wide)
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

inline std::wstring current_executable_path()
{
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

// 线程级 COM 自动初始化守卫（IShellLinkW 等外壳接口在后台工作线程调用时必须先在当前线程初始化 COM）
struct ScopedComInit {
    HRESULT hr = E_FAIL;
    ScopedComInit() noexcept
        : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }
    ~ScopedComInit() noexcept
    {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
    ScopedComInit(const ScopedComInit &) = delete;
    ScopedComInit &operator=(const ScopedComInit &) = delete;
};

inline std::wstring expand_env_wstring(const std::wstring &src)
{
    if (src.empty() || src.find(L'%') == std::wstring::npos) {
        return src;
    }
    const DWORD needed = ExpandEnvironmentStringsW(src.c_str(), nullptr, 0);
    if (needed == 0) {
        return src;
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    const DWORD written = ExpandEnvironmentStringsW(src.c_str(), out.data(), needed);
    if (written == 0 || written > needed) {
        return src;
    }
    while (!out.empty() && out.back() == L'\0') {
        out.pop_back();
    }
    return out;
}

inline bool is_token_elevated(HANDLE token)
{
    if (token == nullptr) {
        return false;
    }

    TOKEN_ELEVATION elev{};
    DWORD ret_len = 0;
    if (!GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &ret_len) || elev.TokenIsElevated == 0) {
        return false;
    }

    DWORD il_size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &il_size);
    if (il_size < sizeof(TOKEN_MANDATORY_LABEL)) {
        return false;
    }
    std::vector<uint8_t> il_buf(il_size);
    if (!GetTokenInformation(token, TokenIntegrityLevel, il_buf.data(), il_size, &il_size)) {
        return false;
    }
    const auto *tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(il_buf.data());
    if (tml->Label.Sid == nullptr || !IsValidSid(tml->Label.Sid)) {
        return false;
    }
    const PUCHAR sub_count_ptr = GetSidSubAuthorityCount(tml->Label.Sid);
    if (sub_count_ptr == nullptr || *sub_count_ptr == 0) {
        return false;
    }
    const DWORD il_rid = *GetSidSubAuthority(tml->Label.Sid, static_cast<DWORD>(*sub_count_ptr - 1));
    if (il_rid < SECURITY_MANDATORY_HIGH_RID) {
        return false;
    }

    HANDLE imp_token = nullptr;
    if (!DuplicateToken(token, SecurityImpersonation, &imp_token)) {
        return false;
    }
    SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
    PSID admin_sid = nullptr;
    BOOL is_admin = FALSE;
    BOOL checked = FALSE;
    if (AllocateAndInitializeSid(&nt_authority,
                                 2,
                                 SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS,
                                 0,
                                 0,
                                 0,
                                 0,
                                 0,
                                 0,
                                 &admin_sid)) {
        checked = CheckTokenMembership(imp_token, admin_sid, &is_admin);
        FreeSid(admin_sid);
    }
    CloseHandle(imp_token);
    return checked != FALSE && is_admin != FALSE;
}

inline bool is_process_elevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token)) {
        return false;
    }
    const bool elevated = is_token_elevated(token);
    CloseHandle(token);
    return elevated;
}

inline bool query_system_dark_mode()
{
    DWORD use_light = 0;
    DWORD data_size = sizeof(use_light);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &use_light,
        &data_size);
    if (status == ERROR_SUCCESS) {
        return use_light == 0;
    }
    return true;
}

inline std::wstring trim_path_input(std::wstring s)
{
    const auto is_space_or_quote = [](wchar_t ch) {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'"';
    };
    while (!s.empty() && is_space_or_quote(s.front())) {
        s.erase(s.begin());
    }
    while (!s.empty() && is_space_or_quote(s.back())) {
        s.pop_back();
    }
    return s;
}

inline std::wstring normalize_lower_dir_prefix(const fs::path &target_dir)
{
    std::error_code ec;
    fs::path norm_dir = fs::weakly_canonical(target_dir, ec);
    if (ec || norm_dir.empty()) {
        norm_dir = target_dir.lexically_normal();
    }
    std::wstring prefix = norm_dir.wstring();
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/') {
        prefix.push_back(L'\\');
    }
    for (wchar_t &c : prefix) {
        if (c == L'/') {
            c = L'\\';
        }
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return prefix;
}

inline bool is_path_under_user_profile(const fs::path &target_dir)
{
    PWSTR profile_dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile_dir)) || profile_dir == nullptr) {
        return false;
    }
    const fs::path prof(profile_dir);
    CoTaskMemFree(profile_dir);

    const std::wstring prof_prefix = normalize_lower_dir_prefix(prof);
    const std::wstring target_norm = normalize_lower_dir_prefix(target_dir);
    return !prof_prefix.empty() && target_norm.size() >= prof_prefix.size()
        && target_norm.compare(0, prof_prefix.size(), prof_prefix) == 0;
}

// 关闭正在从目标目录运行的客户端进程，避免覆盖或卸载时文件被锁定
inline void stop_running_processes_in_dir(const fs::path &target_dir, DWORD ignore_pid = 0)
{
    const std::wstring prefix = normalize_lower_dir_prefix(target_dir);
    if (prefix.empty()) {
        return;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }

    const DWORD self_pid = GetCurrentProcessId();
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    std::vector<HANDLE> to_wait;

    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == self_pid
                || (ignore_pid != 0 && pe.th32ProcessID == ignore_pid)) {
                continue;
            }
            HANDLE proc = OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (proc == nullptr) {
                continue;
            }
            wchar_t img_buf[2048]{};
            DWORD img_len = static_cast<DWORD>(std::size(img_buf));
            if (QueryFullProcessImageNameW(proc, 0, img_buf, &img_len) && img_len > 0) {
                std::wstring img(img_buf, img_len);
                for (wchar_t &c : img) {
                    if (c == L'/') {
                        c = L'\\';
                    }
                    c = static_cast<wchar_t>(std::towlower(c));
                }
                if (img.size() > prefix.size() && img.compare(0, prefix.size(), prefix) == 0) {
                    TerminateProcess(proc, 0);
                    to_wait.push_back(proc);
                    continue;
                }
            }
            CloseHandle(proc);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    for (HANDLE proc : to_wait) {
        WaitForSingleObject(proc, 2500);
        CloseHandle(proc);
    }
}

inline UINT query_monitor_dpi(HMONITOR mon)
{
    UINT init_dpi = GetDpiForSystem();
    if (init_dpi == 0) {
        init_dpi = 96;
    }
    if (HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
        auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        UINT mon_dpi_x = init_dpi;
        UINT mon_dpi_y = init_dpi;
        if (fn != nullptr && SUCCEEDED(fn(mon, 0, &mon_dpi_x, &mon_dpi_y)) && mon_dpi_x > 0) {
            init_dpi = mon_dpi_x;
        }
        FreeLibrary(shcore);
    }
    return init_dpi;
}

inline ComPtr<ID2D1PathGeometry> build_svg_path_geometry(ID2D1Factory *factory, const char *svg_d)
{
    if (factory == nullptr || svg_d == nullptr) {
        return nullptr;
    }
    ComPtr<ID2D1PathGeometry> geom;
    if (FAILED(factory->CreatePathGeometry(&geom))) {
        return nullptr;
    }
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geom->Open(&sink))) {
        return nullptr;
    }
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);

    const char *p = svg_d;
    const auto skip_sep = [&]() {
        while (*p != '\0' && (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n')) {
            ++p;
        }
    };
    const auto read_float = [&](float &val) -> bool {
        skip_sep();
        if (*p == '\0') {
            return false;
        }
        char *end = nullptr;
        val = std::strtof(p, &end);
        if (end == p) {
            return false;
        }
        p = end;
        return true;
    };

    D2D1_POINT_2F cur{0.0f, 0.0f};
    D2D1_POINT_2F sub_start{0.0f, 0.0f};
    bool in_figure = false;
    char cmd = '\0';

    while (true) {
        skip_sep();
        if (*p == '\0') {
            break;
        }
        if (std::isalpha(static_cast<unsigned char>(*p))) {
            cmd = *p++;
        }
        if (cmd == 'M') {
            float x = 0.0f;
            float y = 0.0f;
            if (!read_float(x) || !read_float(y)) {
                break;
            }
            if (in_figure) {
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            cur = D2D1::Point2F(x, y);
            sub_start = cur;
            sink->BeginFigure(cur, D2D1_FIGURE_BEGIN_FILLED);
            in_figure = true;
            cmd = 'L';
        } else if (cmd == 'L') {
            float x = 0.0f;
            float y = 0.0f;
            if (!read_float(x) || !read_float(y)) {
                break;
            }
            cur = D2D1::Point2F(x, y);
            sink->AddLine(cur);
        } else if (cmd == 'H') {
            float x = 0.0f;
            if (!read_float(x)) {
                break;
            }
            cur.x = x;
            sink->AddLine(cur);
        } else if (cmd == 'V') {
            float y = 0.0f;
            if (!read_float(y)) {
                break;
            }
            cur.y = y;
            sink->AddLine(cur);
        } else if (cmd == 'C') {
            float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f, x = 0.0f, y = 0.0f;
            if (!read_float(x1) || !read_float(y1) || !read_float(x2) || !read_float(y2)
                || !read_float(x) || !read_float(y)) {
                break;
            }
            cur = D2D1::Point2F(x, y);
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), cur));
        } else if (cmd == 'Z' || cmd == 'z') {
            if (in_figure) {
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                in_figure = false;
                cur = sub_start;
            }
            cmd = '\0';
        } else {
            break;
        }
    }

    if (in_figure) {
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
    }
    if (FAILED(sink->Close())) {
        return nullptr;
    }
    return geom;
}

inline ComPtr<ID2D1Bitmap> load_png_resource_bitmap(HINSTANCE hinst,
                                                    int res_id,
                                                    IWICImagingFactory *wic,
                                                    ID2D1RenderTarget *rt,
                                                    UINT target_px,
                                                    float dpi)
{
    if (wic == nullptr || rt == nullptr || target_px == 0) {
        return nullptr;
    }
    HRSRC res = FindResourceW(hinst, MAKEINTRESOURCEW(res_id), RT_RCDATA);
    if (res == nullptr) {
        return nullptr;
    }
    HGLOBAL loaded = LoadResource(hinst, res);
    if (loaded == nullptr) {
        return nullptr;
    }
    const void *res_data = LockResource(loaded);
    const DWORD res_size = SizeofResource(hinst, res);
    if (res_data == nullptr || res_size == 0) {
        return nullptr;
    }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) {
        return nullptr;
    }
    if (FAILED(stream->InitializeFromMemory(
            const_cast<BYTE *>(static_cast<const BYTE *>(res_data)), res_size))) {
        return nullptr;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return nullptr;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return nullptr;
    }
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler))) {
        return nullptr;
    }
    if (FAILED(scaler->Initialize(
            frame.Get(), target_px, target_px, WICBitmapInterpolationModeHighQualityCubic))) {
        return nullptr;
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) {
        return nullptr;
    }
    if (FAILED(converter->Initialize(scaler.Get(),
                                     GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone,
                                     nullptr,
                                     0.0,
                                     WICBitmapPaletteTypeMedianCut))) {
        return nullptr;
    }

    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt->CreateBitmapFromWicBitmap(converter.Get(), &props, &bmp))) {
        return nullptr;
    }
    return bmp;
}

inline D2D1_COLOR_F hex_color(uint32_t rgb, float alpha = 1.0f) noexcept
{
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16u) & 0xFFu) / 255.0f,
        static_cast<float>((rgb >> 8u) & 0xFFu) / 255.0f,
        static_cast<float>(rgb & 0xFFu) / 255.0f,
        alpha);
}

inline COLORREF hex_colorref(uint32_t rgb) noexcept
{
    return RGB((rgb >> 16u) & 0xFFu, (rgb >> 8u) & 0xFFu, rgb & 0xFFu);
}

inline bool point_in_rect(D2D1_POINT_2F pt, const D2D1_RECT_F &rc) noexcept
{
    return pt.x >= rc.left && pt.x <= rc.right && pt.y >= rc.top && pt.y <= rc.bottom;
}

struct ThemePalette {
    uint32_t bg_top;
    uint32_t bg_bottom;
    uint32_t window_border;
    uint32_t text_primary;
    uint32_t text_muted;
    uint32_t accent;
    uint32_t accent_hover;
    uint32_t accent_down;
    uint32_t input_bg;
    uint32_t input_border;
    uint32_t sec_btn_bg;
    uint32_t sec_btn_hover;
    uint32_t sec_btn_down;
    uint32_t sec_btn_border;
    uint32_t progress_track;
    uint32_t progress_fill_end;
    uint32_t success_text;
    uint32_t error_text;
    float chrome_hover_alpha;
    float chrome_down_alpha;
};

inline ThemePalette make_palette(bool dark) noexcept
{
    if (dark) {
        return ThemePalette{
            0x15171Eu, // bg_top
            0x0F1015u, // bg_bottom
            0x282B36u, // window_border
            0xF2F3F6u, // text_primary
            0x9CA0AEu, // text_muted
            0x2563EBu, // accent
            0x3B82F6u, // accent_hover
            0x1D4ED8u, // accent_down
            0x1A1C23u, // input_bg
            0x2D303Du, // input_border
            0x21232Cu, // sec_btn_bg
            0x2B2E3Au, // sec_btn_hover
            0x1A1C24u, // sec_btn_down
            0x323644u, // sec_btn_border
            0x232630u, // progress_track
            0x56A0FFu, // progress_fill_end
            0x67DA96u, // success_text
            0xFF7B72u, // error_text
            0.09f,
            0.16f,
        };
    }
    return ThemePalette{
        0xFFFFFFu, // bg_top
        0xF4F6FAu, // bg_bottom
        0xD7DCE6u, // window_border
        0x1E232Bu, // text_primary
        0x5E6673u, // text_muted
        0x2563EBu, // accent
        0x3B82F6u, // accent_hover
        0x1D4ED8u, // accent_down
        0xEFF2F7u, // input_bg
        0xCFD6E2u, // input_border
        0xEEF1F6u, // sec_btn_bg
        0xE3E7F0u, // sec_btn_hover
        0xD7DCE7u, // sec_btn_down
        0xCBD2DFu, // sec_btn_border
        0xDFE4EEu, // progress_track
        0x3B82F6u, // progress_fill_end
        0x167642u, // success_text
        0xC9372Cu, // error_text
        0.06f,
        0.12f,
    };
}

} // namespace pf::ui
