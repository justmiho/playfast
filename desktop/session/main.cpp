// playfast session：远程控制会话角色模块。
//
// 用法：playfast session --host <主机[:端口]> --code <8位校验码> [--id <设备ID>] [--fingerprint <证书指纹>]
//                        [--codec auto|h264|hevc|av1] [--chroma 420|444|444-strict|--444] [--bitrate <kbps>]
//                        [--audio|--no-audio] [--duration <秒>] [--dump <文件.bmp>]
//       playfast session --loopback [--output <n>] [--codec auto|h264|hevc|av1] [--chroma 420|444|444-strict|--444]
//                        [--bitrate <kbps>] [--audio|--no-audio] [...]
//
// --host：连到那台机器上的 playfast host，没写端口时用默认端口；必须通过 --code 提供 8 位校验码。
// --loopback：不连别的机器。在本进程里起临时被控端，完整走一遍 QUIC 控制面和 UDP 媒体面（自动内部配对校验码）。
// --codec：默认 auto，按两端硬件编解码能力交集协商（AV1 > HEVC > H.264）；指定时强求该硬件 codec。
// --chroma：默认 420；444 表示双方硬件支持时优先走硬件 4:4:4 零色度抽样，否则自动回退硬件 4:2:0；444-strict 强求硬件 4:4:4。
// --audio / --no-audio：控制音频播放。远端连接默认开启；--loopback 默认关闭以防声学回声，加 --audio 可启用测试。
// --dump：退出前把窗口里最后画的内容存成 BMP（调试用；被控端在本机时会话窗口不让截图工具截到）。
//
// 被控端就在本机时（--loopback，或者 --host 是 127.x.x.x / localhost），窗口会自己挪到
// 没被采集的那块屏幕上（按 --output 判断是哪块），并把自己排除在采集之外，避免"镜中镜"。
//
// 会话内快捷键：
//   Ctrl+Alt+Enter  切换全屏
//   Ctrl+Alt+G      切换键盘抓取（抓取后 Alt+Tab、Win 键等系统快捷键也交给会话窗口）
//   Ctrl+Alt+R      临时释放/重新锁定游戏相对鼠标捕获（FPS/3D 游戏隐藏光标时自动启用）
//   Ctrl+Alt+M      切换远端音频静音
//   Ctrl+Alt+N      循环切换被控端显示器（多屏时生效）
//   Ctrl+Alt+1..9   直接选择被控端第 1..9 号显示器
//
// SDL3 管窗口、输入和音频播放（SDL_AudioStream）；画面由 D3D11Renderer 直接画到窗口的 HWND 上。

#include <SDL3/SDL.h>

#include "d3d11_renderer.h"
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>
#include "playfast/agent.h"
#include "playfast/builtin_server.h"
#include "playfast/client_common.h"
#include "playfast/core.h"
#include "../../core/src/win/local_host_marker.h"
#include "../launcher/credential_input.h"
#include "../launcher/session_exit.h"
#if defined(PF_VOICE_CAPTURE)
#include "voice_capture.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#  if defined(PF_SESSION_BUILDING)
#    define PF_SESSION_API __declspec(dllexport)
#  else
#    define PF_SESSION_API __declspec(dllimport)
#  endif
#else
#  define PF_SESSION_API __attribute__((visibility("default")))
#endif

namespace {

enum class AudioMode {
    auto_mode,
    force_on,
    force_off,
};

struct Options {
    std::string host;
    std::string access_code;
    std::string device_id;
    std::string cert_fingerprint;
    std::string server_address;
    std::string server_key;
    bool force_relay = false;
    bool disable_abr = false;
    std::string resolution_mode = "native";
    bool loopback = false;
    bool ui_session = false;
    bool server_key_stdin = false;
    bool use_builtin_server = false;
    bool help = false;
    bool disable_clipboard = false;
    bool grab_system_keys = true;
    AudioMode audio_mode = AudioMode::auto_mode;
    uint32_t output = 0;
    pf_codec codec = static_cast<pf_codec>(0); // 0 = 自动按两端硬件能力协商（AV1 > HEVC > H.264）
    pf_chroma chroma = PF_CHROMA_420;
    uint32_t bitrate_kbps = 0;
    uint32_t duration_s = 0; // 0 = 一直跑
    std::string dump_path;
    uintptr_t parent_hwnd = 0;
    bool has_init_rect = false;
    int init_x = 0;
    int init_y = 0;
    int init_w = 1280;
    int init_h = 720;
};

const char *codec_label(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "H.264";
    case PF_CODEC_HEVC:
        return "HEVC";
    case PF_CODEC_AV1:
        return "AV1";
    }
    return "auto";
}

bool parse_number(const char *text, unsigned long max, uint32_t &out)
{
    char *end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value > max) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

bool parse_hwnd(const char *text, uintptr_t &out)
{
    char *end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0' || value == 0) {
        return false;
    }
    out = static_cast<uintptr_t>(value);
    return true;
}

bool parse_rect(const char *text, int &x, int &y, int &w, int &h)
{
    int values[4]{};
    const char *cursor = text;
    for (int i = 0; i < 4; ++i) {
        char *end = nullptr;
        const long v = std::strtol(cursor, &end, 10);
        if (end == cursor || v < -32768 || v > 32768) {
            return false;
        }
        values[i] = static_cast<int>(v);
        cursor = end;
        if (i < 3) {
            if (*cursor != ',') {
                return false;
            }
            ++cursor;
        }
    }
    if (*cursor != '\0' || values[2] < 1 || values[3] < 1) {
        return false;
    }
    x = values[0];
    y = values[1];
    w = values[2];
    h = values[3];
    return true;
}

std::string percent_encode_token(const char *raw)
{
    if (raw == nullptr || raw[0] == '\0') {
        return {};
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(raw); *p != '\0'; ++p) {
        const unsigned char c = *p;
        if (c > 0x20u && c < 0x7Fu && c != '%') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

std::string percent_decode_token(std::string_view encoded)
{
    auto hex_nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size()) {
            const int hi = hex_nibble(encoded[i + 1]);
            const int lo = hex_nibble(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(encoded[i]);
    }
    return out;
}

// 原生 OLE IDropTarget：让嵌入式 WS_CHILD 视口（哪怕父窗口是 Qt QQuickWindow 已注册 OLE 拖拽目标）
// 以及独立会话窗口都能直接响应资源管理器文件拖拽、显示“+ 复制”光标并提取完整 UTF-8 路径。
class SessionOleDropTarget final : public IDropTarget {
public:
    using DropCallback = std::function<void(std::vector<std::string> &&paths)>;

    explicit SessionOleDropTarget(DropCallback on_drop) : on_drop_(std::move(on_drop)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1, std::memory_order_relaxed) + 1; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *data_obj, DWORD, POINTL, DWORD *effect) override
    {
        can_accept_ = has_hdrop(data_obj);
        if (effect != nullptr) {
            *effect = can_accept_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD *effect) override
    {
        if (effect != nullptr) {
            *effect = can_accept_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        can_accept_ = false;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject *data_obj, DWORD, POINTL, DWORD *effect) override
    {
        std::vector<std::string> paths;
        if (data_obj != nullptr) {
            FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM med{};
            if (SUCCEEDED(data_obj->GetData(&fmt, &med))) {
                auto hdrop = static_cast<HDROP>(med.hGlobal);
                if (hdrop != nullptr) {
                    const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
                    for (UINT i = 0; i < count && paths.size() < 512; ++i) {
                        const UINT wlen = DragQueryFileW(hdrop, i, nullptr, 0);
                        if (wlen == 0 || wlen > 4096) {
                            continue;
                        }
                        std::wstring wpath(static_cast<size_t>(wlen) + 1, L'\0');
                        const UINT got = DragQueryFileW(hdrop, i, wpath.data(), wlen + 1);
                        if (got > 0) {
                            const int ulen = WideCharToMultiByte(CP_UTF8, 0, wpath.data(), static_cast<int>(got),
                                                                 nullptr, 0, nullptr, nullptr);
                            if (ulen > 0) {
                                std::string u8(static_cast<size_t>(ulen), '\0');
                                WideCharToMultiByte(CP_UTF8, 0, wpath.data(), static_cast<int>(got), u8.data(), ulen,
                                                    nullptr, nullptr);
                                paths.push_back(std::move(u8));
                            }
                        }
                    }
                }
                ReleaseStgMedium(&med);
            }
        }
        can_accept_ = false;
        const bool accepted = !paths.empty();
        if (effect != nullptr) {
            *effect = accepted ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        }
        if (accepted && on_drop_) {
            on_drop_(std::move(paths));
        }
        return S_OK;
    }

private:
    static bool has_hdrop(IDataObject *data_obj)
    {
        if (data_obj == nullptr) {
            return false;
        }
        FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return data_obj->QueryGetData(&fmt) == S_OK;
    }

    std::atomic<ULONG> ref_{1};
    bool can_accept_ = false;
    DropCallback on_drop_;
};

struct ScopedWindowDropTarget {
    HWND hwnd = nullptr;
    bool ole_inited = false;
    bool registered = false;

    void install(HWND target_hwnd, SessionOleDropTarget::DropCallback on_drop)
    {
        hwnd = target_hwnd;
        if (hwnd == nullptr) {
            return;
        }
        const HRESULT hr = OleInitialize(nullptr);
        if (SUCCEEDED(hr)) {
            ole_inited = true;
            auto *dt = new SessionOleDropTarget(std::move(on_drop));
            if (SUCCEEDED(RegisterDragDrop(hwnd, dt))) {
                registered = true;
            }
            dt->Release();
        }
        if (!registered) {
            DragAcceptFiles(hwnd, TRUE);
        }
    }

    void uninstall()
    {
        if (registered && hwnd != nullptr && IsWindow(hwnd)) {
            RevokeDragDrop(hwnd);
        }
        registered = false;
        if (ole_inited) {
            OleUninitialize();
            ole_inited = false;
        }
        hwnd = nullptr;
    }

    ~ScopedWindowDropTarget() { uninstall(); }
};

void print_usage()
{
    std::fprintf(stderr,
                 "usage: playfast session --host <host[:port]|device_id> --code <8 alnum> [--id <device id>]\n"
                 "                        [--server <addr[:port]>] [--server-key <pfk_...> | --server-key-stdin] [--force-relay]\n"
                 "                        [--fingerprint <sha256 hex>] [--codec auto|h264|hevc|av1]\n"
                 "                        [--chroma 420|444|444-strict|--444] [--bitrate <kbps>] [--no-abr] [--native-res|--res-mode <mode>]\n"
                 "                        [--audio|--no-audio] [--no-clipboard]\n"
                 "                        [--duration <seconds>] [--dump <file.bmp>]\n"
                 "       playfast session --loopback [--output <n>] [--codec auto|h264|hevc|av1]\n"
                 "                        [--chroma 420|444|444-strict|--444] [--bitrate <kbps>] [--no-abr] [--native-res|--res-mode <mode>]\n"
                 "                        [--audio|--no-audio] [--no-clipboard] ...\n");
}

bool parse_args(int argc, char *argv[], Options &options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            options.help = true;
            print_usage();
            return true;
        }
        if (arg == "--loopback") {
            options.loopback = true;
            continue;
        }
        if (arg == "--ui-session") {
            options.ui_session = true;
            continue;
        }
        if (arg == "--server-key-stdin") {
            options.server_key_stdin = true;
            continue;
        }
        if (arg == "--builtin-server") {
            options.use_builtin_server = true;
            continue;
        }
        if (arg == "--audio") {
            options.audio_mode = AudioMode::force_on;
            continue;
        }
        if (arg == "--no-audio") {
            options.audio_mode = AudioMode::force_off;
            continue;
        }
        if (arg == "--no-clipboard") {
            options.disable_clipboard = true;
            continue;
        }
        if (arg == "--grab-syskeys") {
            options.grab_system_keys = true;
            continue;
        }
        if (arg == "--no-grab-syskeys") {
            options.grab_system_keys = false;
            continue;
        }
        if (arg == "--444") {
            options.chroma = PF_CHROMA_444;
            continue;
        }
        if (arg == "--force-relay") {
            options.force_relay = true;
            continue;
        }
        if (arg == "--no-abr") {
            options.disable_abr = true;
            continue;
        }
        if (arg == "--native-res") {
            options.resolution_mode = "native";
            continue;
        }
        if (i + 1 >= argc) {
            SDL_Log("unknown or incomplete argument: %s", argv[i]);
            return false;
        }
        const char *value = argv[++i];
        bool ok = true;
        if (arg == "--host") {
            options.host = value;
        } else if (arg == "--res-mode") {
            options.resolution_mode = pf::client::normalize_resolution_mode(value);
        } else if (arg == "--code") {
            options.access_code = value;
        } else if (arg == "--id") {
            options.device_id = value;
        } else if (arg == "--server") {
            options.server_address = value;
        } else if (arg == "--server-key") {
            options.server_key = value;
        } else if (arg == "--fingerprint") {
            options.cert_fingerprint = value;
        } else if (arg == "--dump") {
            options.dump_path = value;
        } else if (arg == "--output") {
            ok = parse_number(value, 64, options.output);
        } else if (arg == "--bitrate") {
            ok = parse_number(value, 500000, options.bitrate_kbps);
        } else if (arg == "--duration") {
            ok = parse_number(value, 86400, options.duration_s);
        } else if (arg == "--parent-hwnd") {
            ok = parse_hwnd(value, options.parent_hwnd);
        } else if (arg == "--rect") {
            ok = parse_rect(value, options.init_x, options.init_y, options.init_w, options.init_h);
            options.has_init_rect = ok;
        } else if (arg == "--codec") {
            const std::string_view codec = value;
            if (codec == "auto") {
                options.codec = static_cast<pf_codec>(0);
            } else if (codec == "h264") {
                options.codec = PF_CODEC_H264;
            } else if (codec == "hevc") {
                options.codec = PF_CODEC_HEVC;
            } else if (codec == "av1") {
                options.codec = PF_CODEC_AV1;
            } else {
                ok = false;
            }
        } else if (arg == "--chroma") {
            const std::string_view ch = value;
            if (ch == "420" || ch == "4:2:0") {
                options.chroma = PF_CHROMA_420;
            } else if (ch == "444" || ch == "4:4:4") {
                options.chroma = PF_CHROMA_444;
            } else if (ch == "444-strict" || ch == "4:4:4-strict") {
                options.chroma = PF_CHROMA_444_STRICT;
            } else {
                ok = false;
            }
        } else {
            SDL_Log("unknown argument: %s", argv[i - 1]);
            return false;
        }
        if (!ok) {
            SDL_Log("invalid value for %s: %s", argv[i - 1], value);
            return false;
        }
    }
    if (options.use_builtin_server) {
        if (options.loopback || !options.server_address.empty()) {
            SDL_Log("--builtin-server cannot be combined with --loopback or --server");
            return false;
        }
        if (!pf::has_builtin_server()) {
            SDL_Log("this build has no built-in server configured");
            return false;
        }
        options.server_address.assign(pf::builtin_server_address());
    } else if (!options.loopback && options.host.empty() && options.server_address.empty()
               && !options.device_id.empty() && pf::has_builtin_server()) {
        options.server_address.assign(pf::builtin_server_address());
    }
    if (!options.loopback && options.host.empty() && !options.server_address.empty() && !options.device_id.empty()) {
        options.host = options.device_id;
    }
    if (options.host.empty() != options.loopback) {
        print_usage();
        return false;
    }
    if (options.ui_session) {
        char line[64]{};
        if (options.loopback || !options.access_code.empty() || !std::fgets(line, sizeof(line), stdin))
            return false;
        options.access_code = std::string_view(line).substr(0, std::string_view(line).find_first_of("\r\n"));
        const bool valid_guest_code = (options.access_code.size() == 8);
        const bool valid_owner_secret =
            (options.access_code.size() == 32 && options.access_code.rfind("pfo_", 0) == 0);
        if (!valid_guest_code && !valid_owner_secret)
            return false;
    }
    if (options.server_key_stdin && (options.server_address.empty()
        || options.server_address.find('@') != std::string::npos || !pf::read_server_key(options.server_key))) {
        SDL_Log("invalid or missing server key on stdin");
        return false;
    }
    if (!options.loopback && options.access_code.empty()) {
        SDL_Log("missing required --code <8-char access code> for remote connection");
        return false;
    }
    if (options.loopback) {
        options.host = "loopback";
    }
    return true;
}

struct SdlQuitGuard {
    ~SdlQuitGuard() { SDL_Quit(); }
};

struct SessionDeleter {
    void operator()(pf_session *session) const { pf_session_destroy(session); }
};
struct WindowDeleter {
    void operator()(SDL_Window *window) const { SDL_DestroyWindow(window); }
};

struct ChildHwndGuard {
    HWND hwnd = nullptr;
    ~ChildHwndGuard()
    {
        if (hwnd != nullptr && IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
    }
};

struct EmbedAgentOut {
    uint32_t kind = 0;
    std::string json;
};

struct EmbedControlState {
    std::mutex mutex;
    HWND target_hwnd = nullptr;
    bool closing = false;
    bool has_rect = false;
    int x = 0;
    int y = 0;
    int w = 1;
    int h = 1;
    bool has_visible = false;
    bool visible = false;
    bool focus_requested = false;
    bool quit_requested = false;
    bool has_select_display = false;
    uint32_t select_display_index = 0;
    bool has_select_format = false;
    pf_codec select_format_codec = static_cast<pf_codec>(0);
    bool select_format_chroma_444 = false;
    bool has_set_res_mode = false;
    std::string set_res_mode;
    bool has_set_bitrate = false;
    uint32_t set_bitrate_kbps = 0;
    bool set_bitrate_disable_abr = false;
    bool has_set_display_mode = false;
    uint32_t set_display_mode_w = 0;
    uint32_t set_display_mode_h = 0;
    uint32_t set_display_mode_hz = 0;
    bool has_unlock_request = false;
    bool unlock_parse_failed = false;
    pf_unlock_kind unlock_kind = PF_UNLOCK_PASSWORD;
    bool unlock_send_sas = false;
    std::string unlock_secret;
    bool has_set_mute = false;
    bool mute_on = false;
    bool has_set_key_grab = false;
    bool key_grab_on = true;
    bool has_set_privacy = false;
    bool privacy_on = false;
    std::vector<std::string> pending_dropped_paths;
    bool toggle_rel_mouse = false;
    bool has_ai_mic = false;
    bool ai_mic_on = false;
    std::deque<EmbedAgentOut> ai_outbound;
};

LRESULT CALLBACK embedded_child_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
        if (GetFocus() != hwnd) {
            SetFocus(hwnd);
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

HWND create_embedded_child_hwnd(HWND parent_hwnd, int x, int y, int w, int h)
{
    static constexpr wchar_t kClassName[] = L"PlayfastEmbeddedViewport";
    const HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = embedded_child_wndproc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kClassName;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
        } else {
            return nullptr;
        }
    }
    return CreateWindowExW(0, kClassName, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_TABSTOP, x, y,
                           std::max(w, 1), std::max(h, 1), parent_hwnd, nullptr, hinst, nullptr);
}

void start_embed_stdin_reader(const std::shared_ptr<EmbedControlState> &state)
{
    std::thread([state] {
        std::string line_buf;
        char chunk[4096]{};
        auto read_line = [&](std::string &out) -> bool {
            out.clear();
            while (std::fgets(chunk, sizeof(chunk), stdin) != nullptr) {
                const size_t n = std::strlen(chunk);
                if (out.size() + n <= PF_AGENT_MAX_MESSAGE_BYTES + 32u) {
                    out.append(chunk, n);
                }
                SecureZeroMemory(chunk, sizeof(chunk));
                if (n > 0 && out.back() == '\n') {
                    return true;
                }
            }
            return !out.empty();
        };
        while (read_line(line_buf)) {
            while (!line_buf.empty() && (line_buf.back() == '\r' || line_buf.back() == '\n')) {
                line_buf.pop_back();
            }
            std::string_view line(line_buf);
            if (line.empty()) {
                continue;
            }
            HWND wake_hwnd = nullptr;
            bool stop_reading = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (state->closing) {
                    SecureZeroMemory(line_buf.data(), line_buf.size());
                    return;
                }
                wake_hwnd = state->target_hwnd;
                if (line.rfind("AI_WS ", 0) == 0) {
                    state->ai_outbound.push_back({PF_AGENT_MSG_WS_JSON, std::string(line.substr(6))});
                } else if (line.rfind("AI_RPC ", 0) == 0) {
                    state->ai_outbound.push_back({PF_AGENT_MSG_RPC_REQUEST, std::string(line.substr(7))});
                } else if (line == "AI_MIC 1") {
                    state->ai_mic_on = true;
                    state->has_ai_mic = true;
                } else if (line == "AI_MIC 0") {
                    state->ai_mic_on = false;
                    state->has_ai_mic = true;
                } else if (line.rfind("RECT ", 0) == 0) {
                    int x = 0;
                    int y = 0;
                    int w = 0;
                    int h = 0;
                    if (sscanf_s(line_buf.c_str() + 5, "%d %d %d %d", &x, &y, &w, &h) == 4 && w >= 1 && h >= 1) {
                        state->x = x;
                        state->y = y;
                        state->w = w;
                        state->h = h;
                        state->has_rect = true;
                    }
                } else if (line == "SHOW") {
                    state->visible = true;
                    state->has_visible = true;
                } else if (line == "HIDE") {
                    state->visible = false;
                    state->has_visible = true;
                } else if (line == "FOCUS") {
                    state->focus_requested = true;
                } else if (line.rfind("SELECT_DISPLAY ", 0) == 0) {
                    unsigned int disp = 0;
                    if (sscanf_s(line_buf.c_str() + 15, "%u", &disp) == 1 && disp < PF_MAX_DISPLAYS) {
                        state->select_display_index = disp;
                        state->has_select_display = true;
                    }
                } else if (line.rfind("SELECT_FORMAT ", 0) == 0) {
                    unsigned int codec_val = 0;
                    unsigned int chroma_val = 0;
                    if (sscanf_s(line_buf.c_str() + 14, "%u %u", &codec_val, &chroma_val) == 2
                        && (codec_val == PF_CODEC_H264 || codec_val == PF_CODEC_HEVC || codec_val == PF_CODEC_AV1)
                        && chroma_val <= 1u) {
                        state->select_format_codec = static_cast<pf_codec>(codec_val);
                        state->select_format_chroma_444 = chroma_val != 0;
                        state->has_select_format = true;
                    }
                } else if (line.rfind("SET_RES_MODE ", 0) == 0) {
                    state->set_res_mode = pf::client::normalize_resolution_mode(line.substr(13));
                    state->has_set_res_mode = true;
                } else if (line.rfind("SET_BITRATE ", 0) == 0) {
                    unsigned int kbps = 0;
                    unsigned int fixed = 0;
                    if (sscanf_s(line_buf.c_str() + 12, "%u %u", &kbps, &fixed) == 2 && fixed <= 1u) {
                        state->set_bitrate_kbps = kbps;
                        state->set_bitrate_disable_abr = (fixed != 0);
                        state->has_set_bitrate = true;
                    }
                } else if (line.rfind("SET_DISPLAY_MODE ", 0) == 0) {
                    unsigned int mw = 0;
                    unsigned int mh = 0;
                    unsigned int mhz = 0;
                    if (sscanf_s(line_buf.c_str() + 17, "%u %u %u", &mw, &mh, &mhz) == 3 && ((mw == 0) == (mh == 0))) {
                        state->set_display_mode_w = mw;
                        state->set_display_mode_h = mh;
                        state->set_display_mode_hz = mhz;
                        state->has_set_display_mode = true;
                    }
                } else if (line == "UNLOCK" || line.rfind("UNLOCK ", 0) == 0) {
                    // 格式：UNLOCK <kind:0|1> <send_sas:0|1> <hex_secret_or_dash>
                    bool parsed_ok = false;
                    if (line.size() > 7) {
                        std::string_view rest = line.substr(7);
                        const size_t sp1 = rest.find(' ');
                        const size_t sp2 = (sp1 != std::string_view::npos) ? rest.find(' ', sp1 + 1) : std::string_view::npos;
                        if (sp1 != std::string_view::npos && sp2 != std::string_view::npos) {
                            const std::string_view kstr = rest.substr(0, sp1);
                            const std::string_view sstr = rest.substr(sp1 + 1, sp2 - sp1 - 1);
                            const std::string_view hex = rest.substr(sp2 + 1);
                            const bool kind_ok = (kstr == "0" || kstr == "1");
                            const bool sas_ok = (sstr == "0" || sstr == "1");
                            if (kind_ok && sas_ok) {
                                auto hex_val = [](char c) -> int {
                                    if (c >= '0' && c <= '9') return c - '0';
                                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                                    return -1;
                                };
                                std::string decoded;
                                bool hex_ok = true;
                                if (hex != "-") {
                                    if ((hex.size() % 2) != 0 || (hex.size() / 2) > PF_MAX_UNLOCK_SECRET_BYTES) {
                                        hex_ok = false;
                                    } else {
                                        decoded.reserve(hex.size() / 2);
                                        for (size_t i = 0; i < hex.size(); i += 2) {
                                            const int hi = hex_val(hex[i]);
                                            const int lo = hex_val(hex[i + 1]);
                                            if (hi < 0 || lo < 0) {
                                                hex_ok = false;
                                                break;
                                            }
                                            decoded.push_back(static_cast<char>((hi << 4) | lo));
                                        }
                                    }
                                }
                                if (hex_ok && (!decoded.empty() || sstr == "1")) {
                                    if (!state->unlock_secret.empty()) {
                                        SecureZeroMemory(state->unlock_secret.data(), state->unlock_secret.size());
                                    }
                                    state->unlock_kind = (kstr == "1") ? PF_UNLOCK_PIN : PF_UNLOCK_PASSWORD;
                                    state->unlock_send_sas = (sstr == "1");
                                    state->unlock_secret = std::move(decoded);
                                    state->has_unlock_request = true;
                                    parsed_ok = true;
                                } else if (!decoded.empty()) {
                                    SecureZeroMemory(decoded.data(), decoded.size());
                                }
                            }
                        }
                    }
                    if (!parsed_ok) {
                        state->unlock_parse_failed = true;
                    }
                } else if (line == "SET_MUTE 1" || line == "SET_MUTE 0") {
                    state->mute_on = (line.back() == '1');
                    state->has_set_mute = true;
                } else if (line == "SET_KEY_GRAB 1" || line == "SET_KEY_GRAB 0") {
                    state->key_grab_on = (line.back() == '1');
                    state->has_set_key_grab = true;
                } else if (line == "SET_PRIVACY 1" || line == "SET_PRIVACY 0") {
                    state->privacy_on = (line.back() == '1');
                    state->has_set_privacy = true;
                } else if (line.rfind("DROP_FILES ", 0) == 0) {
                    std::string_view rest = line.substr(11);
                    size_t pos = 0;
                    while (pos < rest.size() && state->pending_dropped_paths.size() < 512) {
                        while (pos < rest.size() && rest[pos] == ' ') {
                            ++pos;
                        }
                        if (pos >= rest.size()) {
                            break;
                        }
                        size_t next_sp = rest.find(' ', pos);
                        if (next_sp == std::string_view::npos) {
                            next_sp = rest.size();
                        }
                        std::string decoded = percent_decode_token(rest.substr(pos, next_sp - pos));
                        if (!decoded.empty()) {
                            state->pending_dropped_paths.push_back(std::move(decoded));
                        }
                        pos = next_sp + 1;
                    }
                } else if (line == "TOGGLE_REL_MOUSE") {
                    state->toggle_rel_mouse = true;
                } else if (line == "QUIT") {
                    state->quit_requested = true;
                    stop_reading = true;
                }
            }
            SecureZeroMemory(line_buf.data(), line_buf.size());
            line_buf.clear();
            if (wake_hwnd != nullptr) {
                PostMessageW(wake_hwnd, WM_NULL, 0, 0);
            }
            if (stop_reading) {
                return;
            }
        }
        // 父进程关闭 stdin 管道（退出或异常崩溃）时自动退出会话，避免孤儿进程残留。
        HWND wake_hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->closing) {
                return;
            }
            state->quit_requested = true;
            wake_hwnd = state->target_hwnd;
        }
        if (wake_hwnd != nullptr) {
            PostMessageW(wake_hwnd, WM_NULL, 0, 0);
        }
    }).detach();
}

// SDL3 实时音频输出（48 kHz 立体声 Float32）。
// 必须在 pf_session 之后声明，确保析构时先通过 SDL_DestroyAudioStream 停止音频回调线程，再销毁 session。
class AudioOutput {
public:
    ~AudioOutput() { stop(); }

    bool start(pf_session *session, bool start_muted)
    {
        stop();
        if (session == nullptr) {
            return false;
        }
        session_ = session;
        muted_.store(start_muted, std::memory_order_relaxed);

        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_F32;
        spec.channels = static_cast<int>(PF_AUDIO_CHANNELS);
        spec.freq = static_cast<int>(PF_AUDIO_SAMPLE_RATE);

        stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &AudioOutput::callback, this);
        if (stream_ == nullptr) {
            SDL_Log("audio playback unavailable: %s", SDL_GetError());
            session_ = nullptr;
            return false;
        }
        if (!SDL_ResumeAudioStreamDevice(stream_)) {
            SDL_Log("SDL_ResumeAudioStreamDevice failed: %s", SDL_GetError());
            stop();
            return false;
        }
        return true;
    }

    void stop()
    {
        if (stream_ != nullptr) {
            SDL_DestroyAudioStream(stream_);
            stream_ = nullptr;
        }
        session_ = nullptr;
    }

    bool active() const { return stream_ != nullptr; }

    bool muted() const { return muted_.load(std::memory_order_relaxed); }

    void set_muted(bool mute) { muted_.store(mute, std::memory_order_relaxed); }

    bool toggle_mute()
    {
        const bool next = !muted_.load(std::memory_order_relaxed);
        muted_.store(next, std::memory_order_relaxed);
        return next;
    }

private:
    static constexpr uint32_t kChunkFrames = 2048;

    static void SDLCALL callback(void *userdata, SDL_AudioStream *stream, int additional_amount, int /*total_amount*/)
    {
        auto *self = static_cast<AudioOutput *>(userdata);
        if (self == nullptr || self->session_ == nullptr || additional_amount <= 0) {
            return;
        }
        constexpr uint32_t kBytesPerFrame = PF_AUDIO_CHANNELS * sizeof(float);
        uint32_t remaining = (static_cast<uint32_t>(additional_amount) + kBytesPerFrame - 1u) / kBytesPerFrame;
        const bool muted = self->muted_.load(std::memory_order_relaxed);

        while (remaining > 0) {
            const uint32_t want = std::min(remaining, kChunkFrames);
            uint32_t got = 0;
            // 静音时仍照常拉取以保持抖动缓冲实时消耗，取消静音时不会听到积压延迟。
            const pf_result r = pf_session_read_audio(self->session_, self->scratch_.data(), want, &got);
            if (r != PF_OK || got > want) {
                got = 0;
            }
            if (muted) {
                std::fill_n(self->scratch_.data(), static_cast<size_t>(want) * PF_AUDIO_CHANNELS, 0.0f);
            } else if (got < want) {
                std::fill_n(self->scratch_.data() + static_cast<size_t>(got) * PF_AUDIO_CHANNELS,
                            static_cast<size_t>(want - got) * PF_AUDIO_CHANNELS, 0.0f);
            }
            SDL_PutAudioStreamData(stream, self->scratch_.data(), static_cast<int>(want * kBytesPerFrame));
            remaining -= want;
        }
    }

    pf_session *session_ = nullptr;
    SDL_AudioStream *stream_ = nullptr;
    std::atomic<bool> muted_{false};
    std::array<float, static_cast<size_t>(kChunkFrames) * PF_AUDIO_CHANNELS> scratch_{};
};

// 控制端本地硬件光标与游戏相对鼠标模式管理器：
//   1. 接收被控端经 QUIC 下发的远端光标形状/热点/可见性/相对模式状态，在视口内零延迟渲染 SDL3 彩色硬件光标，
//      并通过 Win32 WM_SETCURSOR 子类拦截兜底隐藏（解决嵌入式 WS_CHILD 窗口下系统反复闪现默认箭头的问题）。
//   2. 当远端游戏（如 PUBG 等 FPS/3D 游戏）隐藏或锁定系统光标时（shape.relative_mode != 0），
//      自动开启 Win32 原生 Raw Input 鼠标采集 + 窗口安全内区 1x1 ClipCursor 居中锁定：
//        - 彻底隐藏本地鼠标且永不碰触屏幕/窗口边缘，视角上下左右 360° 无限转动；
//        - 锁定点远离屏幕顶部，全屏状态下绝不会误触发顶部悬浮工具栏；
//        - 远端恢复光标（如按 Tab/Esc/M）、失焦（Alt+Tab/Win）、视口隐藏或按 Ctrl+Alt+R 时立即释放锁定；
//        - 手动释放或失焦后再次点击远程画面可无缝重新进入锁定，并自动吞掉该次回焦点击防止误开枪。
class LocalCursorController {
public:
    ~LocalCursorController() { reset(); }

    void attach(HWND hwnd, HWND parent_hwnd, bool embedded, std::function<void(bool)> on_lock_changed)
    {
        detach_subclass();
        hwnd_ = hwnd;
        parent_hwnd_ = parent_hwnd;
        embedded_ = embedded;
        on_lock_changed_ = std::move(on_lock_changed);
        if (hwnd_ != nullptr) {
            if (SetWindowSubclass(hwnd_, &LocalCursorController::subclass_proc, kSubclassId,
                                  reinterpret_cast<DWORD_PTR>(this))
                != FALSE) {
                subclass_installed_ = true;
            }
        }
    }

    void poll(pf_session *session)
    {
        if (session == nullptr) {
            return;
        }
        pf_cursor_shape shape{};
        pf_result r = pf_session_poll_cursor(session, last_serial_, &shape, rgba_buf_.data(), rgba_buf_.size());
        if (r == PF_NO_FRAME) {
            return;
        }
        if (r == PF_ERR_OUT_OF_MEMORY && shape.has_shape != 0 && shape.width > 0 && shape.height > 0
            && shape.width <= PF_MAX_CURSOR_DIMENSION && shape.height <= PF_MAX_CURSOR_DIMENSION) {
            rgba_buf_.resize(static_cast<size_t>(shape.width) * shape.height * 4u);
            r = pf_session_poll_cursor(session, last_serial_, &shape, rgba_buf_.data(), rgba_buf_.size());
        }
        if (r != PF_OK) {
            return;
        }
        last_serial_ = shape.serial;

        SDL_Cursor *next_cursor = nullptr;
        const size_t need_bytes = static_cast<size_t>(shape.width) * shape.height * 4u;
        if (shape.visible != 0 && shape.has_shape != 0 && shape.width > 0 && shape.height > 0
            && shape.width <= PF_MAX_CURSOR_DIMENSION && shape.height <= PF_MAX_CURSOR_DIMENSION
            && rgba_buf_.size() >= need_bytes) {
            SDL_Surface *surface = SDL_CreateSurfaceFrom(static_cast<int>(shape.width), static_cast<int>(shape.height),
                                                         SDL_PIXELFORMAT_RGBA32, rgba_buf_.data(),
                                                         static_cast<int>(shape.width * 4u));
            if (surface != nullptr) {
                const int hot_x =
                    static_cast<int>(std::min<uint32_t>(shape.hotspot_x, shape.width > 0 ? shape.width - 1u : 0u));
                const int hot_y =
                    static_cast<int>(std::min<uint32_t>(shape.hotspot_y, shape.height > 0 ? shape.height - 1u : 0u));
                next_cursor = SDL_CreateColorCursor(surface, hot_x, hot_y);
                SDL_DestroySurface(surface);
                if (next_cursor == nullptr) {
                    SDL_Log("cursor: SDL_CreateColorCursor failed (%s)", SDL_GetError());
                }
            } else {
                SDL_Log("cursor: SDL_CreateSurfaceFrom failed (%s)", SDL_GetError());
            }
        }

        // 先切到默认光标再销毁旧句柄，避免操作系统短暂持有已释放光标指针。
        if (remote_cursor_ != nullptr && using_remote_cursor_) {
            SDL_SetCursor(SDL_GetDefaultCursor());
            using_remote_cursor_ = false;
        }
        if (remote_cursor_ != nullptr) {
            SDL_DestroyCursor(remote_cursor_);
            remote_cursor_ = nullptr;
        }
        remote_cursor_ = next_cursor;
        const bool was_relative = remote_relative_;
        has_remote_state_ = true;
        remote_visible_ = shape.visible != 0;
        remote_relative_ = shape.relative_mode != 0;
        // 当远端游戏切回显示光标（如 PUBG 打开背包/菜单/地图）时清除临时暂停状态，
        // 这样下次关闭菜单回到游戏视角时能无缝自动重新锁定。
        if (was_relative && !remote_relative_) {
            user_paused_relative_ = false;
        }
        sync_state();
    }

    void set_in_viewport(bool inside)
    {
        if (relative_active_) {
            in_viewport_ = true;
            return;
        }
        if (in_viewport_ == inside) {
            return;
        }
        in_viewport_ = inside;
        sync_state();
    }

    void sync_state()
    {
        const bool focused = is_window_focused();
        const bool want_relative =
            has_remote_state_ && remote_relative_ && focused && !user_paused_relative_ && (relative_active_ || in_viewport_);

        if (want_relative && !relative_active_) {
            engage_relative();
        } else if (!want_relative && relative_active_) {
            disengage_relative();
        } else if (relative_active_) {
            RECT cur_clip{};
            if (GetClipCursor(&cur_clip) == FALSE || cur_clip.left != clip_rect_.left || cur_clip.top != clip_rect_.top
                || cur_clip.right != clip_rect_.right || cur_clip.bottom != clip_rect_.bottom) {
                apply_clip_rect();
            }
        }
        apply_cursor_visual();
    }

    void on_window_rect_changed()
    {
        if (relative_active_) {
            apply_clip_rect();
        }
    }

    void on_focus_lost()
    {
        disengage_relative();
        in_viewport_ = false;
        apply_cursor_visual();
    }

    // 主动请求切换被控端显示器时立即解除旧屏幕的相对鼠标锁定并恢复本地光标显示，
    // 防止旧屏的锁定/隐藏状态残留到新屏幕上，随后由新屏下发的光标快照精确接管。
    void on_display_switch_requested()
    {
        user_paused_relative_ = false;
        remote_relative_ = false;
        remote_visible_ = true;
        disengage_relative();
        apply_cursor_visual();
    }

    void toggle_user_pause()
    {
        if (relative_active_) {
            user_paused_relative_ = true;
            disengage_relative();
            apply_cursor_visual();
            SDL_Log("cursor: relative mouse lock released (Ctrl+Alt+R); click remote screen to re-lock");
        } else if (has_remote_state_ && remote_relative_) {
            user_paused_relative_ = false;
            in_viewport_ = true;
            sync_state();
        }
    }

    // 处于远端相对模式但尚未锁定（例如刚失焦切回或按 Ctrl+Alt+R 释放后）时，
    // 用户点击远程画面会立刻重新锁定并返回 true，由调用方吞掉该次回焦点击以免在游戏中误触发动作。
    bool on_viewport_mouse_down(bool inside)
    {
        if (!inside || !has_remote_state_ || !remote_relative_ || relative_active_) {
            return false;
        }
        user_paused_relative_ = false;
        in_viewport_ = true;
        sync_state();
        return relative_active_;
    }

    bool relative_active() const { return relative_active_; }
    bool remote_relative() const { return has_remote_state_ && remote_relative_; }

    bool consume_relative_delta(float &dx, float &dy)
    {
        if (pending_dx_ == 0.0 && pending_dy_ == 0.0) {
            dx = 0.0f;
            dy = 0.0f;
            return false;
        }
        dx = static_cast<float>(pending_dx_);
        dy = static_cast<float>(pending_dy_);
        pending_dx_ = 0.0;
        pending_dy_ = 0.0;
        return true;
    }

    void reset()
    {
        disengage_relative();
        hide_cursor_win32_.store(false, std::memory_order_release);
        if (using_remote_cursor_) {
            SDL_SetCursor(SDL_GetDefaultCursor());
            using_remote_cursor_ = false;
        }
        if (cursor_hidden_) {
            SDL_ShowCursor();
            cursor_hidden_ = false;
        }
        if (remote_cursor_ != nullptr) {
            SDL_DestroyCursor(remote_cursor_);
            remote_cursor_ = nullptr;
        }
        detach_subclass();
        has_remote_state_ = false;
        remote_visible_ = true;
        remote_relative_ = false;
        user_paused_relative_ = false;
        in_viewport_ = false;
    }

private:
    static constexpr UINT_PTR kSubclassId = 0x50464352u; // 'PFCR'

    void detach_subclass()
    {
        if (subclass_installed_ && hwnd_ != nullptr && IsWindow(hwnd_)) {
            RemoveWindowSubclass(hwnd_, &LocalCursorController::subclass_proc, kSubclassId);
        }
        subclass_installed_ = false;
        hwnd_ = nullptr;
        parent_hwnd_ = nullptr;
    }

    bool is_window_focused() const
    {
        if (hwnd_ == nullptr || !IsWindow(hwnd_) || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) {
            return false;
        }
        if (embedded_) {
            return parent_hwnd_ != nullptr && GetForegroundWindow() == parent_hwnd_ && GetFocus() == hwnd_;
        }
        return GetForegroundWindow() == hwnd_;
    }

    bool apply_clip_rect()
    {
        if (hwnd_ == nullptr || !IsWindow(hwnd_)) {
            return false;
        }
        RECT client{};
        if (!GetClientRect(hwnd_, &client)) {
            return false;
        }
        POINT tl{client.left, client.top};
        POINT br{client.right, client.bottom};
        if (!ClientToScreen(hwnd_, &tl) || !ClientToScreen(hwnd_, &br)) {
            return false;
        }
        const LONG w = br.x - tl.x;
        const LONG h = br.y - tl.y;
        if (w < 4 || h < 4) {
            return false;
        }
        // 至少距四边内缩 16 px：既保证点击完全落在视口内，也保证全屏时绝不触碰顶部 3 px 工具栏触发区。
        const LONG inset_x = std::min<LONG>(16, w / 4);
        const LONG inset_y = std::min<LONG>(16, h / 4);
        const LONG min_x = tl.x + inset_x;
        const LONG max_x = std::max(min_x, br.x - 1 - inset_x);
        const LONG min_y = tl.y + inset_y;
        const LONG max_y = std::max(min_y, br.y - 1 - inset_y);

        POINT pin{};
        if (has_clip_rect_ && clip_rect_.left >= min_x && clip_rect_.left <= max_x && clip_rect_.top >= min_y
            && clip_rect_.top <= max_y) {
            pin.x = clip_rect_.left;
            pin.y = clip_rect_.top;
        } else {
            POINT cur{};
            if (GetCursorPos(&cur) && cur.x >= tl.x && cur.x < br.x && cur.y >= tl.y && cur.y < br.y) {
                pin.x = std::clamp(cur.x, min_x, max_x);
                pin.y = std::clamp(cur.y, min_y, max_y);
            } else {
                pin.x = tl.x + w / 2;
                pin.y = tl.y + h / 2;
            }
        }

        const RECT clip{pin.x, pin.y, pin.x + 1, pin.y + 1};
        if (ClipCursor(&clip) == FALSE) {
            return false;
        }
        clip_rect_ = clip;
        has_clip_rect_ = true;
        return true;
    }

    void engage_relative()
    {
        if (relative_active_ || hwnd_ == nullptr) {
            return;
        }
        has_clip_rect_ = false;
        if (!apply_clip_rect()) {
            return;
        }
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01; // Generic Desktop
        rid.usUsage = 0x02;     // Mouse
        // 使用 RIDEV_INPUTSINK 确保跨进程嵌入式 WS_CHILD 子窗口也能稳定收到 WM_INPUT；
        // 仅在 relative_active_ 且确认本窗口持有焦点时消费，失焦或退出相对模式时立刻 RIDEV_REMOVE。
        rid.dwFlags = RIDEV_INPUTSINK;
        rid.hwndTarget = hwnd_;
        if (RegisterRawInputDevices(&rid, 1, sizeof(rid)) == FALSE) {
            ClipCursor(nullptr);
            has_clip_rect_ = false;
            SDL_Log("cursor: RegisterRawInputDevices failed (err=%lu)", static_cast<unsigned long>(GetLastError()));
            return;
        }
        raw_input_registered_ = true;
        relative_active_ = true;
        in_viewport_ = true;
        pending_dx_ = 0.0;
        pending_dy_ = 0.0;
        has_abs_baseline_ = false;
        if (on_lock_changed_) {
            on_lock_changed_(true);
        }
        SDL_Log("cursor: entered relative mouse mode (Ctrl+Alt+R to release)");
    }

    void disengage_relative()
    {
        if (!relative_active_) {
            return;
        }
        if (raw_input_registered_) {
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01;
            rid.usUsage = 0x02;
            rid.dwFlags = RIDEV_REMOVE;
            rid.hwndTarget = nullptr;
            RegisterRawInputDevices(&rid, 1, sizeof(rid));
            raw_input_registered_ = false;
        }
        ClipCursor(nullptr);
        has_clip_rect_ = false;
        clip_rect_ = {};
        relative_active_ = false;
        pending_dx_ = 0.0;
        pending_dy_ = 0.0;
        has_abs_baseline_ = false;
        if (on_lock_changed_) {
            on_lock_changed_(false);
        }
        SDL_Log("cursor: exited relative mouse mode");
    }

    bool handle_raw_mouse_input(HRAWINPUT handle)
    {
        if (handle == nullptr) {
            return false;
        }
        alignas(RAWINPUT) uint8_t stack_buf[128];
        UINT size = sizeof(stack_buf);
        const UINT got = GetRawInputData(handle, RID_INPUT, stack_buf, &size, sizeof(RAWINPUTHEADER));
        if (got == static_cast<UINT>(-1) || got < sizeof(RAWINPUTHEADER)) {
            return false;
        }
        const auto *raw = reinterpret_cast<const RAWINPUT *>(stack_buf);
        if (raw->header.dwType != RIM_TYPEMOUSE) {
            return false;
        }
        const RAWMOUSE &ms = raw->data.mouse;
        if ((ms.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
            if (ms.lLastX != 0 || ms.lLastY != 0) {
                pending_dx_ += static_cast<double>(ms.lLastX);
                pending_dy_ += static_cast<double>(ms.lLastY);
            }
        } else {
            if (!has_abs_baseline_) {
                has_abs_baseline_ = true;
                last_abs_x_ = ms.lLastX;
                last_abs_y_ = ms.lLastY;
            } else {
                const LONG raw_dx = ms.lLastX - last_abs_x_;
                const LONG raw_dy = ms.lLastY - last_abs_y_;
                last_abs_x_ = ms.lLastX;
                last_abs_y_ = ms.lLastY;
                if (raw_dx != 0 || raw_dy != 0) {
                    pending_dx_ += static_cast<double>(raw_dx) / 32.0;
                    pending_dy_ += static_cast<double>(raw_dy) / 32.0;
                }
            }
        }
        return true;
    }

    void apply_cursor_visual()
    {
        const bool want_hidden = relative_active_ || (in_viewport_ && has_remote_state_ && !remote_visible_);
        hide_cursor_win32_.store(want_hidden, std::memory_order_release);

        if (want_hidden) {
            if (!cursor_hidden_) {
                SDL_HideCursor();
                cursor_hidden_ = true;
            }
            SetCursor(nullptr);
            return;
        }

        const bool was_hidden = cursor_hidden_;
        if (cursor_hidden_) {
            SDL_ShowCursor();
            cursor_hidden_ = false;
        }
        if (in_viewport_ && has_remote_state_ && remote_cursor_ != nullptr) {
            SDL_SetCursor(remote_cursor_);
            using_remote_cursor_ = true;
        } else if (using_remote_cursor_) {
            SDL_SetCursor(SDL_GetDefaultCursor());
            using_remote_cursor_ = false;
        }
        if (was_hidden && hwnd_ != nullptr && IsWindow(hwnd_)) {
            PostMessageW(hwnd_, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd_), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
    }

    static LRESULT CALLBACK subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR subclass_id,
                                          DWORD_PTR ref_data)
    {
        auto *self = reinterpret_cast<LocalCursorController *>(ref_data);
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, &LocalCursorController::subclass_proc, subclass_id);
            if (self != nullptr && self->hwnd_ == hwnd) {
                self->subclass_installed_ = false;
                self->hwnd_ = nullptr;
            }
            return DefSubclassProc(hwnd, msg, wp, lp);
        }

        if (self != nullptr) {
            switch (msg) {
            case WM_SETCURSOR:
                if (LOWORD(lp) == HTCLIENT && self->hide_cursor_win32_.load(std::memory_order_acquire)) {
                    SetCursor(nullptr);
                    return TRUE;
                }
                break;
            case WM_INPUT:
                if (self->relative_active_) {
                    if (!self->is_window_focused()) {
                        self->disengage_relative();
                        self->apply_cursor_visual();
                        return DefWindowProcW(hwnd, msg, wp, lp);
                    }
                    if (self->handle_raw_mouse_input(reinterpret_cast<HRAWINPUT>(lp))) {
                        return DefWindowProcW(hwnd, msg, wp, lp);
                    }
                }
                break;
            case WM_KILLFOCUS:
                if (self->relative_active_) {
                    self->disengage_relative();
                    self->apply_cursor_visual();
                }
                break;
            case WM_ACTIVATEAPP:
                if (wp == FALSE && self->relative_active_) {
                    self->disengage_relative();
                    self->apply_cursor_visual();
                }
                break;
            case WM_SIZE:
            case WM_MOVE: {
                const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
                if (self->relative_active_) {
                    self->apply_clip_rect();
                }
                return res;
            }
            default:
                break;
            }
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    HWND hwnd_ = nullptr;
    HWND parent_hwnd_ = nullptr;
    bool embedded_ = false;
    bool subclass_installed_ = false;
    std::function<void(bool)> on_lock_changed_;

    uint64_t last_serial_ = 0;
    std::vector<uint8_t> rgba_buf_ = std::vector<uint8_t>(64u * 64u * 4u);
    SDL_Cursor *remote_cursor_ = nullptr;
    bool has_remote_state_ = false;
    bool remote_visible_ = true;
    bool remote_relative_ = false;
    bool user_paused_relative_ = false;
    bool in_viewport_ = false;
    bool using_remote_cursor_ = false;
    bool cursor_hidden_ = false;
    std::atomic<bool> hide_cursor_win32_{false};

    bool relative_active_ = false;
    bool raw_input_registered_ = false;
    bool has_clip_rect_ = false;
    RECT clip_rect_{};
    double pending_dx_ = 0.0;
    double pending_dy_ = 0.0;
    bool has_abs_baseline_ = false;
    LONG last_abs_x_ = 0;
    LONG last_abs_y_ = 0;
};

std::string format_input_block_tag(const pf_session_stats &stats, bool embedded)
{
    if (stats.remote_input_blocked == 0) {
        return {};
    }
    if (stats.remote_input_block_reason == PF_INPUT_BLOCK_LOCAL_USER) {
        const uint32_t sec = std::max(1u, (stats.remote_input_block_remaining_ms + 999u) / 1000u);
        char buf[64];
        SDL_snprintf(buf, sizeof(buf), "  [LOCAL INPUT %us]", sec);
        return buf;
    }
    if (stats.remote_input_block_reason == PF_INPUT_BLOCK_VIEW_ONLY) {
        return "  [VIEW ONLY]";
    }
    if (stats.remote_input_block_reason == PF_INPUT_BLOCK_ELEVATED) {
        return embedded ? "  [管理员窗口受限 · 请在被控端开启系统服务]" : "  [ELEVATED WINDOW · ENABLE SYSTEM SERVICE]";
    }
    if (stats.remote_input_block_reason == PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE) {
        return embedded ? "  [锁屏/安全桌面受限 · 请在被控端开启系统服务]" : "  [SECURE DESKTOP · ENABLE SYSTEM SERVICE]";
    }
    return {};
}

std::string format_display_tag(const pf_session_stats &stats)
{
    if (stats.connected == 0 || stats.display_count <= 1) {
        return {};
    }
    char buf[48];
    SDL_snprintf(buf, sizeof(buf), "  [DISP %u/%u]", stats.active_display_index + 1u, stats.display_count);
    return buf;
}

bool is_hotkey_key(SDL_Keycode key)
{
    return key == SDLK_RETURN || key == SDLK_G || key == SDLK_R || key == SDLK_M || key == SDLK_N
        || (key >= SDLK_1 && key <= SDLK_9);
}

#if defined(_WIN32)
uint32_t map_win_key_to_hid_scancode(DWORD vk, DWORD scan, bool extended)
{
    if (vk == VK_LWIN) return SDL_SCANCODE_LGUI;
    if (vk == VK_RWIN) return SDL_SCANCODE_RGUI;
    if (vk == VK_PAUSE) return SDL_SCANCODE_PAUSE;

    const uint8_t sc = static_cast<uint8_t>(scan & 0xFFu);
    if (extended) {
        switch (sc) {
        case 0x1C: return SDL_SCANCODE_KP_ENTER;
        case 0x1D: return SDL_SCANCODE_RCTRL;
        case 0x35: return SDL_SCANCODE_KP_DIVIDE;
        case 0x37: return SDL_SCANCODE_PRINTSCREEN;
        case 0x38: return SDL_SCANCODE_RALT;
        case 0x45: return SDL_SCANCODE_NUMLOCKCLEAR;
        case 0x47: return SDL_SCANCODE_HOME;
        case 0x48: return SDL_SCANCODE_UP;
        case 0x49: return SDL_SCANCODE_PAGEUP;
        case 0x4B: return SDL_SCANCODE_LEFT;
        case 0x4D: return SDL_SCANCODE_RIGHT;
        case 0x4F: return SDL_SCANCODE_END;
        case 0x50: return SDL_SCANCODE_DOWN;
        case 0x51: return SDL_SCANCODE_PAGEDOWN;
        case 0x52: return SDL_SCANCODE_INSERT;
        case 0x53: return SDL_SCANCODE_DELETE;
        case 0x5B: return SDL_SCANCODE_LGUI;
        case 0x5C: return SDL_SCANCODE_RGUI;
        case 0x5D: return SDL_SCANCODE_APPLICATION;
        default: break;
        }
    }

    switch (sc) {
    case 0x01: return SDL_SCANCODE_ESCAPE;
    case 0x02: return SDL_SCANCODE_1;
    case 0x03: return SDL_SCANCODE_2;
    case 0x04: return SDL_SCANCODE_3;
    case 0x05: return SDL_SCANCODE_4;
    case 0x06: return SDL_SCANCODE_5;
    case 0x07: return SDL_SCANCODE_6;
    case 0x08: return SDL_SCANCODE_7;
    case 0x09: return SDL_SCANCODE_8;
    case 0x0A: return SDL_SCANCODE_9;
    case 0x0B: return SDL_SCANCODE_0;
    case 0x0C: return SDL_SCANCODE_MINUS;
    case 0x0D: return SDL_SCANCODE_EQUALS;
    case 0x0E: return SDL_SCANCODE_BACKSPACE;
    case 0x0F: return SDL_SCANCODE_TAB;
    case 0x10: return SDL_SCANCODE_Q;
    case 0x11: return SDL_SCANCODE_W;
    case 0x12: return SDL_SCANCODE_E;
    case 0x13: return SDL_SCANCODE_R;
    case 0x14: return SDL_SCANCODE_T;
    case 0x15: return SDL_SCANCODE_Y;
    case 0x16: return SDL_SCANCODE_U;
    case 0x17: return SDL_SCANCODE_I;
    case 0x18: return SDL_SCANCODE_O;
    case 0x19: return SDL_SCANCODE_P;
    case 0x1A: return SDL_SCANCODE_LEFTBRACKET;
    case 0x1B: return SDL_SCANCODE_RIGHTBRACKET;
    case 0x1C: return SDL_SCANCODE_RETURN;
    case 0x1D: return SDL_SCANCODE_LCTRL;
    case 0x1E: return SDL_SCANCODE_A;
    case 0x1F: return SDL_SCANCODE_S;
    case 0x20: return SDL_SCANCODE_D;
    case 0x21: return SDL_SCANCODE_F;
    case 0x22: return SDL_SCANCODE_G;
    case 0x23: return SDL_SCANCODE_H;
    case 0x24: return SDL_SCANCODE_J;
    case 0x25: return SDL_SCANCODE_K;
    case 0x26: return SDL_SCANCODE_L;
    case 0x27: return SDL_SCANCODE_SEMICOLON;
    case 0x28: return SDL_SCANCODE_APOSTROPHE;
    case 0x29: return SDL_SCANCODE_GRAVE;
    case 0x2A: return SDL_SCANCODE_LSHIFT;
    case 0x2B: return SDL_SCANCODE_BACKSLASH;
    case 0x2C: return SDL_SCANCODE_Z;
    case 0x2D: return SDL_SCANCODE_X;
    case 0x2E: return SDL_SCANCODE_C;
    case 0x2F: return SDL_SCANCODE_V;
    case 0x30: return SDL_SCANCODE_B;
    case 0x31: return SDL_SCANCODE_N;
    case 0x32: return SDL_SCANCODE_M;
    case 0x33: return SDL_SCANCODE_COMMA;
    case 0x34: return SDL_SCANCODE_PERIOD;
    case 0x35: return SDL_SCANCODE_SLASH;
    case 0x36: return SDL_SCANCODE_RSHIFT;
    case 0x37: return SDL_SCANCODE_KP_MULTIPLY;
    case 0x38: return SDL_SCANCODE_LALT;
    case 0x39: return SDL_SCANCODE_SPACE;
    case 0x3A: return SDL_SCANCODE_CAPSLOCK;
    case 0x3B: return SDL_SCANCODE_F1;
    case 0x3C: return SDL_SCANCODE_F2;
    case 0x3D: return SDL_SCANCODE_F3;
    case 0x3E: return SDL_SCANCODE_F4;
    case 0x3F: return SDL_SCANCODE_F5;
    case 0x40: return SDL_SCANCODE_F6;
    case 0x41: return SDL_SCANCODE_F7;
    case 0x42: return SDL_SCANCODE_F8;
    case 0x43: return SDL_SCANCODE_F9;
    case 0x44: return SDL_SCANCODE_F10;
    case 0x46: return SDL_SCANCODE_SCROLLLOCK;
    case 0x47: return SDL_SCANCODE_KP_7;
    case 0x48: return SDL_SCANCODE_KP_8;
    case 0x49: return SDL_SCANCODE_KP_9;
    case 0x4A: return SDL_SCANCODE_KP_MINUS;
    case 0x4B: return SDL_SCANCODE_KP_4;
    case 0x4C: return SDL_SCANCODE_KP_5;
    case 0x4D: return SDL_SCANCODE_KP_6;
    case 0x4E: return SDL_SCANCODE_KP_PLUS;
    case 0x4F: return SDL_SCANCODE_KP_1;
    case 0x50: return SDL_SCANCODE_KP_2;
    case 0x51: return SDL_SCANCODE_KP_3;
    case 0x52: return SDL_SCANCODE_KP_0;
    case 0x53: return SDL_SCANCODE_KP_PERIOD;
    case 0x56: return SDL_SCANCODE_NONUSBACKSLASH;
    case 0x57: return SDL_SCANCODE_F11;
    case 0x58: return SDL_SCANCODE_F12;
    case 0x59: return SDL_SCANCODE_KP_EQUALS;
    case 0x64: return SDL_SCANCODE_F13;
    case 0x65: return SDL_SCANCODE_F14;
    case 0x66: return SDL_SCANCODE_F15;
    default: return 0;
    }
}

// 当远控视口拥有焦点时，通过 WH_KEYBOARD_LL 拦截本机 Windows 系统级快捷键
// （左/右 Win 键、Win+组合键、Alt+Tab、Alt+Esc、Alt+Space、Alt+F4），只转发给远端电脑，
// 防止本机同时弹出开始菜单/切换窗口；保留 Playfast 自身的 Ctrl+Alt+* 控制热键与离开视口后的正常本机行为。
class SystemKeyGrabber {
public:
    struct Event {
        uint32_t scancode = 0;
        bool pressed = false;
        bool repeat = false;
    };

    ~SystemKeyGrabber() { stop(); }

    void start(HWND viewport_hwnd, HWND parent_hwnd, bool embedded, bool initial_enabled)
    {
        stop();
        viewport_hwnd_ = viewport_hwnd;
        parent_hwnd_ = parent_hwnd;
        embedded_ = embedded;
        embedded_visible_.store(!embedded, std::memory_order_relaxed);
        enabled_.store(initial_enabled, std::memory_order_relaxed);
        reset_pressed_state();
        g_instance_ = this;
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &SystemKeyGrabber::hook_proc, GetModuleHandleW(nullptr), 0);
    }

    void stop()
    {
        if (hook_ != nullptr) {
            UnhookWindowsHookEx(hook_);
            hook_ = nullptr;
        }
        if (g_instance_ == this) {
            g_instance_ = nullptr;
        }
        reset_pressed_state();
    }

    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void set_enabled(bool on)
    {
        enabled_.store(on, std::memory_order_relaxed);
    }

    void set_embedded_visible(bool visible)
    {
        embedded_visible_.store(visible, std::memory_order_relaxed);
    }

    void reset_pressed_state()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        swallowed_vks_.fill(false);
        lwin_down_ = false;
        rwin_down_ = false;
        pending_.clear();
    }

    std::vector<Event> drain_events()
    {
        std::vector<Event> out;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pending_.empty()) {
            out.swap(pending_);
        }
        return out;
    }

private:
    bool is_viewport_focused() const
    {
        if (!enabled_.load(std::memory_order_relaxed) || viewport_hwnd_ == nullptr) {
            return false;
        }
        if (embedded_) {
            if (!embedded_visible_.load(std::memory_order_relaxed) || parent_hwnd_ == nullptr) {
                return false;
            }
            return GetForegroundWindow() == parent_hwnd_ && GetFocus() == viewport_hwnd_;
        }
        return GetForegroundWindow() == viewport_hwnd_;
    }

    static LRESULT CALLBACK hook_proc(int nCode, WPARAM wparam, LPARAM lparam)
    {
        SystemKeyGrabber *self = g_instance_;
        if (nCode == HC_ACTION && self != nullptr && lparam != 0) {
            const auto *kbd = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lparam);
            if ((kbd->flags & LLKHF_INJECTED) == 0 && kbd->vkCode < 256) {
                const DWORD vk = kbd->vkCode;
                const bool is_up = (wparam == WM_KEYUP || wparam == WM_SYSKEYUP);
                const bool extended = (kbd->flags & LLKHF_EXTENDED) != 0;

                if (is_up) {
                    bool was_swallowed = false;
                    uint32_t hid = 0;
                    {
                        std::lock_guard<std::mutex> lock(self->mutex_);
                        if (vk == VK_LWIN) self->lwin_down_ = false;
                        if (vk == VK_RWIN) self->rwin_down_ = false;
                        if (self->swallowed_vks_[vk]) {
                            self->swallowed_vks_[vk] = false;
                            was_swallowed = true;
                            hid = map_win_key_to_hid_scancode(vk, kbd->scanCode, extended);
                            if (hid != 0) {
                                self->pending_.push_back({hid, false, false});
                            }
                        }
                    }
                    if (was_swallowed) {
                        return 1;
                    }
                } else if (self->is_viewport_focused()) {
                    const bool alt_down = (kbd->flags & LLKHF_ALTDOWN) != 0 || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                    const bool ctrl_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                    bool should_swallow = false;
                    {
                        std::lock_guard<std::mutex> lock(self->mutex_);
                        const bool win_held = self->lwin_down_ || self->rwin_down_;
                        if (vk == VK_LWIN || vk == VK_RWIN || win_held) {
                            should_swallow = true;
                        } else if (alt_down && !ctrl_down
                                   && (vk == VK_TAB || vk == VK_ESCAPE || vk == VK_SPACE || vk == VK_F4)) {
                            should_swallow = true;
                        }
                        if (should_swallow) {
                            const uint32_t hid = map_win_key_to_hid_scancode(vk, kbd->scanCode, extended);
                            if (hid != 0) {
                                const bool repeat = self->swallowed_vks_[vk];
                                self->swallowed_vks_[vk] = true;
                                if (vk == VK_LWIN) self->lwin_down_ = true;
                                if (vk == VK_RWIN) self->rwin_down_ = true;
                                self->pending_.push_back({hid, true, repeat});
                                return 1;
                            }
                        }
                    }
                }
            }
        }
        return CallNextHookEx(nullptr, nCode, wparam, lparam);
    }

    static inline SystemKeyGrabber *g_instance_ = nullptr;
    HHOOK hook_ = nullptr;
    HWND viewport_hwnd_ = nullptr;
    HWND parent_hwnd_ = nullptr;
    bool embedded_ = false;
    std::atomic<bool> embedded_visible_{false};
    std::atomic<bool> enabled_{true};
    std::mutex mutex_;
    std::array<bool, 256> swallowed_vks_{};
    bool lwin_down_ = false;
    bool rwin_down_ = false;
    std::vector<Event> pending_;
};
#else
class SystemKeyGrabber {
public:
    struct Event { uint32_t scancode = 0; bool pressed = false; bool repeat = false; };
    void start(void *, void *, bool, bool initial_enabled) { enabled_ = initial_enabled; }
    void stop() {}
    bool enabled() const { return enabled_; }
    void set_enabled(bool on) { enabled_ = on; }
    void set_embedded_visible(bool) {}
    void reset_pressed_state() {}
    std::vector<Event> drain_events() { return {}; }
private:
    bool enabled_ = true;
};
#endif

bool handle_hotkey(SDL_Window *window, const SDL_KeyboardEvent &key, AudioOutput &audio,
                   LocalCursorController &cursor_controller, SystemKeyGrabber &sys_key_grabber, pf_session *session,
                   bool &mute_changed, bool &toolbar_changed, bool embedded)
{
    const bool ctrl_alt = (key.mod & SDL_KMOD_CTRL) != 0 && (key.mod & SDL_KMOD_ALT) != 0;
    if (!ctrl_alt) {
        return false;
    }
    if (key.key == SDLK_RETURN) {
        if (!key.repeat) {
            if (embedded) {
                std::fprintf(stdout, "PF_TOGGLE_FULLSCREEN\n");
                std::fflush(stdout);
            } else {
                const bool fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
                SDL_SetWindowFullscreen(window, !fullscreen);
            }
        }
        return true;
    }
    if (key.key == SDLK_G) {
        if (!key.repeat) {
            const bool next = !sys_key_grabber.enabled();
            sys_key_grabber.set_enabled(next);
            if (!embedded) {
                SDL_SetWindowKeyboardGrab(window, next);
            }
            toolbar_changed = true;
            SDL_Log("system key grab %s (Ctrl+Alt+G)", next ? "enabled" : "disabled");
        }
        return true;
    }
    if (key.key == SDLK_R) {
        if (!key.repeat) {
            cursor_controller.toggle_user_pause();
            toolbar_changed = true;
        }
        return true;
    }
    if (key.key == SDLK_M) {
        if (!key.repeat && audio.active()) {
            const bool now_muted = audio.toggle_mute();
            mute_changed = true;
            toolbar_changed = true;
            SDL_Log("audio %s (Ctrl+Alt+M)", now_muted ? "muted" : "unmuted");
        }
        return true;
    }
    if (key.key == SDLK_N) {
        if (!key.repeat && session != nullptr) {
            uint32_t count = 0;
            uint32_t active = 0;
            if (pf_session_get_displays(session, nullptr, 0, &count, &active) == PF_OK && count > 1) {
                const uint32_t next = (active + 1u) % count;
                if (pf_session_select_display(session, next) == PF_OK) {
                    cursor_controller.on_display_switch_requested();
                    SDL_Log("requesting remote display %u/%u (Ctrl+Alt+N)", next + 1u, count);
                }
            }
        }
        return true;
    }
    if (key.key >= SDLK_1 && key.key <= SDLK_9) {
        if (!key.repeat && session != nullptr) {
            const uint32_t target = static_cast<uint32_t>(key.key - SDLK_1);
            uint32_t count = 0;
            uint32_t active = 0;
            if (pf_session_get_displays(session, nullptr, 0, &count, &active) == PF_OK && target < count
                && target != active) {
                if (pf_session_select_display(session, target) == PF_OK) {
                    cursor_controller.on_display_switch_requested();
                    SDL_Log("requesting remote display %u/%u (Ctrl+Alt+%u)", target + 1u, count, target + 1u);
                }
            }
        }
        return true;
    }
    return false;
}

bool map_mouse_button(uint8_t sdl_button, pf_mouse_button &out)
{
    switch (sdl_button) {
    case SDL_BUTTON_LEFT:
        out = PF_MOUSE_BUTTON_LEFT;
        return true;
    case SDL_BUTTON_MIDDLE:
        out = PF_MOUSE_BUTTON_MIDDLE;
        return true;
    case SDL_BUTTON_RIGHT:
        out = PF_MOUSE_BUTTON_RIGHT;
        return true;
    case SDL_BUTTON_X1:
        out = PF_MOUSE_BUTTON_X1;
        return true;
    case SDL_BUTTON_X2:
        out = PF_MOUSE_BUTTON_X2;
        return true;
    default:
        return false;
    }
}

struct LiveRedraw {
    std::function<void()> step;
    bool in_poll = false;
};

bool live_redraw_watch(void *userdata, SDL_Event *event)
{
    auto *live = static_cast<LiveRedraw *>(userdata);
    if (live->in_poll && live->step && event->type == SDL_EVENT_WINDOW_EXPOSED) {
        live->step();
    }
    return true;
}

void forward_log(pf_log_level level, const char *message, void *)
{
    const SDL_LogPriority priority = level == PF_LOG_ERROR ? SDL_LOG_PRIORITY_ERROR
        : level == PF_LOG_WARNING ? SDL_LOG_PRIORITY_WARN
                                  : SDL_LOG_PRIORITY_INFO;
    SDL_LogMessage(SDL_LOG_CATEGORY_APPLICATION, priority, "core: %s", message);
}

// 找一块不是"正在被采集的那块"的屏幕来放窗口。只有一块屏幕时返回 0（用主屏）。
SDL_DisplayID pick_window_display(const pf_output_info &captured)
{
    int count = 0;
    SDL_DisplayID *displays = SDL_GetDisplays(&count);
    SDL_DisplayID chosen = 0;
    for (int i = 0; displays != nullptr && i < count; ++i) {
        SDL_Rect bounds{};
        if (SDL_GetDisplayBounds(displays[i], &bounds) && (bounds.x != captured.x || bounds.y != captured.y)) {
            chosen = displays[i];
            break;
        }
    }
    SDL_free(displays);
    return chosen;
}

// 一段时间内的统计，时间单位微秒。
struct Stats {
    uint32_t frames = 0;
    uint64_t bytes = 0;
    int64_t capture = 0;
    int64_t encode = 0;
    int64_t network = 0;
    int64_t decode = 0;
    int64_t present = 0;
    int64_t total = 0;
    int64_t total_max = 0;

    void add(const pf_frame &frame, int64_t presented_us)
    {
        const pf_frame_timing &t = frame.timing;
        ++frames;
        bytes += frame.encoded_bytes;
        capture += t.captured_us - t.source_present_us;
        encode += t.encoded_us - t.captured_us;
        network += t.received_us - t.encoded_us;
        decode += t.decoded_us - t.received_us;
        present += presented_us - t.decoded_us;
        const int64_t frame_total = presented_us - t.source_present_us;
        total += frame_total;
        total_max = std::max(total_max, frame_total);
    }

    void merge(const Stats &other)
    {
        frames += other.frames;
        bytes += other.bytes;
        capture += other.capture;
        encode += other.encode;
        network += other.network;
        decode += other.decode;
        present += other.present;
        total += other.total;
        total_max = std::max(total_max, other.total_max);
    }

    double avg_ms(int64_t sum) const
    {
        return frames != 0 ? static_cast<double>(sum) / static_cast<double>(frames) / 1000.0 : 0.0;
    }
};

void log_stats(const char *label, const Stats &stats, double seconds)
{
    SDL_Log("%s: %.1f fps, %.0f kbps | latency avg %.2f ms, max %.2f ms "
            "(capture %.2f + encode %.2f + network %.2f + decode %.2f + present %.2f)",
            label, static_cast<double>(stats.frames) / seconds,
            static_cast<double>(stats.bytes) * 8.0 / 1000.0 / seconds, stats.avg_ms(stats.total),
            static_cast<double>(stats.total_max) / 1000.0, stats.avg_ms(stats.capture), stats.avg_ms(stats.encode),
            stats.avg_ms(stats.network), stats.avg_ms(stats.decode), stats.avg_ms(stats.present));
}

} // namespace

extern "C" PF_SESSION_API int pf_run_session(int argc, char *argv[])
{
    Options options;
    if (!parse_args(argc, argv, options)) {
        return 2;
    }
    if (options.help) {
        return 0;
    }

    const bool want_audio = (options.audio_mode == AudioMode::force_on)
        || (options.audio_mode == AudioMode::auto_mode && !options.loopback);
    bool sdl_audio_ready = false;
    if (want_audio) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
            sdl_audio_ready = true;
        } else {
            SDL_Log("SDL_Init with audio failed (%s); falling back to video only", SDL_GetError());
            if (!SDL_Init(SDL_INIT_VIDEO)) {
                SDL_Log("SDL_Init failed: %s", SDL_GetError());
                return 1;
            }
        }
    } else if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    const SdlQuitGuard quit_guard;
    pf_set_log_callback(forward_log, nullptr);

    const bool local_host =
        options.loopback || options.host.rfind("127.", 0) == 0 || options.host.rfind("localhost", 0) == 0;
    pf_output_info captured{};
    bool know_captured = false;
    if (local_host) {
        const pf_result result = pf_get_capture_output(options.output, &captured);
        know_captured = result == PF_OK;
        if (!know_captured && options.loopback) {
            SDL_Log("capture output %u: %s", options.output, pf_result_string(result));
            return 1;
        }
    }

    const bool embedded = options.parent_hwnd != 0;
    const HWND parent_hwnd = embedded ? reinterpret_cast<HWND>(options.parent_hwnd) : nullptr;
    if (embedded && !IsWindow(parent_hwnd)) {
        SDL_Log("invalid --parent-hwnd: %llu", static_cast<unsigned long long>(options.parent_hwnd));
        return 1;
    }

    const std::string title = "playfast - " + options.host;
    ChildHwndGuard child_hwnd_guard;
    const SDL_PropertiesID window_props = SDL_CreateProperties();
    if (embedded) {
        int init_x = options.init_x;
        int init_y = options.init_y;
        int init_w = options.init_w;
        int init_h = options.init_h;
        if (!options.has_init_rect) {
            RECT parent_client{};
            if (GetClientRect(parent_hwnd, &parent_client)) {
                init_x = 0;
                init_y = 0;
                init_w = std::max<int>(parent_client.right - parent_client.left, 1);
                init_h = std::max<int>(parent_client.bottom - parent_client.top, 1);
            }
        }
        child_hwnd_guard.hwnd = create_embedded_child_hwnd(parent_hwnd, init_x, init_y, init_w, init_h);
        if (child_hwnd_guard.hwnd == nullptr) {
            SDL_DestroyProperties(window_props);
            SDL_Log("create_embedded_child_hwnd failed: %lu", static_cast<unsigned long>(GetLastError()));
            return 1;
        }
        SDL_SetPointerProperty(window_props, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, child_hwnd_guard.hwnd);
        SDL_SetBooleanProperty(window_props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    } else {
        SDL_SetStringProperty(window_props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title.c_str());
        SDL_SetNumberProperty(window_props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, 1280);
        SDL_SetNumberProperty(window_props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, 720);
        SDL_SetBooleanProperty(window_props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(window_props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        if (know_captured) {
            if (const SDL_DisplayID display = pick_window_display(captured); display != 0) {
                SDL_SetNumberProperty(window_props, SDL_PROP_WINDOW_CREATE_X_NUMBER,
                                      SDL_WINDOWPOS_CENTERED_DISPLAY(display));
                SDL_SetNumberProperty(window_props, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                                      SDL_WINDOWPOS_CENTERED_DISPLAY(display));
            } else {
                SDL_Log("only one display: the session window shares the captured screen");
            }
        }
    }
    const std::unique_ptr<SDL_Window, WindowDeleter> window(SDL_CreateWindowWithProperties(window_props));
    SDL_DestroyProperties(window_props);
    if (!window) {
        SDL_Log("SDL_CreateWindowWithProperties failed: %s", SDL_GetError());
        return 1;
    }

    const HWND hwnd = embedded
        ? child_hwnd_guard.hwnd
        : static_cast<HWND>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(window.get()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (hwnd == nullptr) {
        SDL_Log("could not get the HWND of the session window");
        return 1;
    }
    SDL_SetEventEnabled(SDL_EVENT_DROP_BEGIN, true);
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
    SDL_SetEventEnabled(SDL_EVENT_DROP_COMPLETE, true);
    std::vector<std::string> pending_drop_batch;
    std::vector<std::string> sdl_drop_batch;
    bool sdl_drop_in_batch = false;
    ScopedWindowDropTarget ole_drop_guard;
    ole_drop_guard.install(hwnd, [&pending_drop_batch](std::vector<std::string> &&paths) {
        for (auto &p : paths) {
            if (!p.empty() && pending_drop_batch.size() < 512) {
                pending_drop_batch.push_back(std::move(p));
            }
        }
    });

    std::shared_ptr<EmbedControlState> embed_control;
    struct EmbedClosingGuard {
        std::shared_ptr<EmbedControlState> state;
        ~EmbedClosingGuard()
        {
            if (state) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->closing = true;
                state->target_hwnd = nullptr;
            }
        }
    } embed_closing_guard;
    if (embedded) {
        embed_control = std::make_shared<EmbedControlState>();
        embed_control->target_hwnd = hwnd;
        embed_closing_guard.state = embed_control;
        start_embed_stdin_reader(embed_control);
    } else {
        if (const HINSTANCE hinst = GetModuleHandleW(nullptr); hinst != nullptr) {
            if (const HANDLE big_icon = LoadImageW(hinst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
                big_icon != nullptr) {
                SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_icon));
            }
            if (const HANDLE small_icon = LoadImageW(hinst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                                     GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                     LR_SHARED);
                small_icon != nullptr) {
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
            }
        }
        if (local_host) {
            SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
        }
    }

    std::string error;
    D3D11Renderer renderer;
    if (!renderer.init(hwnd, error, options.codec, options.chroma)) {
        SDL_Log("renderer: %s", error.c_str());
        return 1;
    }

    pf_session_config config{};
    config.host = options.host.c_str();
    config.d3d11_device = renderer.device();
    config.loopback = options.loopback ? 1u : 0u;
    config.capture_output = options.output;
    config.codec = options.codec;
    config.chroma = options.chroma;
    config.bitrate_kbps = options.bitrate_kbps;
    config.access_code = options.access_code.empty() ? nullptr : options.access_code.c_str();
    config.device_id = options.device_id.empty() ? nullptr : options.device_id.c_str();
    config.cert_fingerprint = options.cert_fingerprint.empty() ? nullptr : options.cert_fingerprint.c_str();
    config.enable_audio = (options.loopback && options.audio_mode == AudioMode::force_on) ? 1u : 0u;
    config.disable_audio = (options.audio_mode == AudioMode::force_off
                            || (options.loopback && options.audio_mode != AudioMode::force_on))
        ? 1u
        : 0u;
    config.disable_clipboard = options.disable_clipboard ? 1u : 0u;
    config.server_address = options.server_address.empty() ? nullptr : options.server_address.c_str();
    config.server_key = options.server_key.empty() ? nullptr : options.server_key.c_str();
    config.force_relay = options.force_relay ? 1u : 0u;
    config.disable_abr = options.disable_abr ? 1u : 0u;
    std::string active_res_mode = pf::client::normalize_resolution_mode(options.resolution_mode);
    uint32_t active_disp_phys_w = 0;
    uint32_t active_disp_phys_h = 0;
    if (active_res_mode != "native") {
        uint32_t init_vw = 0;
        uint32_t init_vh = 0;
        if (!IsIconic(hwnd)) {
            RECT init_rc{};
            if (GetClientRect(hwnd, &init_rc)) {
                const LONG cw = init_rc.right - init_rc.left;
                const LONG ch = init_rc.bottom - init_rc.top;
                if (cw >= 64 && ch >= 64) {
                    init_vw = static_cast<uint32_t>(cw);
                    init_vh = static_cast<uint32_t>(ch);
                }
            }
        }
        const auto target = pf::client::compute_effective_view_size(active_res_mode, init_vw, init_vh);
        config.view_width = target.width;
        config.view_height = target.height;
    }

    const auto emit_ui_error = [&](pf_result err_code, const char *detail) {
        if (!options.ui_session) {
            return;
        }
        std::string text = (detail != nullptr && detail[0] != '\0')
            ? std::string(detail)
            : std::string(pf_result_string(err_code));
        for (char &ch : text) {
            if (ch == '\r' || ch == '\n') {
                ch = ' ';
            }
        }
        std::fprintf(stdout, "PF_ERROR %d %s\n", static_cast<int>(err_code), text.c_str());
        std::fflush(stdout);
    };

    pf_session *raw_session = nullptr;
    if (const pf_result result = pf_session_create(&config, &raw_session); result != PF_OK) {
        SDL_Log("pf_session_create failed: %s", pf_result_string(result));
        emit_ui_error(result, pf_result_string(result));
        if (options.duration_s == 0 && !options.ui_session) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "playfast", pf_result_string(result), window.get());
        }
        return options.ui_session ? pf::session_exit::failure(result) : 1;
    }
    const std::unique_ptr<pf_session, SessionDeleter> session(raw_session);
#if defined(PF_VOICE_CAPTURE)
    pf::ui_agent::LiveVoiceCapture live_mic;
#endif
    std::vector<uint8_t> agent_rx_buf(PF_AGENT_MAX_MESSAGE_BYTES);

    uint32_t last_sent_view_w = config.view_width;
    uint32_t last_sent_view_h = config.view_height;
    const auto sync_view_size = [&] {
        uint32_t vp_w = 0;
        uint32_t vp_h = 0;
        if (active_res_mode == "adaptive") {
            if (!embedded && (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) != 0) {
                return;
            }
            if (IsIconic(hwnd)) {
                return;
            }
            RECT rc{};
            if (!GetClientRect(hwnd, &rc)) {
                return;
            }
            const LONG cw = rc.right - rc.left;
            const LONG ch = rc.bottom - rc.top;
            if (cw < 64 || ch < 64) {
                return;
            }
            vp_w = static_cast<uint32_t>(cw);
            vp_h = static_cast<uint32_t>(ch);
        }
        const auto target = pf::client::compute_effective_view_size(active_res_mode, vp_w, vp_h, active_disp_phys_w,
                                                                    active_disp_phys_h);
        if (target.width != last_sent_view_w || target.height != last_sent_view_h) {
            if (pf_session_set_view_size(session.get(), target.width, target.height) == PF_OK) {
                last_sent_view_w = target.width;
                last_sent_view_h = target.height;
            }
        }
    };

    // 紧跟 session 声明：析构时保证先停止音频回调线程再销毁 session。
    // 当目标就是本机（127.x/localhost）且未显式 --audio 时默认静音启动，防止 WASAPI 环回正反馈啸叫；
    // 随时可按 Ctrl+Alt+M 取消静音。
    AudioOutput audio_output;
    if (sdl_audio_ready) {
        const bool start_muted = local_host && options.audio_mode != AudioMode::force_on;
        if (audio_output.start(session.get(), start_muted)) {
            if (start_muted) {
                SDL_Log("audio playback ready (started muted for local host to avoid feedback; press Ctrl+Alt+M to unmute)");
            } else {
                SDL_Log("audio playback ready (48 kHz stereo float32; press Ctrl+Alt+M to mute)");
            }
        }
    }

    std::string base_title = title + "  |  connecting...";
    std::string last_display_tag;
    std::string last_input_tag;
    std::string last_mouse_lock_tag;
    bool last_remote_blocked = false;
    pf_input_block_reason last_block_reason = PF_INPUT_BLOCK_NONE;
    bool last_desktop_blocked = false;
    const auto update_window_title = [&] {
        if (embedded) {
            return;
        }
        const char *audio_tag = !audio_output.active() ? "" : (audio_output.muted() ? "  [MUTED]" : "");
        SDL_SetWindowTitle(
            window.get(),
            (base_title + last_display_tag + audio_tag + last_mouse_lock_tag + last_input_tag).c_str());
    };
    update_window_title();

    LocalCursorController cursor_controller;
    cursor_controller.attach(hwnd, parent_hwnd, embedded, [&](bool locked) {
        if (embedded) {
            std::fprintf(stdout, "PF_MOUSE_LOCK %d\n", locked ? 1 : 0);
            std::fflush(stdout);
        } else {
            last_mouse_lock_tag = locked ? "  [MOUSE LOCKED · Ctrl+Alt+R]" : "";
            update_window_title();
        }
    });

    SystemKeyGrabber sys_key_grabber;
    sys_key_grabber.start(hwnd, parent_hwnd, embedded, options.grab_system_keys && !local_host);
    if (!embedded && options.grab_system_keys && !local_host) {
        SDL_SetWindowKeyboardGrab(window.get(), true);
    }

    Stats second;
    Stats overall;
    const int64_t start_us = pf_clock_now_us();
    int64_t second_start_us = start_us;
    int64_t last_state_poll_us = start_us;
    int exit_code = 0;
    bool redraw = true;
    bool running = true;
    bool had_frame = false;
    bool emitted_frame_ready = false;
    bool embedded_visible = false;
    std::string failure;
    bool reported_authentication = false;
    bool checked_local_peer = local_host && !embedded;
    uint32_t current_frame_w = 0;
    uint32_t current_frame_h = 0;
    uint32_t last_reported_w = 0;
    uint32_t last_reported_h = 0;
    pf_codec last_reported_codec = static_cast<pf_codec>(0);
    uint32_t last_reported_chroma_444 = 0;
    uint32_t last_reported_format_mask = 0;
    uint32_t last_reported_disp = UINT32_MAX;
    uint32_t last_reported_disp_count = UINT32_MAX;
    uint32_t last_synced_active_disp = UINT32_MAX;
    bool sync_pointer_on_next_frame = false;
    int64_t pending_embed_focus_until_us = 0;
    pf_connection_mode last_reported_conn = PF_CONN_NONE;
    uint32_t last_reported_audio = UINT32_MAX;
    uint32_t last_reported_mute = UINT32_MAX;
    uint32_t last_reported_grab = UINT32_MAX;
    uint32_t last_reported_target_kbps = UINT32_MAX;
    uint32_t last_reported_abr_disabled = UINT32_MAX;
    uint32_t last_reported_priv_sup = UINT32_MAX;
    uint32_t last_reported_priv_on = UINT32_MAX;
    uint32_t last_reported_xfer_act = UINT32_MAX;
    uint32_t last_reported_xfer_pct = UINT32_MAX;
    uint32_t last_reported_xfer_done = UINT32_MAX;
    uint32_t last_reported_xfer_tot = UINT32_MAX;
    uint32_t last_reported_xfer_seq = UINT32_MAX;
    uint32_t last_display_modes_serial = 0;
    uint32_t last_reported_locked = UINT32_MAX;
    uint32_t last_reported_can_unlock = UINT32_MAX;
    uint32_t last_unlock_result_serial = 0;
    uint32_t last_reported_input_blocked = UINT32_MAX;
    uint32_t last_reported_input_reason = UINT32_MAX;
    uint32_t last_reported_input_sec = UINT32_MAX;
    bool has_reported_rtt = false;
    bool has_pipeline_ms = false;
    double last_pipeline_ms = 0.0;
    double latest_latency_ms = -1.0;
    bool toolbar_state_dirty = false;
    std::string last_displays_line;
    std::string last_display_modes_line;

    const auto emit_toolbar_state = [&](const pf_session_stats &net, uint32_t eff_w, uint32_t eff_h, double lat_ms,
                                        double rtt_ms) {
        if (!embedded) {
            return;
        }
        const uint32_t audio_on = audio_output.active() ? 1u : 0u;
        const uint32_t mute_on = (audio_output.active() && audio_output.muted()) ? 1u : 0u;
        const uint32_t grab_on = sys_key_grabber.enabled() ? 1u : 0u;
        const uint32_t priv_sup = net.privacy_screen_supported != 0 ? 1u : 0u;
        const uint32_t priv_on = net.privacy_screen_enabled != 0 ? 1u : 0u;
        const uint32_t xfer_act = net.transfer_active != 0 ? 1u : 0u;
        std::fprintf(stdout,
                     "PF_TOOLBAR res=%ux%u lat=%.1f rtt=%.1f codec=%u chroma444=%u mask=%u disp=%u disp_count=%u "
                     "conn=%u audio=%u mute=%u grab=%u target_kbps=%u rx_kbps=%u abr_disabled=%u "
                     "priv_sup=%u priv_on=%u xfer_act=%u xfer_pct=%u xfer_done=%u xfer_tot=%u xfer_seq=%u\n",
                     eff_w, eff_h, lat_ms, rtt_ms, static_cast<unsigned int>(net.negotiated_codec),
                     net.negotiated_chroma_444 != 0 ? 1u : 0u, net.common_format_mask, net.active_display_index,
                     net.display_count, static_cast<unsigned int>(net.connection_mode), audio_on, mute_on, grab_on,
                     net.target_bitrate_kbps, net.rx_bitrate_kbps, net.abr_disabled != 0 ? 1u : 0u,
                     priv_sup, priv_on, xfer_act, net.transfer_progress_permille, net.transfer_files_done,
                     net.transfer_files_total, net.transfer_completed_serial);
        std::fflush(stdout);
        last_reported_w = eff_w;
        last_reported_h = eff_h;
        last_reported_codec = net.negotiated_codec;
        last_reported_chroma_444 = net.negotiated_chroma_444;
        last_reported_format_mask = net.common_format_mask;
        last_reported_disp = net.active_display_index;
        last_reported_disp_count = net.display_count;
        last_reported_conn = net.connection_mode;
        last_reported_audio = audio_on;
        last_reported_mute = mute_on;
        last_reported_grab = grab_on;
        last_reported_target_kbps = net.target_bitrate_kbps;
        last_reported_abr_disabled = net.abr_disabled != 0 ? 1u : 0u;
        last_reported_priv_sup = priv_sup;
        last_reported_priv_on = priv_on;
        last_reported_xfer_act = xfer_act;
        last_reported_xfer_pct = net.transfer_progress_permille;
        last_reported_xfer_done = net.transfer_files_done;
        last_reported_xfer_tot = net.transfer_files_total;
        last_reported_xfer_seq = net.transfer_completed_serial;
        has_reported_rtt = rtt_ms >= 0.0;
        toolbar_state_dirty = false;
    };

    const auto emit_displays_if_changed = [&] {
        std::array<pf_display_info, PF_MAX_DISPLAYS> displays{};
        uint32_t count = 0;
        uint32_t active = 0;
        if (pf_session_get_displays(session.get(), displays.data(), PF_MAX_DISPLAYS, &count, &active) != PF_OK
            || count == 0) {
            return;
        }
        const uint32_t shown = std::min<uint32_t>(count, PF_MAX_DISPLAYS);
        for (uint32_t i = 0; i < shown; ++i) {
            if (displays[i].index == active && displays[i].width > 0 && displays[i].height > 0) {
                if (active_disp_phys_w != displays[i].width || active_disp_phys_h != displays[i].height) {
                    active_disp_phys_w = displays[i].width;
                    active_disp_phys_h = displays[i].height;
                    sync_view_size();
                }
                break;
            }
        }
        if (!embedded) {
            return;
        }
        if (last_synced_active_disp != active) {
            const bool switched = (last_synced_active_disp != UINT32_MAX);
            last_synced_active_disp = active;
            if (switched) {
                sync_pointer_on_next_frame = true;
            }
        }
        std::string line = "PF_DISPLAYS " + std::to_string(active) + " " + std::to_string(shown);
        for (uint32_t i = 0; i < shown; ++i) {
            const pf_display_info &d = displays[i];
            const std::string encoded_name = percent_encode_token(d.name);
            line += " ";
            line += std::to_string(d.index);
            line += ",";
            line += std::to_string(d.width);
            line += ",";
            line += std::to_string(d.height);
            line += ",";
            line += (d.primary != 0 ? "1" : "0");
            line += ",";
            line += encoded_name.empty() ? "-" : encoded_name;
        }
        if (line != last_displays_line) {
            last_displays_line = line;
            std::fprintf(stdout, "%s\n", line.c_str());
            std::fflush(stdout);
        }
    };

    const auto emit_display_modes_if_changed = [&](uint32_t serial) {
        if (!embedded || serial == 0 || serial == last_display_modes_serial) {
            return;
        }
        std::array<pf_display_mode, PF_MAX_DISPLAY_MODES> modes{};
        uint32_t count = 0;
        uint32_t modified = 0;
        uint32_t orig_w = 0;
        uint32_t orig_h = 0;
        if (pf_session_get_display_modes(session.get(), modes.data(), PF_MAX_DISPLAY_MODES, &count, &modified, &orig_w,
                                         &orig_h)
            != PF_OK) {
            return;
        }
        last_display_modes_serial = serial;
        const uint32_t shown = std::min<uint32_t>(count, PF_MAX_DISPLAY_MODES);
        std::string line = "PF_DISPLAY_MODES " + std::to_string(modified != 0 ? 1u : 0u) + " " + std::to_string(orig_w)
            + " " + std::to_string(orig_h) + " " + std::to_string(shown);
        for (uint32_t i = 0; i < shown; ++i) {
            line += " ";
            line += std::to_string(modes[i].width);
            line += ",";
            line += std::to_string(modes[i].height);
            line += ",";
            line += std::to_string(modes[i].refresh_hz);
        }
        if (line != last_display_modes_line) {
            last_display_modes_line = line;
            std::fprintf(stdout, "%s\n", line.c_str());
            std::fflush(stdout);
        }
    };

    const auto sync_cursor_viewport = [&] {
        if (cursor_controller.relative_active()) {
            cursor_controller.set_in_viewport(true);
            return;
        }
        if (embedded && !embedded_visible) {
            cursor_controller.set_in_viewport(false);
            return;
        }
        POINT pt{};
        if (!GetCursorPos(&pt) || WindowFromPoint(pt) != hwnd) {
            cursor_controller.set_in_viewport(false);
            return;
        }
        POINT client_pt = pt;
        if (!ScreenToClient(hwnd, &client_pt)) {
            cursor_controller.set_in_viewport(false);
            return;
        }
        float x = 0.0f;
        float y = 0.0f;
        cursor_controller.set_in_viewport(
            renderer.window_to_frame(static_cast<float>(client_pt.x), static_cast<float>(client_pt.y), x, y));
    };

    const auto sync_pointer_to_current_cursor = [&] {
        if (cursor_controller.relative_active()) {
            return;
        }
        if (embedded && !embedded_visible) {
            return;
        }
        POINT pt{};
        if (!GetCursorPos(&pt) || WindowFromPoint(pt) != hwnd) {
            return;
        }
        POINT client_pt = pt;
        if (!ScreenToClient(hwnd, &client_pt)) {
            return;
        }
        float x = 0.0f;
        float y = 0.0f;
        const bool inside =
            renderer.window_to_frame(static_cast<float>(client_pt.x), static_cast<float>(client_pt.y), x, y);
        cursor_controller.set_in_viewport(inside);
        if (inside) {
            pf_session_send_pointer_motion(session.get(), x, y);
        }
    };

    const auto flush_relative_motion = [&] {
        float dx = 0.0f;
        float dy = 0.0f;
        if (cursor_controller.consume_relative_delta(dx, dy)) {
            pf_session_send_pointer_relative(session.get(), dx, dy);
        }
    };

    const auto step = [&] {
        if (!running) {
            return;
        }
        if (embedded && (!options.ui_session || reported_authentication)) {
            uint32_t ai_kind = 0;
            size_t ai_size = 0;
            for (int i = 0; i < 32 && pf_session_agent_recv(session.get(), &ai_kind, agent_rx_buf.data(),
                                                            agent_rx_buf.size(), &ai_size) == PF_OK; ++i) {
                std::string text(reinterpret_cast<const char *>(agent_rx_buf.data()), ai_size);
                for (char &ch : text) {
                    if (ch == '\r' || ch == '\n') ch = ' ';
                }
                std::fprintf(stdout, "PF_AI_MSG %u %s\n", ai_kind, text.c_str());
                std::fflush(stdout);
            }
        }
        sync_view_size();
        cursor_controller.poll(session.get());
        cursor_controller.sync_state();
        flush_relative_motion();
        pf_frame frame{};
        const pf_result result = pf_session_acquire_frame(session.get(), 4, &frame);
        const bool new_frame = result == PF_OK;
        if (result < 0) {
            const char *last_err = pf_session_last_error(session.get());
            failure = std::string(pf_result_string(result)) + ": " + (last_err != nullptr ? last_err : "");
            SDL_Log("session failed: %s", failure.c_str());
            emit_ui_error(result, last_err);
            exit_code = options.ui_session ? pf::session_exit::failure(result) : 1;
            running = false;
            return;
        }
        if (new_frame && !renderer.set_frame(frame, error)) {
            SDL_Log("renderer: %s", error.c_str());
            exit_code = 1;
            running = false;
            return;
        }
        if (new_frame && (frame.width != current_frame_w || frame.height != current_frame_h)) {
            current_frame_w = frame.width;
            current_frame_h = frame.height;
            toolbar_state_dirty = true;
        }
        if (new_frame && !had_frame) {
            had_frame = true;
            redraw = true;
            sync_cursor_viewport();
        }
        if (new_frame && sync_pointer_on_next_frame) {
            sync_pointer_on_next_frame = false;
            sync_cursor_viewport();
            sync_pointer_to_current_cursor();
        }
        const bool should_render = (new_frame || redraw) && (!embedded || embedded_visible || (had_frame && !emitted_frame_ready));
        if (should_render) {
            if (!renderer.render(error)) {
                SDL_Log("renderer: %s", error.c_str());
                exit_code = 1;
                running = false;
                return;
            }
            redraw = false;
            if (new_frame) {
                const int64_t presented_us = pf_clock_now_us();
                second.add(frame, presented_us);
                if (latest_latency_ms < 0.0) {
                    const int64_t first_total = presented_us - frame.timing.source_present_us;
                    if (first_total >= 0) {
                        latest_latency_ms = static_cast<double>(first_total) / 1000.0;
                        toolbar_state_dirty = true;
                    }
                }
            }
            if (had_frame && !emitted_frame_ready) {
                emitted_frame_ready = true;
                if (embedded) {
                    std::fprintf(stdout, "PF_FRAME_READY\n");
                    std::fflush(stdout);
                    toolbar_state_dirty = true;
                }
            }
        } else if (new_frame) {
            redraw = true;
            second.add(frame, pf_clock_now_us());
        }
    };

    LiveRedraw live;
    live.step = [&] {
        redraw = true;
        step();
    };
    SDL_AddEventWatch(live_redraw_watch, &live);

    std::unordered_set<uint32_t> pressed_keys;
    std::unordered_set<uint32_t> pressed_buttons;

    const auto release_remote_inputs = [&] {
        cursor_controller.on_focus_lost();
        sys_key_grabber.reset_pressed_state();
        for (const uint32_t scancode : pressed_keys) {
            pf_session_send_key(session.get(), scancode, 0u, 0u);
        }
        pressed_keys.clear();
        for (const uint32_t code : pressed_buttons) {
            pf_session_send_pointer_button(session.get(), static_cast<pf_mouse_button>(code), 0u);
        }
        pressed_buttons.clear();
    };

    while (running) {
        if (embed_control) {
            bool apply_rect = false;
            int rx = 0;
            int ry = 0;
            int rw = 1;
            int rh = 1;
            bool apply_visible = false;
            bool next_visible = false;
            bool apply_focus = false;
            bool apply_select_display = false;
            uint32_t select_disp_idx = 0;
            bool apply_select_format = false;
            pf_codec select_fmt_codec = static_cast<pf_codec>(0);
            bool select_fmt_chroma444 = false;
            bool apply_set_res_mode = false;
            std::string next_res_mode;
            bool apply_set_bitrate = false;
            uint32_t next_bitrate_kbps = 0;
            bool next_bitrate_disable_abr = false;
            bool apply_set_display_mode = false;
            uint32_t next_dm_w = 0;
            uint32_t next_dm_h = 0;
            uint32_t next_dm_hz = 0;
            bool apply_unlock = false;
            bool report_unlock_parse_failed = false;
            pf_unlock_kind next_unlock_kind = PF_UNLOCK_PASSWORD;
            bool next_unlock_sas = false;
            std::string next_unlock_secret;
            bool apply_set_mute = false;
            bool next_mute = false;
            bool apply_set_key_grab = false;
            bool next_key_grab = true;
            bool apply_set_privacy = false;
            bool next_privacy = false;
            std::vector<std::string> stdin_dropped_paths;
            bool apply_toggle_rel_mouse = false;
            bool apply_ai_mic = false;
            bool next_ai_mic = false;
            std::deque<EmbedAgentOut> ai_out;
            bool quit_now = false;
            {
                std::lock_guard<std::mutex> lock(embed_control->mutex);
                if (embed_control->has_rect) {
                    apply_rect = true;
                    rx = embed_control->x;
                    ry = embed_control->y;
                    rw = embed_control->w;
                    rh = embed_control->h;
                    embed_control->has_rect = false;
                }
                if (embed_control->has_visible) {
                    apply_visible = true;
                    next_visible = embed_control->visible;
                    embed_control->has_visible = false;
                }
                if (embed_control->focus_requested) {
                    apply_focus = true;
                    embed_control->focus_requested = false;
                }
                if (embed_control->has_select_display) {
                    apply_select_display = true;
                    select_disp_idx = embed_control->select_display_index;
                    embed_control->has_select_display = false;
                }
                if (embed_control->has_select_format) {
                    apply_select_format = true;
                    select_fmt_codec = embed_control->select_format_codec;
                    select_fmt_chroma444 = embed_control->select_format_chroma_444;
                    embed_control->has_select_format = false;
                }
                if (embed_control->has_set_res_mode) {
                    apply_set_res_mode = true;
                    next_res_mode = embed_control->set_res_mode;
                    embed_control->has_set_res_mode = false;
                }
                if (embed_control->has_set_bitrate) {
                    apply_set_bitrate = true;
                    next_bitrate_kbps = embed_control->set_bitrate_kbps;
                    next_bitrate_disable_abr = embed_control->set_bitrate_disable_abr;
                    embed_control->has_set_bitrate = false;
                }
                if (embed_control->has_set_display_mode) {
                    apply_set_display_mode = true;
                    next_dm_w = embed_control->set_display_mode_w;
                    next_dm_h = embed_control->set_display_mode_h;
                    next_dm_hz = embed_control->set_display_mode_hz;
                    embed_control->has_set_display_mode = false;
                }
                if (embed_control->has_unlock_request) {
                    apply_unlock = true;
                    next_unlock_kind = embed_control->unlock_kind;
                    next_unlock_sas = embed_control->unlock_send_sas;
                    next_unlock_secret = std::move(embed_control->unlock_secret);
                    embed_control->unlock_secret.clear();
                    embed_control->has_unlock_request = false;
                }
                if (embed_control->unlock_parse_failed) {
                    report_unlock_parse_failed = true;
                    embed_control->unlock_parse_failed = false;
                }
                if (embed_control->has_set_mute) {
                    apply_set_mute = true;
                    next_mute = embed_control->mute_on;
                    embed_control->has_set_mute = false;
                }
                if (embed_control->has_set_key_grab) {
                    apply_set_key_grab = true;
                    next_key_grab = embed_control->key_grab_on;
                    embed_control->has_set_key_grab = false;
                }
                if (embed_control->has_set_privacy) {
                    apply_set_privacy = true;
                    next_privacy = embed_control->privacy_on;
                    embed_control->has_set_privacy = false;
                }
                if (!embed_control->pending_dropped_paths.empty()) {
                    stdin_dropped_paths.swap(embed_control->pending_dropped_paths);
                }
                if (embed_control->toggle_rel_mouse) {
                    apply_toggle_rel_mouse = true;
                    embed_control->toggle_rel_mouse = false;
                }
                if (embed_control->has_ai_mic) {
                    apply_ai_mic = true;
                    next_ai_mic = embed_control->ai_mic_on;
                    embed_control->has_ai_mic = false;
                }
                if (!embed_control->ai_outbound.empty()) {
                    ai_out.swap(embed_control->ai_outbound);
                }
                if (embed_control->quit_requested) {
                    quit_now = true;
                    embed_control->quit_requested = false;
                }
            }
            if (quit_now) {
#if defined(PF_VOICE_CAPTURE)
                live_mic.stop();
#endif
                for (auto &m : ai_out) SecureZeroMemory(m.json.data(), m.json.size());
                release_remote_inputs();
                running = false;
                break;
            }
            for (auto &m : ai_out) {
                pf_session_agent_send(session.get(), m.kind,
                                      reinterpret_cast<const uint8_t *>(m.json.data()), m.json.size());
                SecureZeroMemory(m.json.data(), m.json.size());
            }
            if (apply_ai_mic) {
#if defined(PF_VOICE_CAPTURE)
                if (next_ai_mic) {
                    pf_session *sess_ptr = session.get();
                    live_mic.start(
                        [sess_ptr](const uint8_t *pcm, size_t n) {
                            pf_session_agent_send(sess_ptr, PF_AGENT_MSG_WS_AUDIO, pcm, n);
                        },
                        [] {
                            std::fprintf(stdout, "PF_AI_MIC_ERROR\n");
                            std::fflush(stdout);
                        });
                } else {
                    live_mic.stop();
                }
#else
                if (next_ai_mic) {
                    std::fprintf(stdout, "PF_AI_MIC_ERROR\n");
                    std::fflush(stdout);
                }
#endif
            }
            if (apply_select_display) {
                if (pf_session_select_display(session.get(), select_disp_idx) == PF_OK) {
                    cursor_controller.on_display_switch_requested();
                    sync_pointer_on_next_frame = true;
                    SDL_Log("requesting remote display #%u (toolbar)", select_disp_idx + 1u);
                }
            }
            if (apply_select_format) {
                const pf_result fr =
                    pf_session_select_format(session.get(), select_fmt_codec, select_fmt_chroma444 ? 1u : 0u);
                if (fr == PF_OK) {
                    SDL_Log("requesting remote video format %s%s (toolbar)", codec_label(select_fmt_codec),
                            select_fmt_chroma444 ? " 4:4:4" : "");
                } else {
                    SDL_Log("select_format(%s%s) rejected: %s", codec_label(select_fmt_codec),
                            select_fmt_chroma444 ? " 4:4:4" : "", pf_result_string(fr));
                }
            }
            if (apply_set_res_mode) {
                active_res_mode = pf::client::normalize_resolution_mode(next_res_mode);
                sync_view_size();
                toolbar_state_dirty = true;
            }
            if (apply_set_bitrate) {
                const pf_result br =
                    pf_session_set_bitrate(session.get(), next_bitrate_kbps, next_bitrate_disable_abr ? 1u : 0u);
                if (br == PF_OK) {
                    toolbar_state_dirty = true;
                    SDL_Log("requesting remote bitrate %u kbps (abr=%s)", next_bitrate_kbps,
                            next_bitrate_disable_abr ? "fixed" : "auto");
                } else {
                    SDL_Log("set_bitrate(%u kbps, abr=%s) rejected: %s", next_bitrate_kbps,
                            next_bitrate_disable_abr ? "fixed" : "auto", pf_result_string(br));
                }
            }
            if (apply_set_display_mode) {
                const pf_result dr = pf_session_set_display_mode(session.get(), next_dm_w, next_dm_h, next_dm_hz);
                if (dr == PF_OK) {
                    SDL_Log("requesting remote physical display mode %ux%u@%uHz", next_dm_w, next_dm_h, next_dm_hz);
                } else {
                    SDL_Log("set_display_mode(%ux%u@%uHz) rejected: %s", next_dm_w, next_dm_h, next_dm_hz,
                            pf_result_string(dr));
                }
            }
            if (report_unlock_parse_failed) {
                SDL_Log("unlock_remote rejected: invalid UNLOCK stdin arguments");
                std::fprintf(stdout, "PF_UNLOCK_RESULT status=%u\n",
                             static_cast<unsigned int>(PF_UNLOCK_STATUS_FAILED));
                std::fflush(stdout);
            }
            if (apply_unlock) {
                const pf_result ur =
                    pf_session_unlock_remote(session.get(), next_unlock_kind, next_unlock_secret.data(),
                                             next_unlock_secret.size(), next_unlock_sas ? 1u : 0u);
                if (!next_unlock_secret.empty()) {
                    SecureZeroMemory(next_unlock_secret.data(), next_unlock_secret.size());
                    next_unlock_secret.clear();
                }
                if (ur != PF_OK) {
                    SDL_Log("unlock_remote rejected: %s", pf_result_string(ur));
                    std::fprintf(stdout, "PF_UNLOCK_RESULT status=%u\n",
                                 static_cast<unsigned int>(PF_UNLOCK_STATUS_FAILED));
                    std::fflush(stdout);
                }
            }
            if (apply_set_mute) {
                if (audio_output.active()) {
                    audio_output.set_muted(next_mute);
                    toolbar_state_dirty = true;
                }
            }
            if (apply_set_key_grab) {
                sys_key_grabber.set_enabled(next_key_grab);
                toolbar_state_dirty = true;
            }
            if (apply_set_privacy) {
                const pf_result pr = pf_session_set_privacy_screen(session.get(), next_privacy ? 1u : 0u);
                if (pr == PF_OK) {
                    toolbar_state_dirty = true;
                    SDL_Log("requesting remote privacy screen: %s", next_privacy ? "on" : "off");
                } else {
                    SDL_Log("set_privacy_screen(%s) rejected: %s", next_privacy ? "on" : "off", pf_result_string(pr));
                }
            }
            if (!stdin_dropped_paths.empty()) {
                for (auto &p : stdin_dropped_paths) {
                    if (!p.empty() && pending_drop_batch.size() < 512) {
                        pending_drop_batch.push_back(std::move(p));
                    }
                }
            }
            if (apply_toggle_rel_mouse) {
                cursor_controller.toggle_user_pause();
                toolbar_state_dirty = true;
            }
            if (apply_rect) {
                SetWindowPos(hwnd, nullptr, rx, ry, rw, rh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                cursor_controller.on_window_rect_changed();
                sync_view_size();
                redraw = true;
            }
            if (apply_visible) {
                embedded_visible = next_visible;
                sys_key_grabber.set_embedded_visible(next_visible);
                if (next_visible) {
                    ShowWindow(hwnd, SW_SHOW);
                    sync_view_size();
                    if (GetForegroundWindow() == parent_hwnd) {
                        SetFocus(hwnd);
                        pending_embed_focus_until_us = 0;
                    } else {
                        pending_embed_focus_until_us = pf_clock_now_us() + 350000;
                    }
                    sync_cursor_viewport();
                    cursor_controller.sync_state();
                    redraw = true;
                } else {
                    pending_embed_focus_until_us = 0;
                    if (GetFocus() == hwnd && IsWindow(parent_hwnd)) {
                        SetFocus(parent_hwnd);
                    }
                    ShowWindow(hwnd, SW_HIDE);
                    release_remote_inputs();
                }
            } else if (apply_focus && embedded_visible && IsWindowVisible(hwnd)) {
                if (GetForegroundWindow() == parent_hwnd) {
                    SetFocus(hwnd);
                    pending_embed_focus_until_us = 0;
                    sync_cursor_viewport();
                    cursor_controller.sync_state();
                } else {
                    // 工具栏 Popup.Window 关闭瞬间顶层焦点正从弹出窗归还给 parent_hwnd，留短窗口等待归还后立即落焦。
                    pending_embed_focus_until_us = pf_clock_now_us() + 350000;
                }
            }
            if (pending_embed_focus_until_us > 0) {
                const int64_t cur_us = pf_clock_now_us();
                if (!embedded_visible || !IsWindowVisible(hwnd) || cur_us > pending_embed_focus_until_us) {
                    pending_embed_focus_until_us = 0;
                } else if (GetForegroundWindow() == parent_hwnd) {
                    SetFocus(hwnd);
                    pending_embed_focus_until_us = 0;
                    sync_cursor_viewport();
                    cursor_controller.sync_state();
                }
            }
        }

        SDL_Event event;
        live.in_poll = true;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_EVENT_QUIT:
                running = false;
                break;
            case SDL_EVENT_MOUSE_MOTION: {
                if (cursor_controller.relative_active()) {
                    break;
                }
                const float density = SDL_GetWindowPixelDensity(window.get());
                float x = 0.0f;
                float y = 0.0f;
                const bool inside = renderer.window_to_frame(event.motion.x * density, event.motion.y * density, x, y);
                cursor_controller.set_in_viewport(inside);
                if (inside && !cursor_controller.relative_active()) {
                    pf_session_send_pointer_motion(session.get(), x, y);
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                pf_mouse_button button{};
                if (!map_mouse_button(event.button.button, button)) {
                    break;
                }
                const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (down && embedded && GetFocus() != hwnd) {
                    SetFocus(hwnd);
                }
                if (cursor_controller.relative_active()) {
                    flush_relative_motion();
                    const uint32_t code = static_cast<uint32_t>(button);
                    if (down) {
                        pf_session_send_pointer_button(session.get(), button, 1u);
                        pressed_buttons.insert(code);
                    } else {
                        pressed_buttons.erase(code);
                        pf_session_send_pointer_button(session.get(), button, 0u);
                    }
                    break;
                }
                const float density = SDL_GetWindowPixelDensity(window.get());
                float x = 0.0f;
                float y = 0.0f;
                const bool inside = renderer.window_to_frame(event.button.x * density, event.button.y * density, x, y);
                if (down && cursor_controller.on_viewport_mouse_down(inside)) {
                    break;
                }
                cursor_controller.set_in_viewport(inside);
                if (inside) {
                    pf_session_send_pointer_motion(session.get(), x, y);
                }
                const uint32_t code = static_cast<uint32_t>(button);
                if (down) {
                    if (inside) {
                        pf_session_send_pointer_button(session.get(), button, 1u);
                        pressed_buttons.insert(code);
                    }
                } else if (pressed_buttons.erase(code) != 0 || inside) {
                    pf_session_send_pointer_button(session.get(), button, 0u);
                }
                break;
            }
            case SDL_EVENT_MOUSE_WHEEL: {
                flush_relative_motion();
                const float sign = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
                pf_session_send_pointer_wheel(session.get(), event.wheel.x * sign, event.wheel.y * sign);
                break;
            }
            case SDL_EVENT_KEY_DOWN: {
                if (embedded && !event.key.repeat) {
                    const SDL_Keymod m = event.key.mod;
                    const bool ctrl = (m & SDL_KMOD_CTRL) != 0;
                    const bool alt = (m & SDL_KMOD_ALT) != 0;
                    const bool shift = (m & SDL_KMOD_SHIFT) != 0;
                    const bool gui = (m & SDL_KMOD_GUI) != 0;
                    if (ctrl && alt && !shift && !gui && event.key.key == SDLK_A) {
                        release_remote_inputs();
                        std::fprintf(stdout, "PF_AI_OPEN\n");
                        std::fflush(stdout);
                        break;
                    }
                    if (ctrl && !alt && !shift && !gui && event.key.key == SDLK_SPACE) {
                        std::fprintf(stdout, "PF_AI_TOGGLE_MIC\n");
                        std::fflush(stdout);
                        break;
                    }
                }
                bool mute_changed = false;
                if (handle_hotkey(window.get(), event.key, audio_output, cursor_controller, sys_key_grabber,
                                  session.get(), mute_changed, toolbar_state_dirty, embedded)) {
                    if (mute_changed) {
                        update_window_title();
                    }
                    break;
                }
                flush_relative_motion();
                const uint32_t scancode = static_cast<uint32_t>(event.key.scancode);
                if (scancode != 0 && scancode <= 0xFFFFu) {
                    const uint32_t flags = event.key.repeat ? PF_KEY_FLAG_REPEAT : 0u;
                    pf_session_send_key(session.get(), scancode, 1u, flags);
                    pressed_keys.insert(scancode);
                }
                break;
            }
            case SDL_EVENT_KEY_UP: {
                flush_relative_motion();
                const uint32_t scancode = static_cast<uint32_t>(event.key.scancode);
                const bool was_pressed = pressed_keys.erase(scancode) != 0;
                const bool hotkey_key = is_hotkey_key(event.key.key) && (event.key.mod & SDL_KMOD_CTRL) != 0
                    && (event.key.mod & SDL_KMOD_ALT) != 0;
                if (scancode != 0 && scancode <= 0xFFFFu && (was_pressed || !hotkey_key)) {
                    pf_session_send_key(session.get(), scancode, 0u, 0u);
                }
                break;
            }
            case SDL_EVENT_WINDOW_MOUSE_ENTER:
                sync_cursor_viewport();
                break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                if (!cursor_controller.relative_active()) {
                    cursor_controller.set_in_viewport(false);
                }
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST: {
                // 切走窗口焦点时主动补发松开事件，避免 Alt+Tab 等操作在远端留下粘键。
                release_remote_inputs();
                break;
            }
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                cursor_controller.on_window_rect_changed();
                sync_view_size();
                redraw = true;
                break;
            case SDL_EVENT_WINDOW_EXPOSED:
                redraw = true;
                break;
            case SDL_EVENT_DROP_BEGIN:
                sdl_drop_in_batch = true;
                sdl_drop_batch.clear();
                break;
            case SDL_EVENT_DROP_FILE:
                if (event.drop.data != nullptr && event.drop.data[0] != '\0') {
                    if (sdl_drop_in_batch) {
                        if (sdl_drop_batch.size() < 512) {
                            sdl_drop_batch.emplace_back(event.drop.data);
                        }
                    } else if (pending_drop_batch.size() < 512) {
                        pending_drop_batch.emplace_back(event.drop.data);
                    }
                }
                break;
            case SDL_EVENT_DROP_COMPLETE:
                sdl_drop_in_batch = false;
                for (auto &p : sdl_drop_batch) {
                    if (!p.empty() && pending_drop_batch.size() < 512) {
                        pending_drop_batch.push_back(std::move(p));
                    }
                }
                sdl_drop_batch.clear();
                break;
            default:
                break;
            }
        }
        live.in_poll = false;
        if (!pending_drop_batch.empty()) {
            std::vector<const char *> c_paths;
            c_paths.reserve(pending_drop_batch.size());
            for (const auto &p : pending_drop_batch) {
                if (!p.empty()) {
                    c_paths.push_back(p.c_str());
                }
            }
            if (!c_paths.empty()) {
                const pf_result dr =
                    pf_session_send_dropped_paths(session.get(), c_paths.data(), static_cast<uint32_t>(c_paths.size()));
                if (dr == PF_OK) {
                    toolbar_state_dirty = true;
                    SDL_Log("sending %zu dropped path(s) to remote host Downloads\\Playfast", c_paths.size());
                } else {
                    SDL_Log("send_dropped_paths rejected: %s", pf_result_string(dr));
                }
            }
            pending_drop_batch.clear();
        }
        for (const auto &gev : sys_key_grabber.drain_events()) {
            flush_relative_motion();
            if (gev.scancode != 0 && gev.scancode <= 0xFFFFu) {
                if (gev.pressed) {
                    pf_session_send_key(session.get(), gev.scancode, 1u, gev.repeat ? PF_KEY_FLAG_REPEAT : 0u);
                    pressed_keys.insert(gev.scancode);
                } else {
                    pressed_keys.erase(gev.scancode);
                    pf_session_send_key(session.get(), gev.scancode, 0u, 0u);
                }
            }
        }
        flush_relative_motion();

        step();
        if (!running) {
            break;
        }

        const int64_t now_us = pf_clock_now_us();
        const bool one_second_due = (now_us - second_start_us >= 1000000);
        if (one_second_due || toolbar_state_dirty || now_us - last_state_poll_us >= 100000) {
            last_state_poll_us = now_us;
            if (embedded && !IsWindow(parent_hwnd)) {
                release_remote_inputs();
                running = false;
                break;
            }
            pf_session_stats net{};
            pf_session_get_stats(session.get(), &net);
            if (!checked_local_peer && net.peer_cert_fingerprint[0]) {
                checked_local_peer = true;
                if (pf::is_local_host_certificate(net.peer_cert_fingerprint)) {
                    // Display affinity must be set by the owner of the top-level window.
                    if (embedded) {
                        sys_key_grabber.set_enabled(false);
                        toolbar_state_dirty = true;
                        std::fprintf(stdout, "PF_LOCAL_PEER\n");
                        std::fflush(stdout);
                    } else if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
                        SDL_Log("could not exclude local session from capture: %lu", GetLastError());
                    }
                }
            }
            if (options.ui_session && !reported_authentication && net.peer_device_id[0] && net.peer_cert_fingerprint[0]) {
                const std::string encoded_host_name = percent_encode_token(net.peer_host_name);
                const std::string encoded_platform = percent_encode_token(net.peer_platform);
                if (encoded_host_name.empty() && encoded_platform.empty()) {
                    std::fprintf(stdout, "PF_AUTHENTICATED %s %s\n", net.peer_device_id, net.peer_cert_fingerprint);
                } else if (encoded_platform.empty()) {
                    std::fprintf(stdout, "PF_AUTHENTICATED %s %s %s\n", net.peer_device_id, net.peer_cert_fingerprint,
                                 encoded_host_name.c_str());
                } else {
                    std::fprintf(stdout, "PF_AUTHENTICATED %s %s %s %s\n", net.peer_device_id,
                                 net.peer_cert_fingerprint,
                                 encoded_host_name.empty() ? "-" : encoded_host_name.c_str(),
                                 encoded_platform.c_str());
                }
                std::fflush(stdout);
                reported_authentication = true;
            }
            if (!embedded) {
                uint32_t disp_cnt = 0;
                uint32_t disp_act = 0;
                if (pf_session_get_displays(session.get(), nullptr, 0, &disp_cnt, &disp_act) == PF_OK && disp_cnt > 0
                    && disp_act != last_synced_active_disp) {
                    const bool switched = (last_synced_active_disp != UINT32_MAX);
                    last_synced_active_disp = disp_act;
                    if (switched) {
                        sync_pointer_on_next_frame = true;
                    }
                }
            }
            emit_displays_if_changed();
            emit_display_modes_if_changed(net.display_modes_serial);
            if (embedded && (net.remote_locked != last_reported_locked || net.remote_can_unlock != last_reported_can_unlock)) {
                last_reported_locked = net.remote_locked;
                last_reported_can_unlock = net.remote_can_unlock;
                std::fprintf(stdout, "PF_LOCK_STATE locked=%u can_unlock=%u\n",
                             net.remote_locked != 0 ? 1u : 0u, net.remote_can_unlock != 0 ? 1u : 0u);
                std::fflush(stdout);
            }
            if (embedded && net.unlock_result_serial != 0 && net.unlock_result_serial != last_unlock_result_serial) {
                last_unlock_result_serial = net.unlock_result_serial;
                std::fprintf(stdout, "PF_UNLOCK_RESULT status=%u\n", net.unlock_result_status);
                std::fflush(stdout);
            }

            const double rtt_ms = net.rtt_us >= 0 ? static_cast<double>(net.rtt_us) / 1000.0 : -1.0;
            if (latest_latency_ms < 0.0 && rtt_ms >= 0.0) {
                latest_latency_ms = rtt_ms;
            }

            const std::string display_tag = format_display_tag(net);
            const std::string input_tag = format_input_block_tag(net, embedded);
            const bool blocked_now = net.remote_input_blocked != 0;
            const auto reason_now = static_cast<pf_input_block_reason>(net.remote_input_block_reason);
            const bool desktop_blocked_now = blocked_now && reason_now == PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE;
            if (options.ui_session && reported_authentication && desktop_blocked_now != last_desktop_blocked) {
                last_desktop_blocked = desktop_blocked_now;
                std::fprintf(stdout, "PF_DESKTOP_BLOCKED %d\n", desktop_blocked_now ? 1 : 0);
                std::fflush(stdout);
            }
            if (options.ui_session && reported_authentication) {
                const uint32_t b_flag = blocked_now ? 1u : 0u;
                const uint32_t b_reason = blocked_now ? static_cast<uint32_t>(reason_now) : 0u;
                const uint32_t b_sec = (blocked_now && reason_now == PF_INPUT_BLOCK_LOCAL_USER)
                    ? ((net.remote_input_block_remaining_ms > 0u)
                           ? ((net.remote_input_block_remaining_ms + 999u) / 1000u)
                           : 1u)
                    : 0u;
                if (b_flag != last_reported_input_blocked || b_reason != last_reported_input_reason
                    || b_sec != last_reported_input_sec) {
                    last_reported_input_blocked = b_flag;
                    last_reported_input_reason = b_reason;
                    last_reported_input_sec = b_sec;
                    std::fprintf(stdout, "PF_INPUT_BLOCKED blocked=%u reason=%u remaining_ms=%u\n", b_flag, b_reason,
                                 blocked_now ? net.remote_input_block_remaining_ms : 0u);
                    std::fflush(stdout);
                }
            }
            if (blocked_now != last_remote_blocked || reason_now != last_block_reason) {
                if (blocked_now && reason_now == PF_INPUT_BLOCK_LOCAL_USER) {
                    SDL_Log("remote input paused: host local keyboard/mouse active (%u ms)",
                            net.remote_input_block_remaining_ms);
                } else if (blocked_now && (reason_now == PF_INPUT_BLOCK_ELEVATED || reason_now == PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE)) {
                    SDL_Log("remote capture/input blocked by Windows UIPI / secure desktop on host "
                            "(enable PlayfastService on the controlled machine)");
                } else if (!blocked_now && last_remote_blocked) {
                    SDL_Log("remote input resumed");
                }
                last_remote_blocked = blocked_now;
                last_block_reason = reason_now;
            }
            const bool tag_changed = (input_tag != last_input_tag) || (display_tag != last_display_tag);
            last_display_tag = display_tag;
            last_input_tag = input_tag;

            if (one_second_due) {
                const double seconds = static_cast<double>(now_us - second_start_us) / 1e6;
                if (second.frames > 0) {
                    const int64_t pipeline_us = second.capture + second.encode + second.decode + second.present;
                    last_pipeline_ms = std::max(0.0, second.avg_ms(pipeline_us));
                    has_pipeline_ms = true;
                    latest_latency_ms = std::max(0.0, second.avg_ms(second.total));
                } else if (has_pipeline_ms && rtt_ms >= 0.0) {
                    latest_latency_ms = std::max(0.0, last_pipeline_ms + rtt_ms * 0.5);
                } else if (rtt_ms >= 0.0) {
                    latest_latency_ms = rtt_ms;
                }

                char text[256];
                if (net.connected == 0) {
                    SDL_snprintf(text, sizeof(text), "%s  |  connecting...", title.c_str());
                } else {
                    log_stats("1s", second, seconds);
                    const char *path_tag = (net.connection_mode == PF_CONN_RELAY)
                        ? " [RELAY]"
                        : ((net.connection_mode == PF_CONN_DIRECT && !options.server_address.empty()) ? " [P2P]" : "");
                    SDL_snprintf(text, sizeof(text),
                                 "%s%s  |  %s%s  %.0f fps  %.1f Mbps  latency %.1f ms (max %.1f)  rtt %.1f ms  lost %llu",
                                 title.c_str(), path_tag, codec_label(net.negotiated_codec),
                                 net.negotiated_chroma_444 != 0 ? " 4:4:4" : "",
                                 static_cast<double>(second.frames) / seconds,
                                 static_cast<double>(second.bytes) * 8.0 / 1e6 / seconds, second.avg_ms(second.total),
                                 static_cast<double>(second.total_max) / 1000.0,
                                 static_cast<double>(net.rtt_us) / 1000.0,
                                 static_cast<unsigned long long>(net.frames_lost));
                    if (embedded) {
                        const char *audio_tag = !audio_output.active() ? "" : (audio_output.muted() ? "  [MUTED]" : "");
                        char summary[256];
                        SDL_snprintf(summary, sizeof(summary),
                                     "%s%s · %.0f fps · %.1f Mbps · 延迟 %.1f ms · RTT %.1f ms%s%s%s%s",
                                     codec_label(net.negotiated_codec),
                                     net.negotiated_chroma_444 != 0 ? " 4:4:4" : "",
                                     static_cast<double>(second.frames) / seconds,
                                     static_cast<double>(second.bytes) * 8.0 / 1e6 / seconds,
                                     latest_latency_ms >= 0.0 ? latest_latency_ms : 0.0,
                                     rtt_ms >= 0.0 ? rtt_ms : 0.0,
                                     path_tag, last_display_tag.c_str(), audio_tag, last_input_tag.c_str());
                        std::fprintf(stdout, "PF_STATS %s\n", summary);
                        std::fflush(stdout);
                        emit_toolbar_state(net, current_frame_w, current_frame_h, latest_latency_ms, rtt_ms);
                    }
                }
                base_title = text;
                update_window_title();
                overall.merge(second);
                second = {};
                second_start_us = now_us;
            } else {
                if (embedded) {
                    const uint32_t cur_audio_on = audio_output.active() ? 1u : 0u;
                    const uint32_t cur_mute_on = (audio_output.active() && audio_output.muted()) ? 1u : 0u;
                    const uint32_t cur_grab_on = sys_key_grabber.enabled() ? 1u : 0u;
                    const uint32_t cur_priv_sup = net.privacy_screen_supported != 0 ? 1u : 0u;
                    const uint32_t cur_priv_on = net.privacy_screen_enabled != 0 ? 1u : 0u;
                    const uint32_t cur_xfer_act = net.transfer_active != 0 ? 1u : 0u;
                    const bool fields_changed = toolbar_state_dirty || current_frame_w != last_reported_w
                        || current_frame_h != last_reported_h || net.negotiated_codec != last_reported_codec
                        || net.negotiated_chroma_444 != last_reported_chroma_444
                        || net.common_format_mask != last_reported_format_mask
                        || net.active_display_index != last_reported_disp
                        || net.display_count != last_reported_disp_count
                        || net.connection_mode != last_reported_conn
                        || cur_audio_on != last_reported_audio
                        || cur_mute_on != last_reported_mute
                        || cur_grab_on != last_reported_grab
                        || net.target_bitrate_kbps != last_reported_target_kbps
                        || (net.abr_disabled != 0 ? 1u : 0u) != last_reported_abr_disabled
                        || cur_priv_sup != last_reported_priv_sup
                        || cur_priv_on != last_reported_priv_on
                        || cur_xfer_act != last_reported_xfer_act
                        || net.transfer_progress_permille != last_reported_xfer_pct
                        || net.transfer_files_done != last_reported_xfer_done
                        || net.transfer_files_total != last_reported_xfer_tot
                        || net.transfer_completed_serial != last_reported_xfer_seq
                        || (rtt_ms >= 0.0 && !has_reported_rtt);
                    if (fields_changed && (net.connected != 0 || net.negotiated_codec != 0 || current_frame_w > 0)) {
                        emit_toolbar_state(net, current_frame_w, current_frame_h, latest_latency_ms, rtt_ms);
                    }
                }
                if (tag_changed) {
                    update_window_title();
                }
            }
        }
        if (options.duration_s != 0 && now_us - start_us >= static_cast<int64_t>(options.duration_s) * 1000000) {
            if (!had_frame) {
                SDL_Log("session duration expired before the first video frame (%u seconds)", options.duration_s);
                exit_code = 1;
            }
            running = false;
        }
    }

    cursor_controller.reset();
    ole_drop_guard.uninstall();
    SDL_RemoveEventWatch(live_redraw_watch, &live);

    if (!failure.empty() && options.duration_s == 0 && !options.ui_session) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), failure.c_str(), window.get());
    }

    if (!options.dump_path.empty() && renderer.has_frame()) {
        if (renderer.save_bmp(options.dump_path.c_str(), error)) {
            SDL_Log("saved %s", options.dump_path.c_str());
        } else {
            SDL_Log("dump failed: %s", error.c_str());
        }
    }

    overall.merge(second);
    log_stats("overall", overall, static_cast<double>(pf_clock_now_us() - start_us) / 1e6);
    pf_session_stats final_net{};
    if (pf_session_get_stats(session.get(), &final_net) == PF_OK) {
        if (final_net.audio_packets_received > 0) {
            SDL_Log("audio: %llu pkts received, %llu frames decoded, %llu recovered, %llu PLC",
                    static_cast<unsigned long long>(final_net.audio_packets_received),
                    static_cast<unsigned long long>(final_net.audio_frames_decoded),
                    static_cast<unsigned long long>(final_net.audio_frames_recovered),
                    static_cast<unsigned long long>(final_net.audio_frames_plc));
        }
        if (final_net.cursor_updates_received > 0) {
            SDL_Log("cursor: %llu shape/visibility updates received",
                    static_cast<unsigned long long>(final_net.cursor_updates_received));
        }
        if (final_net.clipboard_sent > 0 || final_net.clipboard_received > 0) {
            SDL_Log("clipboard: %llu sent, %llu received",
                    static_cast<unsigned long long>(final_net.clipboard_sent),
                    static_cast<unsigned long long>(final_net.clipboard_received));
        }
    }
    return exit_code;
}
