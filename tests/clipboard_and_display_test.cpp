// M3 收尾测试：
//   1. 剪贴板控制协议编解码（UTF-8 / 256 KiB 边界 / 越界拒绝）
//   2. ClipboardEchoFilter 防回声抑制（序列号、内容哈希、2 秒窗口、不同文本放行）
//   3. 多显示器列表 & 切屏请求控制协议编解码
//   4. ngtcp2 QUIC 控制面端到端双向剪贴板（含 150 KiB 大块文本）+ 显示器列表与切屏信令
//   5. Windows 真实 Loopback 会话多显示器查询与热切换

#include "playfast/core.h"

#include "net/clipboard_filter.h"
#include "net/control_protocol.h"
#include "net/identity.h"
#include "net/quic_control.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <d3d11.h>
#  include <dxgi1_2.h>
#  include <windows.h>
#  include <wrl/client.h>

#  include "win/d3d11_util.h"
#  include "win/desktop_util.h"
#  include "win/input_injector.h"
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
            ++g_failures;                                                                                              \
        }                                                                                                              \
    } while (0)

struct WirePacket {
    pf::net::Endpoint from;
    pf::net::Endpoint to;
    std::vector<uint8_t> data;
};

pf::net::Endpoint make_ep(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port_host)
{
    pf::net::Endpoint ep;
    ep.addr = static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) | (static_cast<uint32_t>(c) << 16)
        | (static_cast<uint32_t>(d) << 24);
    ep.port = static_cast<uint16_t>((port_host >> 8) | (port_host << 8));
    return ep;
}

struct WireBus {
    std::deque<WirePacket> queue;
    uint64_t now_ns = 1'000'000'000ull;

    void send(const pf::net::Endpoint &from, const pf::net::Endpoint &to, const uint8_t *data, size_t size)
    {
        WirePacket pkt;
        pkt.from = from;
        pkt.to = to;
        pkt.data.assign(data, data + size);
        queue.push_back(std::move(pkt));
    }
};

void pump_quic(WireBus &bus, pf::net::QuicControlHost &host, const pf::net::Endpoint &host_ep,
               pf::net::QuicControlClient &client, const pf::net::Endpoint &client_ep, int max_steps = 800)
{
    auto host_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
    auto client_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
        bus.send(client_ep, to, d, n);
    };

    for (int step = 0; step < max_steps; ++step) {
        if (!bus.queue.empty()) {
            WirePacket pkt = std::move(bus.queue.front());
            bus.queue.pop_front();
            bus.now_ns += 250'000ull;
            if (pkt.to == host_ep) {
                host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, host_send);
            } else if (pkt.to == client_ep) {
                client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, client_send);
            }
            continue;
        }
        if (host.has_pending_tx() || client.has_pending_tx()) {
            bus.now_ns += 1'000'000ull;
            host.tick(bus.now_ns, host_send);
            client.tick(bus.now_ns, client_send);
            continue;
        }
        break;
    }
}

bool decode_single_frame(const std::vector<uint8_t> &framed, pf::net::DecodedControlFrame &out)
{
    pf::net::ControlFrameDecoder decoder;
    if (!decoder.feed(framed.data(), framed.size())) {
        return false;
    }
    bool protocol_error = false;
    return decoder.next(out, protocol_error) && !protocol_error;
}

void test_clipboard_protocol()
{
    // 1. 普通 UTF-8 往返
    pf::net::ClipboardMsg src;
    src.format = pf::net::ClipboardFormat::utf8_text;
    src.text = "Hello playfast 剪贴板同步测试!\r\nLine 2";

    const std::vector<uint8_t> framed = pf::net::encode_clipboard(src);
    CHECK(!framed.empty());

    pf::net::DecodedControlFrame frame;
    CHECK(decode_single_frame(framed, frame));
    CHECK(frame.type == pf::net::ControlMessageType::clipboard);

    pf::net::ClipboardMsg dst;
    CHECK(pf::net::decode_clipboard(frame.payload.data(), frame.payload.size(), dst));
    CHECK(dst.format == pf::net::ClipboardFormat::utf8_text);
    CHECK(dst.text == src.text);

    // 2. 最大允许长度（256 KiB）
    pf::net::ClipboardMsg max_msg;
    max_msg.format = pf::net::ClipboardFormat::utf8_text;
    max_msg.text.assign(pf::net::kMaxClipboardBytes, 'A');
    const std::vector<uint8_t> max_framed = pf::net::encode_clipboard(max_msg);
    CHECK(!max_framed.empty());
    CHECK(decode_single_frame(max_framed, frame));
    CHECK(frame.type == pf::net::ControlMessageType::clipboard);
    CHECK(pf::net::decode_clipboard(frame.payload.data(), frame.payload.size(), dst));
    CHECK(dst.text.size() == pf::net::kMaxClipboardBytes);

    // 3. 超出 256 KiB 拒绝编码（返回空包）
    max_msg.text.push_back('B');
    CHECK(pf::net::encode_clipboard(max_msg).empty());

    // 4. 未知格式拒绝解码
    const uint8_t bad_fmt[] = {0x99, 0x00, 0x00, 0x01, 'x'};
    CHECK(!pf::net::decode_clipboard(bad_fmt, sizeof(bad_fmt), dst));
}

void test_clipboard_echo_filter()
{
    pf::net::ClipboardEchoFilter filter;
    const std::string text_a = "remote text A";
    const std::string text_b = "local text B";
    const uint64_t hash_a = pf::net::clipboard_hash64(text_a);
    const uint64_t hash_b = pf::net::clipboard_hash64(text_b);
    CHECK(hash_a != hash_b);

    // 远端写入后，同序列号立即抑制。
    filter.note_remote_write(text_a, 100, 1'000'000);
    CHECK(!filter.should_emit_local_change(text_a, 100, 1'010'000));
    // 即便系统额外递增了序列号，2 秒防回声窗内同内容也抑制。
    CHECK(!filter.should_emit_local_change(text_a, 101, 2'500'000));
    // 内容变了则立即放行。
    CHECK(filter.should_emit_local_change(text_b, 102, 2'600'000));
    // 同一本地事件重复回调被去重。
    CHECK(!filter.should_emit_local_change(text_b, 102, 2'650'000));
    // 超过 2 秒后用户再次手动复制相同文本 A，应放行。
    filter.note_remote_write(text_a, 103, 5'000'000);
    CHECK(filter.should_emit_local_change(text_a, 104, 7'500'000));

    filter.reset();
    CHECK(filter.should_emit_local_change(text_a, 104, 7'600'000));
}

void test_display_protocol()
{
    pf::net::DisplayListMsg src;
    src.active_index = 1;

    pf::net::DisplayItem d0;
    d0.index = 0;
    d0.x = 0;
    d0.y = 0;
    d0.width = 2560;
    d0.height = 1440;
    d0.primary = true;
    d0.name = R"(\\.\DISPLAY1)";

    pf::net::DisplayItem d1;
    d1.index = 1;
    d1.x = -1920;
    d1.y = 120;
    d1.width = 1920;
    d1.height = 1080;
    d1.primary = false;
    d1.name = R"(\\.\DISPLAY2)";

    src.displays = {d0, d1};

    const std::vector<uint8_t> framed = pf::net::encode_display_list(src);
    CHECK(!framed.empty());

    pf::net::DecodedControlFrame frame;
    CHECK(decode_single_frame(framed, frame));
    CHECK(frame.type == pf::net::ControlMessageType::display_list);

    pf::net::DisplayListMsg dst;
    CHECK(pf::net::decode_display_list(frame.payload.data(), frame.payload.size(), dst));
    CHECK(dst.active_index == 1);
    CHECK(dst.displays.size() == 2);
    CHECK(dst.displays[0].primary);
    CHECK(dst.displays[0].width == 2560 && dst.displays[0].height == 1440);
    CHECK(dst.displays[1].x == -1920 && dst.displays[1].y == 120);
    CHECK(!dst.displays[1].primary);
    CHECK(dst.displays[1].name == d1.name);

    const std::vector<uint8_t> sel_framed = pf::net::encode_select_display(pf::net::SelectDisplayMsg{1});
    CHECK(decode_single_frame(sel_framed, frame));
    CHECK(frame.type == pf::net::ControlMessageType::select_display);
    pf::net::SelectDisplayMsg sel_out{};
    CHECK(pf::net::decode_select_display(frame.payload.data(), frame.payload.size(), sel_out));
    CHECK(sel_out.display_index == 1);
}

void test_quic_e2e_clipboard_and_displays()
{
    pf::net::HostIdentity id;
    std::string err;
    CHECK(pf::net::generate_ephemeral_identity(id, err));

    const pf::net::Endpoint host_ep = make_ep(127, 0, 0, 1, 14800);
    const pf::net::Endpoint client_ep = make_ep(127, 0, 0, 1, 51234);

    WireBus bus;
    std::string host_got_clip;
    uint32_t host_got_select = 999;
    std::string client_got_clip;
    pf::net::DisplayListMsg client_got_displays;

    pf::net::QuicHostConfig hcfg;
    hcfg.local = host_ep;
    hcfg.identity = id;
    hcfg.host_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    hcfg.default_bitrate_kbps = 10000;

    pf::net::QuicHostCallbacks hcbs;
    hcbs.on_authenticated = [](const pf::net::AuthenticatedPeer &) {};
    hcbs.on_clipboard = [&](const pf::net::ClipboardMsg &msg) { host_got_clip = msg.text; };
    hcbs.on_select_display = [&](const pf::net::SelectDisplayMsg &msg) { host_got_select = msg.display_index; };

    pf::net::QuicControlHost host;
    CHECK(host.start(hcfg, hcbs, err));

    pf::net::QuicClientConfig ccfg;
    ccfg.local = client_ep;
    ccfg.remote = host_ep;
    ccfg.access_code = id.access_code;
    ccfg.expected_device_id = id.device_id;
    ccfg.expected_cert_fingerprint = id.cert_fingerprint;
    ccfg.client_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    ccfg.media_client_id = 42;
    ccfg.on_clipboard = [&](const pf::net::ClipboardMsg &msg) { client_got_clip = msg.text; };
    ccfg.on_display_list = [&](const pf::net::DisplayListMsg &msg) { client_got_displays = msg; };

    pf::net::QuicControlClient client;
    auto client_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
        bus.send(client_ep, to, d, n);
    };
    auto host_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
    CHECK(client.start(ccfg, bus.now_ns, client_send, err));
    pump_quic(bus, host, host_ep, client, client_ep);
    CHECK(client.state() == pf::net::QuicControlClient::State::authenticated);

    // 1. 被控端推送显示器列表，控制端回发切屏请求
    pf::net::DisplayListMsg list;
    list.active_index = 0;
    list.displays.push_back({0, 0, 0, 1920, 1080, true, "DISPLAY1"});
    list.displays.push_back({1, 1920, 0, 2560, 1440, false, "DISPLAY2"});
    CHECK(host.send_display_list(list, bus.now_ns, host_send));
    pump_quic(bus, host, host_ep, client, client_ep);
    CHECK(client_got_displays.displays.size() == 2);
    CHECK(client_got_displays.active_index == 0);

    CHECK(client.send_select_display(pf::net::SelectDisplayMsg{1}, bus.now_ns, client_send));
    pump_quic(bus, host, host_ep, client, client_ep);
    CHECK(host_got_select == 1);

    // 2. 控制端 -> 被控端发送 150 KiB 大块 UTF-8 剪贴板文本（验证多 QUIC 数据包流式续传）
    std::string big_text;
    big_text.reserve(150 * 1024);
    while (big_text.size() < 150 * 1024) {
        big_text += "Playfast大剪贴板测试块-0123456789-ABCDEF\n";
    }
    big_text.resize(150 * 1024);
    CHECK(client.send_clipboard(pf::net::ClipboardMsg{pf::net::ClipboardFormat::utf8_text, big_text}, bus.now_ns,
                                client_send));
    pump_quic(bus, host, host_ep, client, client_ep, 2000);
    CHECK(host_got_clip == big_text);

    // 3. 被控端 -> 控制端反向发送剪贴板文本
    const std::string reply_text = "来自被控端的反向剪贴板内容";
    CHECK(host.send_clipboard(pf::net::ClipboardMsg{pf::net::ClipboardFormat::utf8_text, reply_text}, bus.now_ns,
                              host_send));
    pump_quic(bus, host, host_ep, client, client_ep);
    CHECK(client_got_clip == reply_text);
}

#ifdef _WIN32
void test_real_display_pointer_mapping(const pf_display_info *displays, uint32_t count)
{
    const RECT virt = pf::win::query_virtual_desktop_rect();
    const LONG vw = virt.right - virt.left;
    const LONG vh = virt.bottom - virt.top;
    CHECK(vw > 0 && vh > 0);
    if (vw <= 0 || vh <= 0) {
        return;
    }

    std::fprintf(stdout, "  virtual desktop: (%ld,%ld)..(%ld,%ld) %ldx%ld\n", virt.left, virt.top, virt.right,
                 virt.bottom, vw, vh);

    double max_err_px = 0.0;
    for (uint32_t i = 0; i < count; ++i) {
        const pf_display_info &d = displays[i];
        const RECT out_rect{static_cast<LONG>(d.x), static_cast<LONG>(d.y),
                            static_cast<LONG>(d.x) + static_cast<LONG>(d.width),
                            static_cast<LONG>(d.y) + static_cast<LONG>(d.height)};
        // 校验当前进程看到的虚拟桌面矩形完全包含该显示器（Per-Monitor V2 DPI 下应与 DXGI 物理坐标一致）
        CHECK(out_rect.left >= virt.left && out_rect.right <= virt.right);
        CHECK(out_rect.top >= virt.top && out_rect.bottom <= virt.bottom);

        const float samples[5][2] = {
            {0.0f, 0.0f},
            {static_cast<float>(d.width), 0.0f},
            {0.0f, static_cast<float>(d.height)},
            {static_cast<float>(d.width), static_cast<float>(d.height)},
            {static_cast<float>(d.width) * 0.5f, static_cast<float>(d.height) * 0.5f},
        };
        for (const auto &pt : samples) {
            LONG abs_x = -1;
            LONG abs_y = -1;
            CHECK(pf::win::map_pointer_to_virtual_desktop(pt[0], pt[1], d.width, d.height, out_rect, virt, abs_x,
                                                          abs_y));
            CHECK(abs_x >= 0 && abs_x <= 65535);
            CHECK(abs_y >= 0 && abs_y <= 65535);

            const double u = static_cast<double>(pt[0]) / static_cast<double>(d.width);
            const double v = static_cast<double>(pt[1]) / static_cast<double>(d.height);
            const double expected_x =
                static_cast<double>(out_rect.left) + u * static_cast<double>(d.width > 1 ? d.width - 1 : 0);
            const double expected_y =
                static_cast<double>(out_rect.top) + v * static_cast<double>(d.height > 1 ? d.height - 1 : 0);
            const double actual_x =
                static_cast<double>(virt.left) + (static_cast<double>(abs_x) / 65535.0) * static_cast<double>(vw - 1);
            const double actual_y =
                static_cast<double>(virt.top) + (static_cast<double>(abs_y) / 65535.0) * static_cast<double>(vh - 1);
            const double err_x = std::fabs(actual_x - expected_x);
            const double err_y = std::fabs(actual_y - expected_y);
            if (err_x > max_err_px) {
                max_err_px = err_x;
            }
            if (err_y > max_err_px) {
                max_err_px = err_y;
            }
            CHECK(err_x <= 1.0);
            CHECK(err_y <= 1.0);
        }
    }
    std::fprintf(stdout, "  pointer virtual-desktop projection across %u display(s): max_err=%.3f px\n", count,
                 max_err_px);
}

bool is_dxgi_duplication_denied_by_os(uint32_t output_index)
{
    pf::win::DesktopOutput out;
    if (!pf::win::find_desktop_output(output_index, out) || !out.output) {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> probe_dev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> probe_ctx;
    if (FAILED(pf::win::create_device(out.adapter.Get(), probe_dev, probe_ctx))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIOutput1> out1;
    if (FAILED(out.output.As(&out1))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dup;
    const HRESULT hr = out1->DuplicateOutput(probe_dev.Get(), &dup);
    return hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED
        || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
}

void test_real_loopback_display_query_and_switch()
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                         D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level,
                                         1, D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr) || !device) {
        std::fprintf(stderr, "skip real loopback display test: no D3D11 hardware device\n");
        return;
    }

    pf_session_config cfg{};
    cfg.host = "loopback";
    cfg.d3d11_device = device.Get();
    cfg.loopback = 1u;
    cfg.disable_clipboard = 1u;

    pf_session *session = nullptr;
    const pf_result created = pf_session_create(&cfg, &session);
    if (created == PF_ERR_UNSUPPORTED || created == PF_ERR_DEVICE) {
        std::fprintf(stderr, "skip real loopback display test: %s\n", pf_result_string(created));
        return;
    }
    CHECK(created == PF_OK && session != nullptr);
    if (session == nullptr) {
        return;
    }

    // 等到收到至少 1 个显示器列表和首帧解码画面（上限 3 秒）
    pf_display_info displays[PF_MAX_DISPLAYS]{};
    uint32_t count = 0;
    uint32_t active = 0;
    bool got_initial_frame = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        pf_frame frame{};
        if (pf_session_acquire_frame(session, 20, &frame) == PF_OK) {
            got_initial_frame = true;
        }
        if (pf_session_get_displays(session, displays, PF_MAX_DISPLAYS, &count, &active) == PF_OK && count > 0
            && got_initial_frame) {
            break;
        }
    }
    CHECK(count >= 1);
    CHECK(active < count);
    const bool dup_denied = !got_initial_frame && is_dxgi_duplication_denied_by_os(active);
    if (dup_denied) {
        std::fprintf(stdout,
                     "  [note] DXGI DuplicateOutput denied by OS (desktop locked/non-interactive); "
                     "verified QUIC display_list & pointer mapping, skipping frame-dependent switch check\n");
    } else {
        CHECK(got_initial_frame);
    }
    if (count > 0) {
        CHECK(displays[active].width > 0 && displays[active].height > 0);
        for (uint32_t i = 0; i < count; ++i) {
            std::fprintf(stdout, "  display[%u]: %s %ux%u at (%d,%d)%s\n", displays[i].index, displays[i].name,
                         displays[i].width, displays[i].height, displays[i].x, displays[i].y,
                         displays[i].primary ? " [primary]" : "");
        }
        // 越界索引与单边为 0 的非法视口尺寸必须拒绝
        CHECK(pf_session_select_display(session, count + 5) == PF_ERR_INVALID_ARGUMENT);
        CHECK(pf_session_set_view_size(session, 1280, 0) == PF_ERR_INVALID_ARGUMENT);
        CHECK(pf_session_set_view_size(session, 0, 720) == PF_ERR_INVALID_ARGUMENT);
        // 在当前真实虚拟桌面拓扑下校验每块显示器的鼠标绝对坐标投影精度
        test_real_display_pointer_mapping(displays, count);
    }

    // 多屏机器上真实测试：切到当前屏幂等、连续 4 轮往返热切换（含新屏关键帧与分辨率验证、零丢帧）
    if (count >= 2 && !dup_denied) {
        // 切到当前活跃屏应直接成功且不断流
        CHECK(pf_session_select_display(session, active) == PF_OK);

        const uint32_t initial = active;
        const uint32_t other = (initial + 1u) % count;
        const uint32_t sequence[4] = {other, initial, other, initial};

        uint32_t current = initial;
        for (size_t step = 0; step < 4; ++step) {
            const uint32_t target = sequence[step];

            // 先排空队列中的旧帧，确保后面拿到的关键帧确实由本次热切换产生
            pf_frame drain{};
            while (pf_session_acquire_frame(session, 0, &drain) == PF_OK) {
            }

            const auto t0 = std::chrono::steady_clock::now();
            CHECK(pf_session_select_display(session, target) == PF_OK);

            const auto sw_deadline = t0 + std::chrono::seconds(4);
            uint32_t cur_active = current;
            int64_t ack_ms = -1;
            int64_t kf_ms = -1;
            bool got_keyframe = false;
            uint32_t got_w = 0;
            uint32_t got_h = 0;

            while (std::chrono::steady_clock::now() < sw_deadline) {
                pf_frame frame{};
                const pf_result acq = pf_session_acquire_frame(session, 20, &frame);
                const auto now = std::chrono::steady_clock::now();
                const int64_t elapsed_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count();

                if (acq == PF_OK && frame.keyframe != 0) {
                    if (!got_keyframe) {
                        kf_ms = elapsed_ms;
                    }
                    got_keyframe = true;
                    got_w = frame.width;
                    got_h = frame.height;
                }
                pf_session_get_displays(session, nullptr, 0, &count, &cur_active);
                if (cur_active == target && ack_ms < 0) {
                    ack_ms = elapsed_ms;
                }
                if (cur_active == target && got_keyframe) {
                    break;
                }
            }

            std::fprintf(stdout,
                         "  hot-switch #%zu: display %u -> %u (%s %ux%u) ack=%lld ms, keyframe=%lld ms, frame=%ux%u\n",
                         step + 1, current, target, displays[target].name, displays[target].width,
                         displays[target].height, static_cast<long long>(ack_ms), static_cast<long long>(kf_ms),
                         got_w, got_h);
            CHECK(cur_active == target);
            CHECK(got_keyframe);
            CHECK(got_w == displays[target].width && got_h == displays[target].height);
            current = cur_active;
        }

        pf_session_stats stats{};
        CHECK(pf_session_get_stats(session, &stats) == PF_OK);
        std::fprintf(stdout,
                     "  after 4 hot-switches: frames_received=%llu frames_lost=%llu invalid=%llu overflows=%llu "
                     "cursor_updates=%llu\n",
                     static_cast<unsigned long long>(stats.frames_received),
                     static_cast<unsigned long long>(stats.frames_lost),
                     static_cast<unsigned long long>(stats.datagrams_invalid),
                     static_cast<unsigned long long>(stats.queue_overflows),
                     static_cast<unsigned long long>(stats.cursor_updates_received));
        CHECK(stats.connected != 0);
        CHECK(stats.frames_received >= 5);
        CHECK(stats.frames_lost == 0);
        CHECK(stats.datagrams_invalid == 0);
        CHECK(stats.queue_overflows == 0);
    }

    // 真实硬件画面编码格式交集查询与运行期热切换验证
    if (!dup_denied) {
        pf_session_stats fstats{};
        CHECK(pf_session_get_stats(session, &fstats) == PF_OK);
        CHECK(fstats.common_format_mask != 0);
        const uint32_t active_bit = fstats.negotiated_chroma_444 != 0
            ? pf::net::codec_to_bit_444(fstats.negotiated_codec)
            : pf::net::codec_to_bit(fstats.negotiated_codec);
        CHECK((fstats.common_format_mask & active_bit) != 0);

        // 任一不在共同硬编/硬解掩码中的格式必须被拒绝
        struct FormatPair {
            pf_codec codec;
            bool chroma444;
            uint32_t bit;
        };
        const FormatPair all_formats[] = {
            {PF_CODEC_AV1, false, PF_FORMAT_BIT_AV1},
            {PF_CODEC_HEVC, false, PF_FORMAT_BIT_HEVC},
            {PF_CODEC_H264, false, PF_FORMAT_BIT_H264},
            {PF_CODEC_AV1, true, PF_FORMAT_BIT_AV1_444},
            {PF_CODEC_HEVC, true, PF_FORMAT_BIT_HEVC_444},
            {PF_CODEC_H264, true, PF_FORMAT_BIT_H264_444},
        };
        for (const FormatPair &fp : all_formats) {
            if ((fstats.common_format_mask & fp.bit) == 0) {
                CHECK(pf_session_select_format(session, fp.codec, fp.chroma444 ? 1u : 0u) == PF_ERR_UNSUPPORTED);
            }
        }

        // 若存在其他两端共同支持的硬件格式，逐一热切换并确认新格式关键帧成功硬解
        const pf_codec orig_codec = fstats.negotiated_codec;
        const bool orig_chroma444 = fstats.negotiated_chroma_444 != 0;
        for (const FormatPair &fp : all_formats) {
            if ((fstats.common_format_mask & fp.bit) == 0) {
                continue;
            }
            if (fp.codec == orig_codec && fp.chroma444 == orig_chroma444) {
                continue;
            }
            pf_frame drain{};
            while (pf_session_acquire_frame(session, 0, &drain) == PF_OK) {
            }
            const auto t0 = std::chrono::steady_clock::now();
            CHECK(pf_session_select_format(session, fp.codec, fp.chroma444 ? 1u : 0u) == PF_OK);

            bool switched_frame = false;
            const auto fmt_deadline = t0 + std::chrono::seconds(4);
            while (std::chrono::steady_clock::now() < fmt_deadline) {
                pf_frame frame{};
                const pf_result acq = pf_session_acquire_frame(session, 20, &frame);
                pf_session_stats cur{};
                pf_session_get_stats(session, &cur);
                if (acq == PF_OK && cur.negotiated_codec == fp.codec
                    && (cur.negotiated_chroma_444 != 0) == fp.chroma444) {
                    switched_frame = true;
                    break;
                }
            }
            std::fprintf(stdout, "  format hot-switch -> %s: %s\n",
                         pf::net::format_name(fp.codec, fp.chroma444).c_str(), switched_frame ? "ok" : "timeout");
            CHECK(switched_frame);
        }
        // 最后切回初始格式，验证 4:4:4 -> 4:2:0 也能无缝热切
        if (pf_session_select_format(session, orig_codec, orig_chroma444 ? 1u : 0u) == PF_OK) {
            bool restored_frame = false;
            const auto restore_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (std::chrono::steady_clock::now() < restore_deadline) {
                pf_frame frame{};
                const pf_result acq = pf_session_acquire_frame(session, 20, &frame);
                pf_session_stats cur{};
                pf_session_get_stats(session, &cur);
                if (acq == PF_OK && cur.negotiated_codec == orig_codec
                    && (cur.negotiated_chroma_444 != 0) == orig_chroma444) {
                    restored_frame = true;
                    break;
                }
            }
            std::fprintf(stdout, "  format hot-switch restore -> %s: %s\n",
                         pf::net::format_name(orig_codec, orig_chroma444).c_str(), restored_frame ? "ok" : "timeout");
            CHECK(restored_frame);
        }

        // 真实回环视口自适应动态编码分辨率验证（小窗降分辨率 + 大于物理屏时严格封顶于物理分辨率）
        if (count > 0 && displays[active].width > 960 && displays[active].height > 540) {
            const uint32_t phys_w = displays[active].width;
            const uint32_t phys_h = displays[active].height;
            const auto expected_small = pf::net::compute_target_encode_size(phys_w, phys_h, 960, 540);
            CHECK(pf_session_set_view_size(session, 960, 540) == PF_OK);
            bool got_downscaled = false;
            const auto down_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (std::chrono::steady_clock::now() < down_deadline) {
                pf_frame frame{};
                if (pf_session_acquire_frame(session, 20, &frame) == PF_OK && frame.width == expected_small.width
                    && frame.height == expected_small.height) {
                    got_downscaled = true;
                    break;
                }
            }
            std::fprintf(stdout, "  viewport adaptive downscale -> %ux%u (physical %ux%u): %s\n", expected_small.width,
                         expected_small.height, phys_w, phys_h, got_downscaled ? "ok" : "timeout");
            CHECK(got_downscaled);

            // 控制端视口设为 2 倍物理分辨率：被控端编码分辨率必须严格封顶回物理分辨率
            CHECK(pf_session_set_view_size(session, phys_w * 2u, phys_h * 2u) == PF_OK);
            bool got_capped_native = false;
            const auto cap_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (std::chrono::steady_clock::now() < cap_deadline) {
                pf_frame frame{};
                if (pf_session_acquire_frame(session, 20, &frame) == PF_OK && frame.width == phys_w
                    && frame.height == phys_h) {
                    got_capped_native = true;
                    break;
                }
            }
            std::fprintf(stdout, "  viewport adaptive physical cap -> %ux%u: %s\n", phys_w, phys_h,
                         got_capped_native ? "ok" : "timeout");
            CHECK(got_capped_native);
        }
    }

    pf_session_destroy(session);
}

void test_multimon_switch_cursor_and_reconnect()
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                         D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level,
                                         1, D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr) || !device) {
        std::fprintf(stderr, "skip multi-monitor cursor/reconnect test: no D3D11 hardware device\n");
        return;
    }

    struct InputCapture {
        std::mutex mu;
        std::vector<pf_input_event> events;
    } captured_input;

    const auto on_input_cb = [](const pf_input_event *ev, void *user) {
        if (ev == nullptr || user == nullptr) {
            return;
        }
        auto *cap = static_cast<InputCapture *>(user);
        const std::lock_guard<std::mutex> lock(cap->mu);
        cap->events.push_back(*ev);
    };

    const std::filesystem::path temp_dir = std::filesystem::current_path() / "test_multimon_host_identity";
    std::error_code ec;
    std::filesystem::create_directories(temp_dir, ec);
    const std::string data_dir_str = temp_dir.string();

    pf_host *host = nullptr;
    uint16_t chosen_port = 0;
    pf_result host_res = PF_ERR_DEVICE;
    for (uint16_t port = 44870; port < 44890; ++port) {
        pf_host_config hcfg{};
        hcfg.bind_address = "127.0.0.1";
        hcfg.allow_address = "127.0.0.1";
        hcfg.port = port;
        hcfg.capture_output = 0;
        hcfg.data_dir = data_dir_str.c_str();
        hcfg.device_id = "901234567";
        hcfg.access_code = "MMTEST88";
        hcfg.inject_input = 0u;
        hcfg.disable_clipboard = 1u;
        hcfg.on_input = on_input_cb;
        hcfg.on_input_user = &captured_input;
        host_res = pf_host_create(&hcfg, &host);
        if (host_res == PF_OK && host != nullptr) {
            chosen_port = port;
            break;
        }
    }
    if (host_res == PF_ERR_UNSUPPORTED || host_res == PF_ERR_NOT_FOUND) {
        std::filesystem::remove_all(temp_dir, ec);
        std::fprintf(stderr, "skip multi-monitor cursor/reconnect test: %s\n", pf_result_string(host_res));
        return;
    }
    CHECK(host_res == PF_OK && host != nullptr);
    if (host == nullptr) {
        std::filesystem::remove_all(temp_dir, ec);
        return;
    }

    pf_host_status hst{};
    CHECK(pf_host_get_status(host, &hst) == PF_OK);
    const std::string host_ep = "127.0.0.1:" + std::to_string(chosen_port);

    auto open_session = [&]() -> pf_session * {
        pf_session_config scfg{};
        scfg.host = host_ep.c_str();
        scfg.d3d11_device = device.Get();
        scfg.access_code = "MMTEST88";
        scfg.device_id = "901234567";
        scfg.cert_fingerprint = hst.cert_fingerprint;
        scfg.disable_audio = 1u;
        scfg.disable_clipboard = 1u;
        pf_session *s = nullptr;
        CHECK(pf_session_create(&scfg, &s) == PF_OK && s != nullptr);
        return s;
    };

    auto wait_active_display_and_visible_cursor = [&](pf_session *s, uint32_t expected_active, uint64_t &last_serial,
                                                      uint32_t &out_count) {
        std::vector<uint8_t> rgba(256u * 256u * 4u);
        bool disp_ok = false;
        bool cursor_seen = false;
        pf_cursor_shape latest_shape{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            pf_frame frame{};
            pf_session_acquire_frame(s, 10, &frame);
            uint32_t cnt = 0;
            uint32_t act = UINT32_MAX;
            if (pf_session_get_displays(s, nullptr, 0, &cnt, &act) == PF_OK && cnt >= 1 && act == expected_active) {
                out_count = cnt;
                disp_ok = true;
            }
            pf_cursor_shape shape{};
            if (pf_session_poll_cursor(s, last_serial, &shape, rgba.data(), rgba.size()) == PF_OK) {
                last_serial = shape.serial;
                latest_shape = shape;
                cursor_seen = true;
            }
            if (disp_ok && cursor_seen) {
                break;
            }
        }
        CHECK(disp_ok);
        CHECK(cursor_seen);
        if (cursor_seen) {
            // 多显示器切换与断线重连后光标必须保持可见且不误触发 FPS 相对锁定
            CHECK(latest_shape.visible == 1u);
            CHECK(latest_shape.relative_mode == 0u);
        }
    };

    auto verify_mouse_click_roundtrip = [&](pf_session *s, float x, float y) {
        size_t before = 0;
        {
            const std::lock_guard<std::mutex> lock(captured_input.mu);
            before = captured_input.events.size();
        }
        CHECK(pf_session_send_pointer_motion(s, x, y) == PF_OK);
        CHECK(pf_session_send_pointer_button(s, PF_MOUSE_BUTTON_LEFT, 1u) == PF_OK);
        CHECK(pf_session_send_pointer_button(s, PF_MOUSE_BUTTON_LEFT, 0u) == PF_OK);

        bool delivered = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                const std::lock_guard<std::mutex> lock(captured_input.mu);
                if (captured_input.events.size() >= before + 3) {
                    const pf_input_event &e0 = captured_input.events[before];
                    const pf_input_event &e1 = captured_input.events[before + 1];
                    const pf_input_event &e2 = captured_input.events[before + 2];
                    if (e0.type == PF_INPUT_POINTER_MOTION && e1.type == PF_INPUT_POINTER_BUTTON && e1.pressed == 1u
                        && e2.type == PF_INPUT_POINTER_BUTTON && e2.pressed == 0u) {
                        delivered = true;
                        break;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(delivered);
    };

    pf_session *session1 = open_session();
    if (session1 != nullptr) {
        uint64_t serial1 = 0;
        uint32_t disp_count = 0;
        wait_active_display_and_visible_cursor(session1, 0u, serial1, disp_count);
        verify_mouse_click_roundtrip(session1, 400.0f, 300.0f);

        if (disp_count >= 2) {
            const uint32_t second_disp = 1u;
            // 1) 切换到第 2 块显示器：验证光标不丢失、不误进相对模式，且鼠标移动与点击正常送达
            CHECK(pf_session_select_display(session1, second_disp) == PF_OK);
            wait_active_display_and_visible_cursor(session1, second_disp, serial1, disp_count);
            verify_mouse_click_roundtrip(session1, 640.0f, 360.0f);

            // 2) 再次切换回第 1 块显示器：验证光滑恢复、光标可见且点击正常
            CHECK(pf_session_select_display(session1, 0u) == PF_OK);
            wait_active_display_and_visible_cursor(session1, 0u, serial1, disp_count);
            verify_mouse_click_roundtrip(session1, 320.0f, 240.0f);

            // 3) 切到第 2 块显示器后断开并重连同一个被控端实例（不重启被控端）：验证重连后光标依然可见、点击正常
            CHECK(pf_session_select_display(session1, second_disp) == PF_OK);
            wait_active_display_and_visible_cursor(session1, second_disp, serial1, disp_count);
        }
        pf_session_destroy(session1);

        // 等待被控端完成旧连接清理后立刻发起新连接
        const auto disc_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < disc_deadline) {
            pf_host_status cur_hst{};
            if (pf_host_get_status(host, &cur_hst) == PF_OK && cur_hst.client_connected == 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }

        pf_session *session2 = open_session();
        if (session2 != nullptr) {
            uint64_t serial2 = 0;
            uint32_t disp_count2 = 0;
            const uint32_t expected_after_reconnect = disp_count >= 2 ? 1u : 0u;
            wait_active_display_and_visible_cursor(session2, expected_after_reconnect, serial2, disp_count2);
            verify_mouse_click_roundtrip(session2, 512.0f, 288.0f);
            pf_session_destroy(session2);
        }
        std::fprintf(stdout, "  multi-monitor switch + cursor visibility + disconnect/reconnect click test: ok\n");
    }

    pf_host_destroy(host);
    std::filesystem::remove_all(temp_dir, ec);
}
#endif

} // namespace

int main()
{
#ifdef _WIN32
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
    test_clipboard_protocol();
    test_clipboard_echo_filter();
    test_display_protocol();
    test_quic_e2e_clipboard_and_displays();
#ifdef _WIN32
    test_real_loopback_display_query_and_switch();
    test_multimon_switch_cursor_and_reconnect();
#endif

    if (g_failures != 0) {
        std::fprintf(stderr, "clipboard_and_display_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::fprintf(stdout, "clipboard_and_display_test: PASS\n");
    return 0;
}
