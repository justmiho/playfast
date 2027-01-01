// 被控端：采集一块屏幕、硬编、分包，用 UDP 发给控制端。
//
//   采集线程（自己的 D3D11 设备）                          控制线程
//   DXGI 采集 -> BGRA->NV12/AYUV -> 硬编 -> 分包 -> UDP 发出   QUIC 控制面（ngtcp2 + TLS 1.3 + SPAKE2 + 能力协商）
//                                                         收 client_report（仅已认证对端）：对时、求救、回 host_report
//   每帧后面按控制端报的丢包率加冗余包（FEC）                 收 nack（仅已认证对端）：把控制端没收到的包重发一遍
//
// 两个线程共用一个 UDP socket，控制面（QUIC）和媒体面（自研 UDP，外层 AES-256-GCM AEAD）按 RFC 9443 首字节分流。
// 只有在 QUIC 控制面完成认证且协商出共同硬件 codec 后，采集线程才会开始采集编码并用该会话导出的方向密钥向已认证对端加密发包；
// 控制端断开或超时后立刻停采停编并擦除媒体会话密钥。同一时间只服务一个控制端，后续连接通过控制面明确返回忙碌拒绝。

#include "../session.h"

#include "../encoder.h"
#include "../log.h"
#include "../net/abr_controller.h"
#if defined(PF_HAS_MINISKYDIVE_HOST)
#include "miniskydive_host_win.h"
#endif
#include "../net/audio_channel.h"
#include "../net/control_protocol.h"
#include "../net/cursor_shape.h"
#include "../net/fec.h"
#include "../net/identity.h"
#include "../net/input_arbiter.h"
#include "../net/input_channel.h"
#include "../net/media_crypto.h"
#include "../net/media_packet.h"
#include "../net/nat_traversal.h"
#include "../net/net_sim.h"
#include "../net/quic_control.h"
#include "../net/udp_socket.h"
#include "clipboard_monitor.h"
#include "d3d11_util.h"
#include "desktop_util.h"
#include "display_mode.h"
#include "dxgi_capture.h"
#include "file_transfer_win.h"
#include "hw_encoder.h"
#include "input_injector.h"
#include "local_host_marker.h"
#include "local_input_monitor.h"
#include "privacy_screen.h"
#include "video_converter.h"
#include "wasapi_capture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <malloc.h>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <vector>

namespace pf {

namespace {

using namespace pf::win;

constexpr uint32_t kDefaultBitrateKbps = 20000;
constexpr uint32_t kFrameRate = 60;
constexpr int64_t kFrameIntervalUs = (1000000 + kFrameRate - 1) / kFrameRate;
// 这么久没收到已认证控制端的 client_report 就当它异常掉线（它每 100 ms 发一个）。
constexpr int64_t kClientTimeoutUs = 3000000;
// 留着最近发过的多少帧，供控制端要重传。60 fps 下是半秒；控制端最多等 100 ms 就放弃了。
constexpr size_t kSentFrames = 32;
// 控制端连续拖拽窗口边框期间的编码器重建防抖窗口与最小重建间隔，避免高频连发 IDR 关键帧反而浪费带宽。
constexpr int64_t kViewResizeDebounceUs = 120000;
constexpr int64_t kMinViewRebuildIntervalUs = 240000;
// 无活跃控制端超过该宽限期后，彻底释放 D3D11 设备、采集/色彩转换/硬编管线、重传环与大缓冲，
// 既避免瞬断重连反复冷启动，又让空闲与断连后的 RAM/显存彻底回落。
constexpr int64_t kIdlePipelineReleaseUs = 6'000'000;
constexpr int kHostIdleSocketBufBytes = 256 << 10;
constexpr int kHostActiveSocketBufBytes = 4 << 20;
static_assert(net::kAeadOverhead == net::kMediaCipherOverhead, "kAeadOverhead must match MediaEncryptor overhead");

uint32_t clamp_u32(int64_t value)
{
    return static_cast<uint32_t>(std::clamp<int64_t>(value, 0, UINT32_MAX));
}

uint64_t now_ns()
{
    return static_cast<uint64_t>(std::max<int64_t>(now_us(), 1)) * 1000ull;
}

void copy_cstr(char *dst, size_t dst_cap, const std::string &src)
{
    if (dst == nullptr || dst_cap == 0) {
        return;
    }
    const size_t n = std::min(dst_cap - 1, src.size());
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

std::string read_local_host_name()
{
    wchar_t wbuf[256] = {};
    DWORD wlen = static_cast<DWORD>(std::size(wbuf));
    if (!GetComputerNameExW(ComputerNameDnsHostname, wbuf, &wlen) || wlen == 0) {
        wlen = static_cast<DWORD>(std::size(wbuf));
        if (!GetComputerNameW(wbuf, &wlen) || wlen == 0) {
            return {};
        }
    }
    const int utf8_len =
        WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
    if (utf8_len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(utf8_len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), out.data(), utf8_len, nullptr, nullptr);
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](unsigned char ch) { return ch < 0x20u || ch == 0x7Fu; }),
              out.end());
    if (out.size() > 127) {
        size_t cut = 127;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) {
            --cut;
        }
        out.resize(cut);
    }
    return out;
}

class StreamHost final : public Host {
public:
    StreamHost()
        : dropped_file_rx_([this](const std::vector<std::wstring> &top_paths) {
              if (clipboard_monitor_.running()) {
                  clipboard_monitor_.set_local_dropped_files(top_paths);
              }
          })
    {
    }

    ~StreamHost() override
    {
        stop_.store(true, std::memory_order_release);
        privacy_screen_.stop();
        if (remote_pull_coord_) {
            remote_pull_coord_->shutdown();
        }
        unlock_generation_.fetch_add(1, std::memory_order_acq_rel);
        wake_.notify_all();
#if defined(PF_HAS_MINISKYDIVE_HOST)
        agent_tx_.clear();
        if (miniskydive_) {
            miniskydive_->stop();
        }
#endif
        if (audio_thread_.joinable()) {
            audio_thread_.join();
        }
        if (capture_thread_.joinable()) {
            capture_thread_.join();
        }
        if (control_thread_.joinable()) {
            control_thread_.join();
        }
        {
            std::thread unlock_to_join;
            {
                const std::lock_guard<std::mutex> lock(unlock_mutex_);
                if (unlock_thread_.joinable()) {
                    unlock_to_join = std::move(unlock_thread_);
                }
            }
            if (unlock_to_join.joinable()) {
                unlock_to_join.join();
            }
        }
        local_input_monitor_.stop();
        clipboard_monitor_.stop();
        dropped_file_rx_.reset();
        display_mode_mgr_.restore_if_modified();
        if (local_host_marker_) {
            CloseHandle(local_host_marker_);
        }
    }

    pf_result init(const pf_host_config &config, bool ephemeral_port, std::string &error)
    {
        ephemeral_mode_ = ephemeral_port;
        pinned_codec_ = config.codec;
        if (pinned_codec_ != 0 && pinned_codec_ != PF_CODEC_H264 && pinned_codec_ != PF_CODEC_HEVC
            && pinned_codec_ != PF_CODEC_AV1) {
            error = "unknown codec";
            return PF_ERR_INVALID_ARGUMENT;
        }
        host_chroma_ = config.chroma;
        if (host_chroma_ != PF_CHROMA_420 && host_chroma_ != PF_CHROMA_444
            && host_chroma_ != PF_CHROMA_444_STRICT) {
            error = "unknown chroma mode";
            return PF_ERR_INVALID_ARGUMENT;
        }
        default_bitrate_kbps_ = config.bitrate_kbps != 0 ? config.bitrate_kbps : kDefaultBitrateKbps;
        bitrate_kbps_ = default_bitrate_kbps_;
        current_target_bitrate_kbps_.store(default_bitrate_kbps_, std::memory_order_relaxed);
        disable_abr_ = config.disable_abr != 0;
        {
            char *abr_buf = nullptr;
            size_t abr_len = 0;
            if (_dupenv_s(&abr_buf, &abr_len, "PF_ABR") == 0 && abr_buf != nullptr) {
                if (std::strcmp(abr_buf, "0") == 0) {
                    disable_abr_ = true;
                } else if (std::strcmp(abr_buf, "1") == 0) {
                    disable_abr_ = false;
                }
                std::free(abr_buf);
            }
        }
        min_bitrate_kbps_ = config.min_bitrate_kbps != 0 ? config.min_bitrate_kbps : 1500u;
        data_dir_ = config.data_dir != nullptr ? config.data_dir : "";
        on_input_ = config.on_input;
        on_input_user_ = config.on_input_user;
        inject_input_ = config.inject_input != 0;
        follow_input_desktop_ = config.follow_input_desktop != 0;
        input_injector_.set_follow_input_desktop(follow_input_desktop_);
        local_input_hold_ms_ = config.disable_local_input_hold != 0
            ? 0u
            : (config.local_input_hold_ms != 0 ? config.local_input_hold_ms : PF_DEFAULT_LOCAL_INPUT_HOLD_MS);
        input_arbiter_.set_hold_duration_us(static_cast<int64_t>(local_input_hold_ms_) * 1000ll);
        enable_audio_ = config.enable_audio != 0;
        audio_bitrate_kbps_ = config.audio_bitrate_kbps != 0
            ? std::clamp(config.audio_bitrate_kbps, 24u, 320u)
            : PF_AUDIO_DEFAULT_BITRATE_KBPS;
        enable_clipboard_ = config.disable_clipboard == 0;
        ensure_thread_per_monitor_dpi_aware();

        if (!find_desktop_output(config.capture_output, output_)) {
            error = "capture output " + std::to_string(config.capture_output) + " not found";
            return PF_ERR_NOT_FOUND;
        }
        initial_capture_output_ = config.capture_output;
        active_display_index_.store(config.capture_output);
        {
            std::vector<DesktopOutput> all_outputs;
            enumerate_desktop_outputs(all_outputs);
            display_count_.store(static_cast<uint32_t>(std::min<size_t>(all_outputs.size(), PF_MAX_DISPLAYS)));
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            input_geometry_.output_rect = output_.output_desc.DesktopCoordinates;
            const LONG rect_w = output_.output_desc.DesktopCoordinates.right - output_.output_desc.DesktopCoordinates.left;
            const LONG rect_h = output_.output_desc.DesktopCoordinates.bottom - output_.output_desc.DesktopCoordinates.top;
            input_geometry_.frame_width = rect_w > 0 ? static_cast<uint32_t>(rect_w) : 0u;
            input_geometry_.frame_height = rect_h > 0 ? static_cast<uint32_t>(rect_h) : 0u;
        }

        if (config.allow_address != nullptr && config.allow_address[0] != '\0') {
            net::Endpoint allowed;
            if (std::strchr(config.allow_address, ':') != nullptr
                || !net::resolve(config.allow_address, 1, allowed, error)) {
                error = std::string("allow_address is not an IPv4 address: ") + config.allow_address;
                return PF_ERR_INVALID_ARGUMENT;
            }
            allow_addr_ = allowed.addr;
            restrict_addr_ = true;
        }

        // 本机回环模式用纯内存临时身份，不读写磁盘上的持久身份目录；正式主机持久化加载/派生。
        if (ephemeral_port) {
            if (!net::generate_ephemeral_identity(identity_, error)) {
                return PF_ERR_INTERNAL;
            }
        } else {
            const std::string data_dir = config.data_dir != nullptr ? config.data_dir : "";
            if (!net::load_or_create_host_identity(data_dir, identity_, error)) {
                return PF_ERR_INTERNAL;
            }
        }
        if (config.device_id != nullptr && config.device_id[0] != '\0') {
            identity_.device_id = config.device_id;
        }
        if (config.access_code != nullptr && config.access_code[0] != '\0') {
            identity_.access_code = config.access_code;
        }

        const char *bind_ip =
            config.bind_address != nullptr && config.bind_address[0] != '\0' ? config.bind_address : "127.0.0.1";
        const uint16_t port = config.port != 0 || ephemeral_port ? config.port : uint16_t{PF_DEFAULT_PORT};
        if (!socket_.open(bind_ip, port, error)) {
            return PF_ERR_DEVICE;
        }
        // 空闲期缩小内核 Socket 缓冲，待客户端鉴权接入后再调大至 4 MiB。
        socket_.set_buffer_sizes(kHostIdleSocketBufBytes, kHostIdleSocketBufBytes);
        net::Endpoint bound;
        std::string ignored;
        const bool local_only = net::resolve(bind_ip, 1, bound, ignored) && bound.is_loopback();
        log(PF_LOG_INFO, "host: listening on UDP %s:%u (device_id=%s, cert=%s...)", bind_ip, socket_.port(),
            identity_.device_id.c_str(), identity_.cert_fingerprint.substr(0, 12).c_str());

        // 开发用：模拟坏网络（net/net_sim.h）。
        char text[128] = {};
        const DWORD length = GetEnvironmentVariableA("PF_NET_SIM", text, sizeof(text));
        if (length >= sizeof(text)) {
            error = "PF_NET_SIM is too long";
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (length != 0) {
            net::NetSimConfig sim;
            if (!net::parse_net_sim(text, sim, error)) {
                error = "PF_NET_SIM: " + error;
                return PF_ERR_INVALID_ARGUMENT;
            }
            if (sim.enabled()) {
                sim_ = std::make_unique<net::NetSim>(socket_, sim);
                log(PF_LOG_WARNING,
                    "host: PF_NET_SIM is set: outgoing video packets get %.2f%% loss, %.2f%% duplication, up to %u ms "
                    "jitter; %u ms delay each way; %u ms outage every %u ms (seed %u)",
                    sim.loss_percent, sim.dup_percent, sim.jitter_ms, sim.delay_ms, sim.outage_ms,
                    sim.outage_ms != 0 ? sim.period_ms : 0, sim.seed);
            }
        }
        // 开发用：PF_FEC=<百分比> 把冗余包的比例定死（0 = 不发）。不设就按控制端报的丢包率来。
        char fec_text[16] = {};
        const DWORD fec_length = GetEnvironmentVariableA("PF_FEC", fec_text, sizeof(fec_text));
        if (fec_length != 0) {
            char *end = nullptr;
            const unsigned long percent = std::strtoul(fec_text, &end, 10);
            if (fec_length >= sizeof(fec_text) || end == fec_text || *end != '\0' || percent > 100) {
                error = "PF_FEC must be a percentage between 0 and 100";
                return PF_ERR_INVALID_ARGUMENT;
            }
            fixed_fec_percent_ = static_cast<int>(percent);
            fec_percent_.store(static_cast<uint32_t>(percent));
            log(PF_LOG_WARNING, "host: PF_FEC is set: FEC overhead fixed at %lu%%", percent);
        }
        // 开发用：PF_REF_WINDOW=<帧数> 定参考帧窗口的大小。1 = 不留旧帧，控制端丢了帧只能发关键帧
        // （用来和参考帧失效对比）。不设用默认值。
        char window_text[16] = {};
        const DWORD window_length = GetEnvironmentVariableA("PF_REF_WINDOW", window_text, sizeof(window_text));
        if (window_length != 0) {
            char *end = nullptr;
            const unsigned long window = std::strtoul(window_text, &end, 10);
            if (window_length >= sizeof(window_text) || end == window_text || *end != '\0' || window < 1
                || window > kMaxReferenceWindow) {
                error = "PF_REF_WINDOW must be between 1 and " + std::to_string(kMaxReferenceWindow);
                return PF_ERR_INVALID_ARGUMENT;
            }
            reference_window_ = static_cast<uint32_t>(window);
            log(PF_LOG_WARNING, "host: PF_REF_WINDOW is set: asking the encoder for a reference window of %lu", window);
        }
        if (!local_only) {
            log(PF_LOG_INFO,
                "host: listening on non-loopback address; QUIC control authentication and AES-256-GCM media "
                "encryption are active");
        }

        // 采集、硬件编码能力探测和初始编码器在采集线程上初始化（D3D11/VPL 对象在哪个线程建就在哪个线程用），这里等结果。
        std::promise<pf_result> ready;
        std::future<pf_result> ready_future = ready.get_future();
        capture_thread_ = std::thread([this, promise = std::move(ready)]() mutable { capture_main(std::move(promise)); });
        const pf_result result = ready_future.get();
        if (result != PF_OK) {
            capture_thread_.join();
            error = error_;
            return result;
        }

        net::QuicHostConfig qcfg;
        qcfg.local = socket_.local_endpoint();
        qcfg.identity = identity_;
        qcfg.host_name = read_local_host_name();
        qcfg.host_platform = "windows";
        qcfg.host_codec_mask = host_codec_mask_;
        qcfg.pinned_codec = pinned_codec_;
        qcfg.host_chroma = host_chroma_;
        qcfg.default_bitrate_kbps = default_bitrate_kbps_;
        qcfg.reference_window = initial_reference_window_;
        qcfg.can_recover = initial_can_recover_;
        qcfg.restrict_addr = restrict_addr_;
        qcfg.allow_addr = allow_addr_;

#if defined(PF_HAS_MINISKYDIVE_HOST)
        miniskydive_ = std::make_unique<agent::MiniSkydiveHostProcess>(
            [this](uint8_t kind, std::vector<uint8_t> payload) {
                if (client_active_.load(std::memory_order_acquire)) {
                    agent_tx_.push(kind, std::move(payload));
                } else {
                    agent::secure_wipe(payload);
                }
            });
        miniskydive_->set_input_injection_allowed(inject_input_);
        miniskydive_->set_active_display(narrow(output_.output_desc.DeviceName));
#endif

        net::QuicHostCallbacks callbacks;
        if (!ephemeral_port && config.server_address && config.server_address[0]) {
            callbacks.peer_current = [this](const net::Endpoint &peer) {
                return signaling_.route().for_host_peer(peer).mode != PF_CONN_NONE;
            };
        }
        callbacks.on_prepare_capabilities = [this] {
            if (host_codec_mask_ == 0) {
                std::string probe_err;
                if (probe_host_capabilities(probe_err) == PF_OK) {
                    quic_host_.update_host_capabilities(host_codec_mask_, initial_reference_window_,
                                                        initial_can_recover_);
                } else {
                    log(PF_LOG_WARNING, "host: lazy encoder capability probe failed: %s", probe_err.c_str());
                }
            }
        };
        callbacks.on_authenticated = [this](const net::AuthenticatedPeer &peer) { on_client_authenticated(peer); };
        callbacks.on_disconnected = [this](const std::string &reason) { on_client_disconnected(reason); };
        callbacks.on_rejected = [](const net::Endpoint &from, const std::string &reason) {
            log(PF_LOG_WARNING, "host: rejected control connection from %s (%s)", net::to_string(from).c_str(),
                reason.c_str());
        };
        callbacks.on_clipboard = [this](const net::ClipboardMsg &msg) { on_remote_clipboard(msg); };
        callbacks.on_select_display = [this](const net::SelectDisplayMsg &msg) { on_remote_select_display(msg); };
        callbacks.on_select_format = [this](const net::SelectFormatMsg &msg) { on_remote_select_format(msg); };
        callbacks.on_set_view_size = [this](const net::SetViewSizeMsg &msg) { on_remote_set_view_size(msg); };
        callbacks.on_set_bitrate = [this](const net::SetBitrateMsg &msg) { on_remote_set_bitrate(msg); };
        callbacks.on_set_display_mode = [this](const net::SetDisplayModeMsg &msg) { on_remote_set_display_mode(msg); };
        callbacks.on_unlock_request = [this](net::UnlockRequestMsg &&msg) { on_remote_unlock_request(std::move(msg)); };
        callbacks.on_set_privacy_screen = [this](const net::SetPrivacyScreenMsg &msg) {
            on_remote_set_privacy_screen(msg);
        };
        callbacks.on_file_clipboard_manifest = [this](const net::FileClipboardManifestMsg &msg) {
            on_remote_file_clipboard_manifest(msg);
        };
        callbacks.on_file_pull_request = [this](const net::FilePullRequestMsg &msg) {
            on_remote_file_pull_request(msg);
        };
        callbacks.on_bulk_stream_data = [this](int64_t stream_id, const uint8_t *data, size_t len, bool fin) {
            on_remote_bulk_stream_data(stream_id, data, len, fin);
        };
        callbacks.on_bulk_stream_closed = [this](int64_t stream_id, bool aborted) {
            on_remote_bulk_stream_closed(stream_id, aborted);
        };
#if defined(PF_HAS_MINISKYDIVE_HOST)
        callbacks.on_agent_message = [this](std::vector<uint8_t> raw) {
            uint8_t kind = 0;
            std::vector<uint8_t> body;
            if (agent::decode_tunnel_frame(raw, kind, body) && miniskydive_) {
                if (!miniskydive_->send(kind, body)) {
                    const std::string status = "{\"available\":false,\"error\":\"MiniSkydive runtime unavailable\"}";
                    agent_tx_.push(agent::msg_host_status,
                                   std::vector<uint8_t>(status.begin(), status.end()));
                }
            }
            agent::secure_wipe(body);
            agent::secure_wipe(raw);
        };
#endif
        if (!quic_host_.start(qcfg, std::move(callbacks), error)) {
            stop_.store(true);
            wake_.notify_all();
            capture_thread_.join();
            return PF_ERR_INTERNAL;
        }

        if (!ephemeral_port && config.server_address != nullptr && config.server_address[0] != '\0') {
            const bool allow_reassign = (config.device_id == nullptr || config.device_id[0] == '\0');
            const std::string srv_key = config.server_key != nullptr ? config.server_key : "";
            auto on_reassigned = [this](const std::string &new_id) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    identity_.device_id = new_id;
                }
                quic_host_.update_host_device_id(new_id);
                net::HostIdentity updated{};
                std::string save_err;
                if (!net::update_host_identity(data_dir_, &new_id, nullptr, updated, save_err)) {
                    log(PF_LOG_WARNING, "host: failed to persist reassigned device ID %s: %s", new_id.c_str(),
                        save_err.c_str());
                }
            };
            if (!signaling_.init(config.server_address, srv_key, socket_.port(), identity_, allow_reassign,
                                 std::move(on_reassigned), error)) {
                stop_.store(true);
                wake_.notify_all();
                capture_thread_.join();
                return PF_ERR_INVALID_ARGUMENT;
            }
        }

        // 本地键鼠监控与剪贴板监听推迟到有已认证控制端接入时再启动，空闲期零额外线程、零全局唤醒。
        if (enable_audio_) {
            audio_thread_ = std::thread([this] { audio_main(); });
        }
        local_host_marker_ =
            CreateEventA(nullptr, TRUE, FALSE, local_host_marker_name(identity_.cert_fingerprint).c_str());
        control_thread_ = std::thread([this] { control_main(); });
        return PF_OK;
    }

    pf_result disconnect_client() override
    {
        disconnect_requested_.store(true, std::memory_order_release);
        return PF_OK;
    }

    pf_result status(pf_host_status &out, std::string &error) const override
    {
        out = {};
        out.port = socket_.port();
        out.frames_sent = frames_sent_.load();
        out.bytes_sent = bytes_sent_.load();
        out.keyframes_sent = keyframes_sent_.load();
        out.packets_retransmitted = packets_retransmitted_.load();
        out.fec_packets_sent = fec_packets_sent_.load();
        out.fec_percent = fec_percent_.load();
        out.recovery_frames_sent = recovery_frames_sent_.load();
        out.input_events_received = input_events_received_.load();
        out.input_packets_received = input_packets_received_.load();
        out.audio_enabled = enable_audio_ ? 1u : 0u;
        out.audio_frames_sent = audio_frames_sent_.load();
        out.audio_bytes_sent = audio_bytes_sent_.load();
        out.cursor_updates_sent = cursor_updates_sent_.load();
        const net::LocalInputArbiterSnapshot arb = input_arbiter_.snapshot(now_us());
        out.local_input_blocked = arb.blocked ? 1u : 0u;
        out.local_input_remaining_ms = arb.remaining_ms;
        out.local_input_preemptions = arb.preemptions;
        out.input_events_suppressed = arb.suppressed_events;
        out.clipboard_enabled = enable_clipboard_ ? 1u : 0u;
        out.clipboard_sent = clipboard_sent_.load();
        out.clipboard_received = clipboard_received_.load();
        out.active_display_index = active_display_index_.load();
        out.display_count = display_count_.load();
        out.signaling_online = signaling_.online() ? 1u : 0u;
        out.target_bitrate_kbps = current_target_bitrate_kbps_.load(std::memory_order_relaxed);
        out.capture_width = capture_width_atomic_.load(std::memory_order_relaxed);
        out.capture_height = capture_height_atomic_.load(std::memory_order_relaxed);
        out.encode_width = encode_width_atomic_.load(std::memory_order_relaxed);
        out.encode_height = encode_height_atomic_.load(std::memory_order_relaxed);
        out.privacy_screen_supported = (!ephemeral_mode_ && PrivacyScreen::is_supported()) ? 1u : 0u;
        out.privacy_screen_enabled = privacy_screen_.enabled() ? 1u : 0u;

        const std::lock_guard<std::mutex> lock(mutex_);
        copy_cstr(out.device_id, sizeof(out.device_id), identity_.device_id);
        copy_cstr(out.access_code, sizeof(out.access_code), identity_.access_code);
        copy_cstr(out.cert_fingerprint, sizeof(out.cert_fingerprint), identity_.cert_fingerprint);
        out.clients_accepted = client_generation_;
        out.client_connected = client_.active ? 1u : 0u;
        out.negotiated_codec = client_.active ? client_.codec : static_cast<pf_codec>(0);
        out.negotiated_chroma_444 = (client_.active && client_.chroma_444) ? 1u : 0u;
        if (client_.active) {
            const auto r = signaling_.route().snapshot();
            if (r.matches(client_.endpoint)) {
                out.connection_mode = r.mode;
                std::snprintf(out.client_address, sizeof(out.client_address), "%s[%s]",
                              net::to_string(r.wire_target).c_str(),
                              out.connection_mode == PF_CONN_RELAY ? "relay" : "p2p");
            } else {
                out.connection_mode = PF_CONN_DIRECT;
                std::snprintf(out.client_address, sizeof(out.client_address), "%s",
                              net::to_string(client_.endpoint).c_str());
            }
        } else {
            out.connection_mode = PF_CONN_NONE;
        }
        if (failed_) {
            error = error_;
            return PF_ERR_DEVICE;
        }
        return PF_OK;
    }

private:
    struct Client {
        bool active = false;
        net::Endpoint endpoint;
        uint32_t id = 0;
        uint32_t stream_id = 0;
        uint32_t codec_mask = 0;
        pf_codec preferred_codec = static_cast<pf_codec>(0);
        pf_chroma preferred_chroma = PF_CHROMA_420;
        pf_codec codec = static_cast<pf_codec>(0);
        bool chroma_444 = false;
        uint32_t bitrate_kbps = kDefaultBitrateKbps;
        bool disable_abr = false;
        uint32_t view_width = 0;
        uint32_t view_height = 0;
        uint32_t refresh_request = 0;
        uint32_t loss_permille = 0;
        bool nack_disabled = false;
        int64_t last_seen_us = 0;
    };

    // refresh_ 里怎么放控制端的求救：有没有、要的是哪一种、它手里最新的好帧（低 32 位）。
    static constexpr uint64_t kRefreshPending = 1ull << 63;
    static constexpr uint64_t kRefreshRecover = 1ull << 62; // 带着最新的好帧：可以用参考帧失效；否则只能是关键帧

    // 根据当前采集物理分辨率与客户端视口大小计算目标编码分辨率，并同步更新 ABR 标称码率上限（绝不嵌套持锁）。
    void resolve_pipeline_target(uint32_t capture_w, uint32_t capture_h, uint32_t &out_encode_w,
                                 uint32_t &out_encode_h, uint32_t &out_bitrate_kbps)
    {
        bool active = false;
        bool client_disable_abr = false;
        uint32_t view_w = 0;
        uint32_t view_h = 0;
        uint32_t base_kbps = default_bitrate_kbps_;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (client_.active) {
                active = true;
                view_w = client_.view_width;
                view_h = client_.view_height;
                base_kbps = client_.bitrate_kbps;
                client_disable_abr = client_.disable_abr;
            }
        }
        const net::EncodeDimensions dim = net::compute_target_encode_size(capture_w, capture_h, view_w, view_h);
        out_encode_w = dim.width;
        out_encode_h = dim.height;
        const bool effective_abr = !(disable_abr_ || client_disable_abr);
        const uint32_t scaled_max_kbps = effective_abr
            ? net::scale_bitrate_for_resolution(base_kbps, capture_w, capture_h, out_encode_w, out_encode_h,
                                                min_bitrate_kbps_)
            : base_kbps;
        if (active) {
            const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
            out_bitrate_kbps = abr_.update_max_bitrate_kbps(scaled_max_kbps, true);
            current_target_bitrate_kbps_.store(out_bitrate_kbps, std::memory_order_relaxed);
        } else {
            out_bitrate_kbps = scaled_max_kbps;
            current_target_bitrate_kbps_.store(out_bitrate_kbps, std::memory_order_relaxed);
        }
        pending_abr_bitrate_kbps_.store(0, std::memory_order_release);
    }

    // 按当前采集物理尺寸、目标编码尺寸和协商出的 codec / 色度模式 / 码率建（或重建）硬编与 GPU 缩放色彩转换管线。
    pf_result build_pipeline(uint32_t capture_width, uint32_t capture_height, uint32_t encode_width,
                             uint32_t encode_height, pf_codec codec, bool chroma_444, uint32_t bitrate_kbps,
                             std::string &error)
    {
        encoder_.reset();
        converter_.reset();

        EncoderConfig config;
        config.codec = codec;
        config.chroma_444 = chroma_444;
        config.width = encode_width;
        config.height = encode_height;
        config.fps_num = kFrameRate;
        config.fps_den = 1;
        config.bitrate_kbps = bitrate_kbps;
        config.reference_window = reference_window_;

        bool unsupported = false;
        encoder_ = create_hw_encoder(device_, config, unsupported, error);
        if (!encoder_) {
            return unsupported ? PF_ERR_UNSUPPORTED : PF_ERR_DEVICE;
        }

        converter_ = VideoConverter::create(device_, capture_width, capture_height, encode_width, encode_height,
                                            kFrameRate, 1, error, encoder_->input_format());
        if (!converter_) {
            encoder_.reset();
            return PF_ERR_DEVICE;
        }

        codec_ = codec;
        chroma_444_ = chroma_444;
        bitrate_kbps_ = bitrate_kbps;
        pipeline_capture_width_ = capture_width;
        pipeline_capture_height_ = capture_height;
        pipeline_width_ = encode_width;
        pipeline_height_ = encode_height;
        capture_width_atomic_.store(capture_width, std::memory_order_relaxed);
        capture_height_atomic_.store(capture_height, std::memory_order_relaxed);
        encode_width_atomic_.store(encode_width, std::memory_order_relaxed);
        encode_height_atomic_.store(encode_height, std::memory_order_relaxed);
        DXGI_OUTPUT_DESC fresh_desc{};
        RECT fresh_rect = output_.output_desc.DesktopCoordinates;
        if (output_.output && SUCCEEDED(output_.output->GetDesc(&fresh_desc))) {
            fresh_rect = fresh_desc.DesktopCoordinates;
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            input_geometry_.frame_width = encode_width;
            input_geometry_.frame_height = encode_height;
            input_geometry_.output_rect = fresh_rect;
            pending_host_codec_mask_ = host_codec_mask_;
            pending_active_codec_ = codec_;
            pending_active_chroma_444_ = chroma_444_;
            pending_reference_window_ = static_cast<uint8_t>(encoder_->reference_window());
            pending_can_recover_ = encoder_->can_recover();
        }
        host_caps_dirty_.store(true, std::memory_order_release);
        stream_caps_dirty_.store(true, std::memory_order_release);
        return PF_OK;
    }

    // 带硬件安全兜底的自适应管线构建：万一特定显卡驱动不接受某档缩小尺寸，自动回退到物理采集分辨率而不中断会话。
    pf_result build_pipeline_adaptive(uint32_t capture_width, uint32_t capture_height, uint32_t encode_width,
                                      uint32_t encode_height, pf_codec codec, bool chroma_444, uint32_t bitrate_kbps,
                                      std::string &error)
    {
        const pf_result r = build_pipeline(capture_width, capture_height, encode_width, encode_height, codec,
                                           chroma_444, bitrate_kbps, error);
        if (r == PF_OK || (encode_width == capture_width && encode_height == capture_height)) {
            return r;
        }
        log(PF_LOG_WARNING,
            "host: hardware encoder rejected scaled resolution %ux%u (%s); falling back to physical %ux%u",
            encode_width, encode_height, error.c_str(), capture_width, capture_height);
        uint32_t base_kbps = default_bitrate_kbps_;
        bool active = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (client_.active) {
                active = true;
                base_kbps = client_.bitrate_kbps;
            }
        }
        uint32_t fallback_kbps = base_kbps;
        if (active) {
            const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
            fallback_kbps = abr_.update_max_bitrate_kbps(base_kbps, true);
            current_target_bitrate_kbps_.store(fallback_kbps, std::memory_order_relaxed);
        }
        pending_abr_bitrate_kbps_.store(0, std::memory_order_release);
        return build_pipeline(capture_width, capture_height, capture_width, capture_height, codec, chroma_444,
                              fallback_kbps, error);
    }

    // 用临时 D3D11 设备探测当前显卡硬编能力并立即释放：避免常驻任何显存/管线资源。
    pf_result probe_host_capabilities(std::string &error)
    {
        const LONG rect_w = output_.output_desc.DesktopCoordinates.right - output_.output_desc.DesktopCoordinates.left;
        const LONG rect_h = output_.output_desc.DesktopCoordinates.bottom - output_.output_desc.DesktopCoordinates.top;
        const uint32_t probe_w = rect_w > 0 ? static_cast<uint32_t>(rect_w) : 1920u;
        const uint32_t probe_h = rect_h > 0 ? static_cast<uint32_t>(rect_h) : 1080u;

        ComPtr<ID3D11Device> probe_device;
        ComPtr<ID3D11DeviceContext> probe_context;
        const HRESULT hr = create_device(output_.adapter.Get(), probe_device, probe_context);
        if (FAILED(hr)) {
            error = "D3D11CreateDevice on the capture adapter failed: " + hresult_string(hr);
            return PF_ERR_DEVICE;
        }

        const uint32_t mask = probe_hw_encoder_codecs(probe_device, probe_w, probe_h);
        probe_context.Reset();
        probe_device.Reset();

        if (mask == 0) {
            error = "no hardware encoder available on this GPU (adapter: " + narrow(output_.adapter_desc.Description)
                + ")";
            return PF_ERR_UNSUPPORTED;
        }
        if (pinned_codec_ != 0
            && (mask & (net::codec_to_bit(pinned_codec_) | net::codec_to_bit_444(pinned_codec_))) == 0) {
            error = std::string("requested hardware encoder ") + net::codec_name(pinned_codec_)
                + " is not supported on this GPU (available: " + net::codec_mask_to_string(mask) + ")";
            return PF_ERR_UNSUPPORTED;
        }
        if (host_chroma_ == PF_CHROMA_444_STRICT) {
            const uint32_t req_444_mask =
                pinned_codec_ != 0 ? net::codec_to_bit_444(pinned_codec_) : net::kCodecMask444;
            if ((mask & req_444_mask) == 0) {
                error = "strict hardware 4:4:4 encoding requested, but not supported on this GPU (available: "
                    + net::codec_mask_to_string(mask) + ")";
                return PF_ERR_UNSUPPORTED;
            }
        }
        host_codec_mask_ = mask;
        log(PF_LOG_INFO, "host: hardware encode capabilities: %s (pinned: %s, chroma: %s)",
            net::codec_mask_to_string(host_codec_mask_).c_str(),
            pinned_codec_ != 0 ? net::codec_name(pinned_codec_) : "auto", net::chroma_name(host_chroma_));
        return PF_OK;
    }

    // 默认自动模式下，启动期完全不创建 D3D11 设备也不加载 VPL/GPU UMD，直到首个客户端发起 QUIC 握手时才按需探测；
    // 仅当调用方显式指定 --codec 或 --chroma 444-strict 时才在启动期做一次探完即放校验以便尽早报错。
    pf_result capture_init(std::string &error)
    {
        const LONG rect_w = output_.output_desc.DesktopCoordinates.right - output_.output_desc.DesktopCoordinates.left;
        const LONG rect_h = output_.output_desc.DesktopCoordinates.bottom - output_.output_desc.DesktopCoordinates.top;
        const uint32_t probe_w = rect_w > 0 ? static_cast<uint32_t>(rect_w) : 1920u;
        const uint32_t probe_h = rect_h > 0 ? static_cast<uint32_t>(rect_h) : 1080u;

        capture_width_atomic_.store(probe_w, std::memory_order_relaxed);
        capture_height_atomic_.store(probe_h, std::memory_order_relaxed);
        encode_width_atomic_.store(probe_w, std::memory_order_relaxed);
        encode_height_atomic_.store(probe_h, std::memory_order_relaxed);
        initial_reference_window_ =
            static_cast<uint8_t>(std::clamp<uint32_t>(reference_window_, 1u, kMaxReferenceWindow));
        initial_can_recover_ = (reference_window_ > 1u);
        host_caps_dirty_.store(false, std::memory_order_release);
        stream_caps_dirty_.store(false, std::memory_order_release);

        if (pinned_codec_ != 0 || host_chroma_ == PF_CHROMA_444_STRICT) {
            return probe_host_capabilities(error);
        }
        log(PF_LOG_INFO, "host: GPU capability probe and capture/encode pipeline deferred until first client connects");
        return PF_OK;
    }

    // 采集线程调用：首个客户端连入或空闲回收后重连时，按需创建 D3D11 设备与 DXGI 桌面采集。
    bool ensure_capture_device(std::string &error)
    {
        if (device_ && capture_) {
            return true;
        }
        encoder_.reset();
        converter_.reset();
        capture_.reset();
        device_.Reset();
        pipeline_capture_width_ = 0;
        pipeline_capture_height_ = 0;
        pipeline_width_ = 0;
        pipeline_height_ = 0;

        // 刷新当前输出句柄与坐标（若空闲期间副显示器被拔除则自动回退到初始/主显示器，避免重连永久失败）。
        DesktopOutput refreshed_output;
        const uint32_t current_idx = active_display_index_.load(std::memory_order_acquire);
        if (find_desktop_output(current_idx, refreshed_output)) {
            output_ = std::move(refreshed_output);
        } else if (find_desktop_output(initial_capture_output_, refreshed_output)) {
            output_ = std::move(refreshed_output);
            active_display_index_.store(initial_capture_output_, std::memory_order_release);
            display_list_dirty_.store(true, std::memory_order_release);
        } else if (find_desktop_output(0, refreshed_output)) {
            output_ = std::move(refreshed_output);
            active_display_index_.store(0, std::memory_order_release);
            display_list_dirty_.store(true, std::memory_order_release);
        }

        ComPtr<ID3D11DeviceContext> context;
        const HRESULT hr = create_device(output_.adapter.Get(), device_, context);
        if (FAILED(hr)) {
            error = "D3D11CreateDevice on the capture adapter failed: " + hresult_string(hr);
            return false;
        }
        capture_ = DxgiCapture::create(device_, output_, error, follow_input_desktop_);
        if (!capture_) {
            device_.Reset();
            return false;
        }
        log(PF_LOG_INFO, "capture: %s on %s, %ux%u", narrow(output_.output_desc.DeviceName).c_str(),
            narrow(output_.adapter_desc.Description).c_str(), capture_->width(), capture_->height());
        return true;
    }

    // 采集线程调用：空闲宽限期满后彻底释放全部 GPU 资源与高水位堆缓冲。
    void release_idle_pipeline(EncodedFrame &encoded, std::vector<uint8_t> &frame_data)
    {
        encoder_.reset();
        converter_.reset();
        capture_.reset();
        device_.Reset();
        pipeline_capture_width_ = 0;
        pipeline_capture_height_ = 0;
        pipeline_width_ = 0;
        pipeline_height_ = 0;
        std::vector<uint8_t>().swap(encoded.data);
        std::vector<uint8_t>().swap(frame_data);
        {
            const std::lock_guard<std::mutex> lock(sent_mutex_);
            for (SentFrame &sent : sent_) {
                sent.valid = false;
                std::vector<uint8_t>().swap(sent.data);
            }
        }
        {
            const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
            std::string().swap(pending_clipboard_tx_);
            pending_file_manifest_tx_.reset();
            pending_pull_requests_tx_.clear();
            pending_bulk_streams_.clear();
            clipboard_tx_dirty_.store(false, std::memory_order_release);
        }
        {
            const std::lock_guard<std::mutex> lock(cursor_mutex_);
            latest_cursor_ = {};
            has_latest_cursor_ = false;
        }
        cursor_dirty_.store(false, std::memory_order_release);
        center_pointer_pending_.store(false, std::memory_order_release);
        socket_.set_buffer_sizes(kHostIdleSocketBufBytes, kHostIdleSocketBufBytes);
        _heapmin();
        HeapCompact(GetProcessHeap(), 0);
        SetProcessWorkingSetSizeEx(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0);
        log(PF_LOG_INFO, "host: idle grace period elapsed; released capture/encode GPU pipeline and buffers");
    }

    // 采集线程调用：热切换 DXGI 显示器输出，按需重建设备/色彩转换/硬编管线，更新坐标映射并要求立即发关键帧。
    bool switch_capture_output(uint32_t target_index, bool &want_keyframe, bool &want_recover, std::string &fatal_error)
    {
        // 切屏前恢复此前在旧显示器上临时修改过的物理分辨率。
        display_mode_mgr_.restore_if_modified();

        DesktopOutput next_output;
        if (!find_desktop_output(target_index, next_output)) {
            log(PF_LOG_WARNING, "host: requested display %u not found; keeping display %u", target_index,
                active_display_index_.load());
            display_list_dirty_.store(true, std::memory_order_release);
            return true;
        }

        const bool same_adapter =
            (next_output.adapter_desc.AdapterLuid.LowPart == output_.adapter_desc.AdapterLuid.LowPart
             && next_output.adapter_desc.AdapterLuid.HighPart == output_.adapter_desc.AdapterLuid.HighPart);

        net::NormalizedCursor preserved_cursor_shape{};
        const bool have_preserved_shape =
            (capture_ != nullptr && capture_->export_cached_shape(preserved_cursor_shape));

        capture_->release_frame();
        std::unique_ptr<DxgiCapture> next_capture;
        ComPtr<ID3D11Device> next_device = device_;
        std::string err;

        if (same_adapter) {
            // 同适配器：先释放旧输出 duplication 再打开新输出（部分驱动同时打开两个 duplication 会受限）。
            capture_.reset();
            next_capture = DxgiCapture::create(device_, next_output, err, follow_input_desktop_);
            if (!next_capture) {
                log(PF_LOG_WARNING, "host: failed to switch to display %u (%s); restoring display %u", target_index,
                    err.c_str(), active_display_index_.load());
                capture_ = DxgiCapture::create(device_, output_, err, follow_input_desktop_);
                if (!capture_) {
                    fatal_error = "failed to restore previous display capture: " + err;
                    return false;
                }
                if (have_preserved_shape) {
                    capture_->seed_shape_cache(preserved_cursor_shape);
                }
                display_list_dirty_.store(true, std::memory_order_release);
                return true;
            }
        } else {
            ComPtr<ID3D11Device> candidate_dev;
            ComPtr<ID3D11DeviceContext> candidate_ctx;
            const HRESULT hr = create_device(next_output.adapter.Get(), candidate_dev, candidate_ctx);
            if (FAILED(hr)) {
                log(PF_LOG_WARNING, "host: cannot create D3D11 device on display %u adapter (%s); keeping display %u",
                    target_index, hresult_string(hr).c_str(), active_display_index_.load());
                display_list_dirty_.store(true, std::memory_order_release);
                return true;
            }
            next_capture = DxgiCapture::create(candidate_dev, next_output, err, follow_input_desktop_);
            if (!next_capture) {
                log(PF_LOG_WARNING, "host: failed to capture display %u (%s); keeping display %u", target_index,
                    err.c_str(), active_display_index_.load());
                display_list_dirty_.store(true, std::memory_order_release);
                return true;
            }
            const uint32_t candidate_mask =
                probe_hw_encoder_codecs(candidate_dev, next_capture->width(), next_capture->height());
            uint32_t client_mask = 0;
            pf_codec client_pref_codec = static_cast<pf_codec>(0);
            pf_chroma client_pref_chroma = PF_CHROMA_420;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (client_.active) {
                    client_mask = client_.codec_mask;
                    client_pref_codec = client_.preferred_codec;
                    client_pref_chroma = client_.preferred_chroma;
                }
            }

            pf_codec next_codec = codec_;
            bool next_chroma_444 = chroma_444_;
            const uint32_t needed_bit = chroma_444_ ? net::codec_to_bit_444(codec_) : net::codec_to_bit(codec_);
            const uint32_t effective_client_mask = client_mask != 0 ? client_mask : candidate_mask;
            if ((candidate_mask & effective_client_mask & needed_bit) == 0) {
                // 跨显卡切屏（例如从支持 4:4:4 / AV1 的独显外接屏切到仅支持 HEVC/H.264 4:2:0 的 AMD 核显内屏，或反之）：
                // 按目标显卡与当前控制端能力自动重协商最优硬件格式，严守零软编底线。
                const net::NegotiatedStreamFormat renegotiated =
                    net::negotiate_stream_format(candidate_mask, effective_client_mask, pinned_codec_, host_chroma_,
                                                 client_pref_codec, client_pref_chroma);
                if (renegotiated.codec == 0) {
                    log(PF_LOG_WARNING,
                        "host: display %u adapter '%s' has no compatible hardware encoder with client (adapter: %s, "
                        "active: %s); keeping display %u",
                        target_index, narrow(next_output.adapter_desc.Description).c_str(),
                        net::codec_mask_to_string(candidate_mask).c_str(),
                        net::format_name(codec_, chroma_444_).c_str(), active_display_index_.load());
                    display_list_dirty_.store(true, std::memory_order_release);
                    return true;
                }
                log(PF_LOG_INFO, "host: display %u adapter '%s' switching hardware format %s -> %s", target_index,
                    narrow(next_output.adapter_desc.Description).c_str(),
                    net::format_name(codec_, chroma_444_).c_str(),
                    net::format_name(renegotiated.codec, renegotiated.chroma_444).c_str());
                next_codec = renegotiated.codec;
                next_chroma_444 = renegotiated.chroma_444;
            }
            capture_.reset();
            next_device = std::move(candidate_dev);
            host_codec_mask_ = candidate_mask;
            codec_ = next_codec;
            chroma_444_ = next_chroma_444;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (client_.active) {
                    client_.codec = codec_;
                    client_.chroma_444 = chroma_444_;
                }
            }
        }

        device_ = std::move(next_device);
        output_ = std::move(next_output);
        capture_ = std::move(next_capture);
        if (have_preserved_shape) {
            capture_->seed_shape_cache(preserved_cursor_shape);
        }
        active_display_index_.store(target_index, std::memory_order_release);
        if (same_adapter) {
            // 探测前先释放旧编码器与色彩转换器，避免 2x 显存峰值或触发消费级 NVENC 并发会话上限。
            encoder_.reset();
            converter_.reset();
            const uint32_t refreshed_mask =
                probe_hw_encoder_codecs(device_, capture_->width(), capture_->height());
            if (refreshed_mask != 0) {
                host_codec_mask_ = refreshed_mask;
            }
        }

        uint32_t next_enc_w = capture_->width();
        uint32_t next_enc_h = capture_->height();
        uint32_t next_kbps = bitrate_kbps_;
        resolve_pipeline_target(capture_->width(), capture_->height(), next_enc_w, next_enc_h, next_kbps);
        if (build_pipeline_adaptive(capture_->width(), capture_->height(), next_enc_w, next_enc_h, codec_, chroma_444_,
                                    next_kbps, err)
            != PF_OK) {
            fatal_error = "failed to rebuild encoder after switching display: " + err;
            return false;
        }
        {
            const std::lock_guard<std::mutex> lock(sent_mutex_);
            for (SentFrame &sent : sent_) {
                sent.valid = false;
            }
        }
        want_keyframe = true;
        want_recover = false;
        center_pointer_pending_.store(true, std::memory_order_release);
        cursor_reset_pending_.store(true, std::memory_order_release);
        display_modes_dirty_.store(true, std::memory_order_release);
        capture_->poll_cursor_state();
        if (capture_->has_cursor()) {
            publish_cursor(capture_->cursor());
        } else {
            net::NormalizedCursor visible_default{};
            visible_default.visible = true;
            visible_default.relative_mode = false;
            publish_cursor(visible_default);
        }
        display_list_dirty_.store(true, std::memory_order_release);
        log(PF_LOG_INFO, "host: switched capture display to #%u (%s, %ux%u, rect=%ld,%ld..%ld,%ld)", target_index,
            narrow(output_.output_desc.DeviceName).c_str(), capture_->width(), capture_->height(),
            output_.output_desc.DesktopCoordinates.left, output_.output_desc.DesktopCoordinates.top,
            output_.output_desc.DesktopCoordinates.right, output_.output_desc.DesktopCoordinates.bottom);
        return true;
    }

    // 采集线程调用：热切换硬件视频编码格式（codec + 4:2:0 / 4:4:4），仅允许两端均支持硬编/硬解的格式。
    bool switch_encode_format(pf_codec target_codec, bool target_chroma_444, bool &want_keyframe, bool &want_recover,
                              std::string &fatal_error)
    {
        const uint32_t eff_host = net::effective_host_codec_mask(host_codec_mask_, pinned_codec_, host_chroma_);
        uint32_t client_mask = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (client_.active) {
                client_mask = client_.codec_mask;
            }
        }
        const uint32_t req_bit = target_chroma_444 ? net::codec_to_bit_444(target_codec) : net::codec_to_bit(target_codec);
        if (req_bit == 0 || (eff_host & req_bit) == 0 || (client_mask != 0 && (client_mask & req_bit) == 0)) {
            log(PF_LOG_WARNING, "host: requested format %s is not mutually supported (host: %s, client: %s); keeping %s",
                net::format_name(target_codec, target_chroma_444).c_str(), net::codec_mask_to_string(eff_host).c_str(),
                net::codec_mask_to_string(client_mask).c_str(), net::format_name(codec_, chroma_444_).c_str());
            stream_caps_dirty_.store(true, std::memory_order_release);
            return true;
        }
        if (target_codec == codec_ && target_chroma_444 == chroma_444_) {
            stream_caps_dirty_.store(true, std::memory_order_release);
            return true;
        }

        const pf_codec prev_codec = codec_;
        const bool prev_chroma_444 = chroma_444_;
        const uint32_t prev_enc_w = pipeline_width_;
        const uint32_t prev_enc_h = pipeline_height_;
        const uint32_t prev_kbps = bitrate_kbps_;
        uint32_t target_enc_w = capture_->width();
        uint32_t target_enc_h = capture_->height();
        uint32_t target_kbps = bitrate_kbps_;
        resolve_pipeline_target(capture_->width(), capture_->height(), target_enc_w, target_enc_h, target_kbps);
        std::string err;
        if (build_pipeline_adaptive(capture_->width(), capture_->height(), target_enc_w, target_enc_h, target_codec,
                                    target_chroma_444, target_kbps, err)
            != PF_OK) {
            log(PF_LOG_WARNING, "host: failed to switch hardware encoder to %s (%s); restoring %s",
                net::format_name(target_codec, target_chroma_444).c_str(), err.c_str(),
                net::format_name(prev_codec, prev_chroma_444).c_str());
            std::string restore_err;
            if (build_pipeline_adaptive(capture_->width(), capture_->height(), prev_enc_w, prev_enc_h, prev_codec,
                                        prev_chroma_444, prev_kbps, restore_err)
                != PF_OK) {
                fatal_error = "failed to restore previous hardware encoder after format switch error: " + restore_err;
                return false;
            }
            stream_caps_dirty_.store(true, std::memory_order_release);
            return true;
        }

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (client_.active) {
                client_.codec = codec_;
                client_.chroma_444 = chroma_444_;
                client_.preferred_codec = codec_;
                client_.preferred_chroma = chroma_444_ ? PF_CHROMA_444 : PF_CHROMA_420;
            }
        }
        {
            const std::lock_guard<std::mutex> lock(sent_mutex_);
            for (SentFrame &sent : sent_) {
                sent.valid = false;
            }
        }
        want_keyframe = true;
        want_recover = false;
        capture_->restart();
        log(PF_LOG_INFO, "host: switched hardware encoder format to %s @ %u kbps",
            net::format_name(codec_, chroma_444_).c_str(), bitrate_kbps_);
        return true;
    }

    void fail(const std::string &error)
    {
        log(PF_LOG_ERROR, "host pipeline stopped: %s", error.c_str());
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            error_ = error;
            failed_ = true;
        }
        notify_error_pending_.store(true);
    }

    void capture_main(std::promise<pf_result> ready)
    {
        ensure_thread_per_monitor_dpi_aware();
        std::string error;
        const pf_result init_result = capture_init(error);
        if (init_result != PF_OK) {
            error_ = error;
            encoder_.reset();
            converter_.reset();
            capture_.reset();
            ready.set_value(init_result);
            return;
        }
        ready.set_value(PF_OK);

        uint32_t frame_index = 0; // 每换一条流从 0 重新数
        uint64_t seen_generation = 0;
        uint64_t send_failures = 0;
        int64_t last_view_rebuild_us = 0;
        int64_t next_capture_us = 0;
        static constexpr int64_t kStaticRefineDelayUs = 140000; // 动态停止 140 ms 后补 1 帧低 QP 锐化 P 帧
        int64_t last_motion_encoded_us = 0;
        uint32_t motion_burst_frames = 0;
        bool static_refine_pending = false;
        int64_t first_encoded_us = 0;
        // 控制端的求救，留到真的编出一帧为止。
        bool want_keyframe = false;
        bool want_recover = false;
        uint32_t recover_from = 0;
        uint64_t recovery_misses = 0; // 要的是恢复帧、结果只能发关键帧的次数
        EncodedFrame encoded;
        std::vector<uint8_t> frame_data; // 帧信息 + 码流
        std::optional<HighResolutionTimer> timer_guard;
        DisplayAwakeGuard display_awake_guard;
        int64_t idle_since_us = 0;
        int64_t inaccessible_since_us = 0;
        int64_t last_wake_attempt_us = 0;

        while (!stop_.load()) {
            net::Endpoint peer;
            uint64_t generation = 0;
            uint32_t loss_permille = 0;
            bool nack_disabled = false;
            pf_codec target_codec = codec_;
            bool target_chroma_444 = chroma_444_;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (!client_.active) {
                    timer_guard.reset();
                    display_awake_guard.release();
                    inaccessible_since_us = 0;
                    last_wake_attempt_us = 0;
                    capture_desktop_inaccessible_.store(false, std::memory_order_release);
                }
                wake_.wait_for(lock, std::chrono::milliseconds(200), [this] { return stop_.load() || client_.active; });
                if (!client_.active) {
                    lock.unlock();
                    display_awake_guard.release();
                    inaccessible_since_us = 0;
                    last_wake_attempt_us = 0;
                    capture_desktop_inaccessible_.store(false, std::memory_order_release);
                    if (device_ || capture_ || encoder_ || converter_) {
                        const int64_t now = now_us();
                        if (idle_since_us == 0) {
                            idle_since_us = now;
                        } else if (now - idle_since_us >= kIdlePipelineReleaseUs) {
                            release_idle_pipeline(encoded, frame_data);
                            idle_since_us = 0;
                        }
                    }
                    continue;
                }
                idle_since_us = 0;
                if (!timer_guard.has_value()) {
                    timer_guard.emplace();
                }
                display_awake_guard.acquire();
                // 在取下一张桌面图像之前限速，避免持有 DXGI 帧睡眠或把静态桌面的最后一帧丢掉。
                if (client_generation_ == seen_generation) {
                    const int64_t wait_us = next_capture_us - now_us();
                    if (wait_us > 0) {
                        wake_.wait_for(lock, std::chrono::microseconds(wait_us), [&] {
                            return stop_.load() || !client_.active || client_generation_ != seen_generation;
                        });
                    }
                }
                if (stop_.load() || !client_.active) {
                    continue;
                }
                peer = client_.endpoint;
                generation = client_generation_;
                loss_permille = client_.loss_permille;
                nack_disabled = client_.nack_disabled;
                target_codec = client_.codec;
                target_chroma_444 = client_.chroma_444;
            }
            if (generation != seen_generation) {
                // 新会话连入时先点亮息屏显示器并自动退出无密码屏保，确保后续 DuplicateOutput 能立即拿到桌面帧。
                wake_display_for_remote_session();
                last_wake_attempt_us = now_us();
                inaccessible_since_us = 0;
                if (capture_desktop_inaccessible_.exchange(false, std::memory_order_acq_rel)) {
                    input_state_dirty_.store(true, std::memory_order_release);
                }
            }
            const bool just_created_capture = (!device_ || !capture_);
            if (just_created_capture) {
                if (!ensure_capture_device(error)) {
                    fail(error);
                    break;
                }
            }
            if (generation != seen_generation) {
                // 换了控制端：按控制面协商出的 codec / 色度模式 / 视口尺寸 / 码率确认编码管线，从一张完整的当前画面开始。
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (client_generation_ == generation) {
                        view_size_pending_ = false;
                    }
                }
                uint32_t init_enc_w = capture_->width();
                uint32_t init_enc_h = capture_->height();
                uint32_t init_kbps = bitrate_kbps_;
                resolve_pipeline_target(capture_->width(), capture_->height(), init_enc_w, init_enc_h, init_kbps);
                if (!encoder_ || !converter_ || target_codec != codec_ || target_chroma_444 != chroma_444_
                    || init_kbps != bitrate_kbps_ || init_enc_w != pipeline_width_ || init_enc_h != pipeline_height_
                    || capture_->width() != pipeline_capture_width_ || capture_->height() != pipeline_capture_height_) {
                    log(PF_LOG_INFO,
                        "host: configuring hardware encoder %s %ux%u (physical %ux%u) @ %u kbps for client %s",
                        net::format_name(target_codec, target_chroma_444).c_str(), init_enc_w, init_enc_h,
                        capture_->width(), capture_->height(), init_kbps, net::to_string(peer).c_str());
                    if (build_pipeline_adaptive(capture_->width(), capture_->height(), init_enc_w, init_enc_h,
                                                target_codec, target_chroma_444, init_kbps, error)
                        != PF_OK) {
                        fail(error);
                        break;
                    }
                }
                seen_generation = generation;
                frame_index = 0;
                next_capture_us = 0;
                first_encoded_us = 0;
                last_motion_encoded_us = 0;
                motion_burst_frames = 0;
                static_refine_pending = false;
                refine_requested_.store(false, std::memory_order_release);
                last_view_rebuild_us = 0;
                {
                    // 帧序号要从头数了，旧流里留着的帧不能再拿来应付重传。
                    const std::lock_guard<std::mutex> lock(sent_mutex_);
                    for (SentFrame &sent : sent_) {
                        sent.valid = false;
                    }
                }
                refresh_.store(0);
                want_keyframe = true;
                want_recover = false;
                if (!just_created_capture) {
                    capture_->restart();
                }
                center_pointer_pending_.store(true, std::memory_order_release);
                cursor_reset_pending_.store(true, std::memory_order_release);
                capture_->poll_cursor_state();
                if (capture_->has_cursor()) {
                    publish_cursor(capture_->cursor());
                } else {
                    net::NormalizedCursor visible_default{};
                    visible_default.visible = true;
                    visible_default.relative_mode = false;
                    publish_cursor(visible_default);
                }
            }

            const uint32_t requested_disp = pending_display_select_.exchange(UINT32_MAX, std::memory_order_acq_rel);
            if (requested_disp != UINT32_MAX) {
                if (requested_disp != active_display_index_.load(std::memory_order_acquire)) {
                    std::string switch_err;
                    if (!switch_capture_output(requested_disp, want_keyframe, want_recover, switch_err)) {
                        fail(switch_err);
                        break;
                    }
                } else {
                    display_list_dirty_.store(true, std::memory_order_release);
                }
            }

            if (const uint32_t packed_fmt = pending_format_select_.exchange(0, std::memory_order_acq_rel);
                packed_fmt != 0) {
                const auto req_codec = static_cast<pf_codec>(packed_fmt & 0xFFu);
                const bool req_chroma_444 = (packed_fmt & 0x100u) != 0;
                std::string switch_err;
                if (!switch_encode_format(req_codec, req_chroma_444, want_keyframe, want_recover, switch_err)) {
                    fail(switch_err);
                    break;
                }
            }

            {
                std::optional<net::SetDisplayModeMsg> req_mode;
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (pending_display_mode_.has_value()) {
                        req_mode = pending_display_mode_;
                        pending_display_mode_.reset();
                    }
                }
                if (req_mode.has_value()) {
                    if (ephemeral_mode_) {
                        log(PF_LOG_WARNING, "host: ignoring set_display_mode in loopback mode");
                        display_modes_dirty_.store(true, std::memory_order_release);
                    } else {
                        std::string mode_err;
                        const bool changed = display_mode_mgr_.apply_mode(
                            output_.output_desc.DeviceName, req_mode->width, req_mode->height, req_mode->refresh_hz,
                            mode_err);
                        if (!changed) {
                            log(PF_LOG_WARNING, "host: set_display_mode(%ux%u@%uHz) failed: %s", req_mode->width,
                                req_mode->height, req_mode->refresh_hz, mode_err.c_str());
                            display_modes_dirty_.store(true, std::memory_order_release);
                        } else {
                            // 给 Windows DWM / DXGI 一点时间完成模式切换，再重建采集与编码管线。
                            Sleep(60);
                            DesktopOutput refreshed{};
                            const uint32_t cur_idx = active_display_index_.load(std::memory_order_acquire);
                            if (find_desktop_output(cur_idx, refreshed)) {
                                output_ = std::move(refreshed);
                            }
                            if (capture_) {
                                capture_->release_frame();
                                capture_.reset();
                            }
                            std::string cap_err;
                            capture_ = DxgiCapture::create(device_, output_, cap_err, follow_input_desktop_);
                            if (!capture_) {
                                fail("failed to reopen DXGI capture after display mode change: " + cap_err);
                                break;
                            }
                            uint32_t next_w = capture_->width();
                            uint32_t next_h = capture_->height();
                            uint32_t next_kbps = bitrate_kbps_;
                            resolve_pipeline_target(capture_->width(), capture_->height(), next_w, next_h, next_kbps);
                            if (build_pipeline_adaptive(capture_->width(), capture_->height(), next_w, next_h, codec_,
                                                        chroma_444_, next_kbps, error)
                                != PF_OK) {
                                fail(error);
                                break;
                            }
                            {
                                const std::lock_guard<std::mutex> lock(mutex_);
                                input_geometry_.output_rect = output_.output_desc.DesktopCoordinates;
                                input_geometry_.frame_width = next_w;
                                input_geometry_.frame_height = next_h;
                            }
                            {
                                const std::lock_guard<std::mutex> lock(sent_mutex_);
                                for (SentFrame &sent : sent_) {
                                    sent.valid = false;
                                }
                            }
                            want_keyframe = true;
                            want_recover = false;
                            display_list_dirty_.store(true, std::memory_order_release);
                            display_modes_dirty_.store(true, std::memory_order_release);
                        }
                    }
                }
            }

            // 控制端显示视口大小变更：首帧未发时零延迟立即生效，运行中拖拽窗口按防抖窗口合并后一次性重建编码管线（即便静态桌面也立刻重采发关键帧）。
            uint32_t acquire_wait_ms = 40;
            {
                bool do_view_resize = false;
                uint32_t req_vw = 0;
                uint32_t req_vh = 0;
                const int64_t now = now_us();
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (client_.active && client_generation_ == seen_generation && view_size_pending_) {
                        req_vw = client_.view_width;
                        req_vh = client_.view_height;
                        const net::EncodeDimensions desired =
                            net::compute_target_encode_size(capture_->width(), capture_->height(), req_vw, req_vh);
                        if (desired.width == pipeline_width_ && desired.height == pipeline_height_
                            && capture_->width() == pipeline_capture_width_
                            && capture_->height() == pipeline_capture_height_) {
                            view_size_pending_ = false;
                        } else if (frame_index == 0) {
                            view_size_pending_ = false;
                            do_view_resize = true;
                        } else {
                            const int64_t due_us = std::max(view_size_changed_us_ + kViewResizeDebounceUs,
                                                            last_view_rebuild_us + kMinViewRebuildIntervalUs);
                            if (now >= due_us) {
                                view_size_pending_ = false;
                                do_view_resize = true;
                            } else {
                                const int64_t remain_ms = (due_us - now + 999) / 1000;
                                acquire_wait_ms = static_cast<uint32_t>(std::clamp<int64_t>(remain_ms, 5, 40));
                            }
                        }
                    }
                }
                if (do_view_resize) {
                    uint32_t next_w = 0;
                    uint32_t next_h = 0;
                    uint32_t next_kbps = 0;
                    resolve_pipeline_target(capture_->width(), capture_->height(), next_w, next_h, next_kbps);
                    if (next_w != pipeline_width_ || next_h != pipeline_height_
                        || capture_->width() != pipeline_capture_width_
                        || capture_->height() != pipeline_capture_height_) {
                        log(PF_LOG_INFO,
                            "host: adaptive encode resolution %ux%u -> %ux%u (physical %ux%u, client view %ux%u, %u kbps)",
                            pipeline_width_, pipeline_height_, next_w, next_h, capture_->width(), capture_->height(),
                            req_vw, req_vh, next_kbps);
                        if (build_pipeline_adaptive(capture_->width(), capture_->height(), next_w, next_h, codec_,
                                                    chroma_444_, next_kbps, error)
                            != PF_OK) {
                            fail(error);
                            break;
                        }
                        last_view_rebuild_us = now_us();
                        {
                            const std::lock_guard<std::mutex> lock(sent_mutex_);
                            for (SentFrame &sent : sent_) {
                                sent.valid = false;
                            }
                        }
                        want_keyframe = true;
                        want_recover = false;
                        capture_->restart();
                    }
                }
            }

            if (refine_requested_.exchange(false, std::memory_order_acq_rel) && frame_index > 0) {
                static_refine_pending = true;
                if (last_motion_encoded_us == 0) {
                    last_motion_encoded_us = now_us() - kStaticRefineDelayUs;
                }
            }

            CapturedFrame captured;
            const DxgiCapture::Status status = capture_->acquire(acquire_wait_ms, captured);
            if (capture_->desktop_inaccessible()) {
                const int64_t now_cap = now_us();
                if (inaccessible_since_us == 0) {
                    inaccessible_since_us = now_cap;
                }
                if (now_cap - last_wake_attempt_us >= 3000000) {
                    last_wake_attempt_us = now_cap;
                    wake_display_for_remote_session();
                }
                if (now_cap - inaccessible_since_us >= 800000
                    && !capture_desktop_inaccessible_.exchange(true, std::memory_order_acq_rel)) {
                    input_state_dirty_.store(true, std::memory_order_release);
                }
            } else {
                inaccessible_since_us = 0;
                if (capture_desktop_inaccessible_.exchange(false, std::memory_order_acq_rel)) {
                    input_state_dirty_.store(true, std::memory_order_release);
                }
            }
            if (status == DxgiCapture::Status::error) {
                fail(capture_->last_error());
                break;
            }
            bool use_static_repeat = false;
            if (status == DxgiCapture::Status::cursor_only || status == DxgiCapture::Status::timeout) {
                if (status == DxgiCapture::Status::cursor_only && capture_->has_cursor()) {
                    publish_cursor(capture_->cursor());
                }
                // 屏幕没动，但对面在等一帧解得了的画面：重建 duplication，下一次就能拿到一张完整的当前画面。
                if (want_keyframe || want_recover || refresh_.load() != 0) {
                    capture_->restart();
                    continue;
                }
                // 动态（滚动/拖动）停止满 140 ms 后，利用已恢复满额的 VBV 补编 1 帧低 QP 锐化 P 帧，消除残留糊字。
                if (static_refine_pending && encoder_ != nullptr && frame_index > 0
                    && now_us() - last_motion_encoded_us >= kStaticRefineDelayUs) {
                    static_refine_pending = false;
                    motion_burst_frames = 0;
                    use_static_repeat = true;
                } else {
                    continue;
                }
            }
            if (!use_static_repeat && captured.cursor_changed && capture_->has_cursor()) {
                publish_cursor(capture_->cursor());
            }
            if (!use_static_repeat) {
                const RECT live_rect = capture_->output_rect();
                bool rect_changed = false;
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (input_geometry_.output_rect.left != live_rect.left
                        || input_geometry_.output_rect.top != live_rect.top
                        || input_geometry_.output_rect.right != live_rect.right
                        || input_geometry_.output_rect.bottom != live_rect.bottom) {
                        input_geometry_.output_rect = live_rect;
                        rect_changed = true;
                    }
                }
#if defined(PF_HAS_MINISKYDIVE_HOST)
                if (miniskydive_ && !capture_->output_name().empty()) {
                    miniskydive_->set_active_display(capture_->output_name());
                }
#endif
                if (rect_changed) {
                    display_list_dirty_.store(true, std::memory_order_release);
                }
            }
            const int64_t captured_us = now_us();
            // 允许定时器的毫秒级舍入，但不为长时间静止的桌面累积补帧额度。
            next_capture_us = std::max(next_capture_us, captured_us - 1000) + kFrameIntervalUs;

            if (!use_static_repeat) {
                // 被控端桌面物理分辨率变了，或首帧采集期间刚收到初始视口尺寸：立即按最新目标编码分辨率重建管线。
                bool first_frame_view_arrived = false;
                if (frame_index == 0) {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (client_.active && client_generation_ == seen_generation && view_size_pending_) {
                        view_size_pending_ = false;
                        first_frame_view_arrived = true;
                    }
                }
                const bool physical_size_changed =
                    (capture_->width() != pipeline_capture_width_ || capture_->height() != pipeline_capture_height_);
                if (physical_size_changed || first_frame_view_arrived) {
                    if (physical_size_changed) {
                        display_list_dirty_.store(true, std::memory_order_release);
                        display_modes_dirty_.store(true, std::memory_order_release);
                    }
                    uint32_t next_w = 0;
                    uint32_t next_h = 0;
                    uint32_t next_kbps = 0;
                    resolve_pipeline_target(capture_->width(), capture_->height(), next_w, next_h, next_kbps);
                    if (physical_size_changed || next_w != pipeline_width_ || next_h != pipeline_height_) {
                        log(PF_LOG_INFO, "host: rebuilding encoder for physical %ux%u -> encoded %ux%u @ %u kbps",
                            capture_->width(), capture_->height(), next_w, next_h, next_kbps);
                        if (build_pipeline_adaptive(capture_->width(), capture_->height(), next_w, next_h, codec_,
                                                    chroma_444_, next_kbps, error)
                            != PF_OK) {
                            capture_->release_frame();
                            fail(error);
                            break;
                        }
                        want_keyframe = true;
                        want_recover = false;
                        static_refine_pending = false;
                        motion_burst_frames = 0;
                    }
                }
            }

            // 运行期 ABR 零 IDR 动态码率调整（不重建编码器、不打断参考帧窗口）。
            if (const uint32_t next_kbps = pending_abr_bitrate_kbps_.exchange(0, std::memory_order_acq_rel);
                next_kbps != 0 && encoder_ != nullptr) {
                if (encoder_->set_bitrate_kbps(next_kbps)) {
                    bitrate_kbps_ = next_kbps;
                }
            }

            int64_t converted_us = captured_us;
            if (!use_static_repeat) {
                ID3D11Texture2D *target = nullptr;
                if (!encoder_->begin_frame(target, error)
                    || !converter_->convert(captured.texture.Get(), target, error, encoder_->has_fixed_input_pool())) {
                    capture_->release_frame();
                    fail(error);
                    break;
                }
                captured.texture.Reset();
                capture_->release_frame();
                converted_us = now_us();
            }

            if (const uint64_t refresh = refresh_.exchange(0); refresh != 0) {
                if ((refresh & kRefreshRecover) == 0) {
                    want_keyframe = true;
                    want_recover = false;
                } else if (!want_keyframe) {
                    want_recover = true;
                    recover_from = static_cast<uint32_t>(refresh);
                }
            }
            FrameRequest request;
            request.id = frame_index;
            request.keyframe = want_keyframe;
            request.recover = want_recover;
            request.last_good = recover_from;
            if (use_static_repeat) {
                if (!encoder_->repeat_last_frame(request, encoded, error)) {
                    if (!error.empty()) {
                        fail(error);
                        break;
                    }
                    // 编码器未实现显存复用补帧（如 AMF/VPL），回退至重启 DXGI 采集补编 1 帧。
                    capture_->restart();
                    continue;
                }
            } else if (!encoder_->end_frame(request, encoded, error)) {
                fail(error);
                break;
            }
            if (encoded.data.empty()) {
                continue; // 这次没编出东西来。求救还记着，下一帧接着办
            }
            want_keyframe = false;
            want_recover = false;
            const int64_t encoded_us = now_us();
            if (first_encoded_us == 0) {
                first_encoded_us = encoded_us;
            }
            if (!use_static_repeat) {
                if (last_motion_encoded_us != 0 && (encoded_us - last_motion_encoded_us) <= 250000) {
                    ++motion_burst_frames;
                    if (motion_burst_frames >= 2) {
                        static_refine_pending = true;
                    }
                } else {
                    motion_burst_frames = 1;
                }
                last_motion_encoded_us = encoded_us;
            }

            const uint32_t index = frame_index++;
            // 这一帧依赖它前面第几帧。0 留给关键帧。
            const uint32_t distance = encoded.keyframe ? 0 : index - encoded.base;
            if (!encoded.keyframe && (distance == 0 || distance > UINT16_MAX)) {
                fail("the encoder reported an impossible reference for frame " + std::to_string(index));
                break;
            }
            const uint16_t ref_distance = static_cast<uint16_t>(distance);

            net::VideoFrameMeta meta;
            meta.codec = static_cast<uint8_t>(codec_);
            meta.chroma_444 = chroma_444_;
            meta.reference_window = static_cast<uint8_t>(encoder_->reference_window());
            meta.recovery = encoder_->can_recover();
            meta.encoded_us = encoded_us;
            meta.present_to_captured_us = clamp_u32(captured_us - captured.present_time_us);
            meta.captured_to_converted_us = clamp_u32(converted_us - captured_us);
            meta.converted_to_encoded_us = clamp_u32(encoded_us - converted_us);
            frame_data.resize(net::kVideoFrameMetaSize + encoded.data.size());
            net::write_frame_meta(meta, frame_data.data());
            std::memcpy(frame_data.data() + net::kVideoFrameMetaSize, encoded.data.data(), encoded.data.size());

            {
                const std::lock_guard<std::mutex> lock(sent_mutex_);
                SentFrame &sent = sent_[index % kSentFrames];
                sent.valid = true;
                sent.index = index;
                sent.ref_distance = ref_distance;
                sent.data = frame_data; // 拷一份：每帧几十 KB，和编码比可以忽略
            }
            size_t failed = 0;
            const net::PacketSink send = [this, &failed, &peer, generation](uint8_t *data, size_t size) {
                if (send_media(peer, generation, data, size) == MediaSendResult::failed) {
                    ++failed;
                }
            };
            net::packetize_video(index, ref_distance, frame_data.data(), frame_data.size(), send);
            // 冗余包跟在这一帧的数据包后面。
            const uint32_t percent = fixed_fec_percent_ >= 0
                ? static_cast<uint32_t>(fixed_fec_percent_)
                : net::fec_percent_for_frame(loss_permille, encoded_us - first_encoded_us, encoded.keyframe,
                                             nack_disabled);
            fec_percent_.store(percent);
            fec_packets_sent_.fetch_add(net::packetize_fec(index, ref_distance, frame_data.data(), frame_data.size(),
                                                           percent, send));
            if (failed != 0 && send_failures++ == 0) {
                log(PF_LOG_WARNING, "UDP send failed for %zu datagram(s) of frame %u; further failures are not logged",
                    failed, index);
            }
            frames_sent_.fetch_add(1);
            bytes_sent_.fetch_add(encoded.data.size());
            {
                const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
                abr_.on_frame_encoded(encoded.data.size(), encoded_us);
            }
            if (encoded.keyframe) {
                keyframes_sent_.fetch_add(1);
                if (request.recover && encoder_->can_recover()) {
                    ++recovery_misses; // 对面要的是恢复帧，可它说的那一帧已经不在编码器手里了
                }
            } else if (distance > 1) {
                recovery_frames_sent_.fetch_add(1); // 越过了几帧去参考更早的帧
            }
        }

        log(PF_LOG_INFO,
            "host: sent %llu frames (%llu keyframes, %llu recovery frames), %llu FEC packets, %llu packets "
            "retransmitted",
            static_cast<unsigned long long>(frames_sent_.load()),
            static_cast<unsigned long long>(keyframes_sent_.load()),
            static_cast<unsigned long long>(recovery_frames_sent_.load()),
            static_cast<unsigned long long>(fec_packets_sent_.load()),
            static_cast<unsigned long long>(packets_retransmitted_.load()));
        if (recovery_misses != 0) {
            log(PF_LOG_INFO,
                "host: %llu of those keyframes answered a request for a recovery frame that came too late: the frame "
                "the client still had was no longer among the last %u the encoder keeps",
                static_cast<unsigned long long>(recovery_misses), encoder_ ? encoder_->reference_window() : 0);
        }
        if (input_packets_received_.load() != 0) {
            const net::LocalInputArbiterSnapshot arb = input_arbiter_.snapshot(now_us());
            log(PF_LOG_INFO,
                "host: input channel delivered %llu events from %llu packets (local preemptions=%llu, suppressed=%llu)",
                static_cast<unsigned long long>(input_events_received_.load()),
                static_cast<unsigned long long>(input_packets_received_.load()),
                static_cast<unsigned long long>(arb.preemptions),
                static_cast<unsigned long long>(arb.suppressed_events));
        }
        if (cursor_updates_sent_.load() != 0) {
            log(PF_LOG_INFO, "host: sent %llu cursor shape/visibility updates",
                static_cast<unsigned long long>(cursor_updates_sent_.load()));
        }
        if (sim_) {
            log(PF_LOG_INFO,
                "host: PF_NET_SIM saw %llu video and FEC packets, dropped %llu, duplicated %llu; outages cut %llu "
                "packets (both directions)",
                static_cast<unsigned long long>(sim_->packets_seen()),
                static_cast<unsigned long long>(sim_->packets_dropped()),
                static_cast<unsigned long long>(sim_->packets_duplicated()),
                static_cast<unsigned long long>(sim_->packets_cut()));
        }

        // 这些对象在这个线程上创建，也在这个线程上销毁。
        encoder_.reset();
        converter_.reset();
        capture_.reset();
        device_.Reset();
    }

    // 音频采集与发送线程：仅在有已认证控制端时延迟初始化 Opus 编码器与 WASAPI Loopback；
    // 无控制端时立即关闭采集流并释放 Opus 编码器，静音超过 200 ms 后暂停发包节省带宽，无声卡时静默降级绝不影响视频。
    void audio_main()
    {
        std::unique_ptr<net::AudioEncoder> encoder;
        WasapiLoopbackCapture wasapi;
        constexpr uint32_t kMaxSilentTailFrames = 20; // 静音后补发 200 ms 尾静音让对端平滑淡出，随后停发省带宽
        const std::array<float, net::kAudioFrameFloats> zero_pcm{};
        uint8_t packet[net::kMaxAudioPacketSize];

        uint64_t seen_generation = 0;
        uint32_t audio_seq = 0;
        bool stream_active = false;
        uint32_t silent_tail_frames = 0;
        int64_t last_frame_sent_us = 0;
        bool next_discontinuous = true;
        bool logged_no_device = false;
        bool encoder_failed = false;
        uint64_t send_failures = 0;

        while (!stop_.load()) {
            net::Endpoint peer;
            uint64_t generation = 0;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (!client_.active) {
                    if (wasapi.active()) {
                        wasapi.close();
                    }
                    encoder.reset();
                    stream_active = false;
                    silent_tail_frames = 0;
                    next_discontinuous = true;
                }
                wake_.wait_for(lock, std::chrono::milliseconds(200), [this] { return stop_.load() || client_.active; });
                if (stop_.load() || !client_.active) {
                    continue;
                }
                peer = client_.endpoint;
                generation = client_generation_;
            }

            if (!encoder) {
                if (encoder_failed) {
                    Sleep(200);
                    continue;
                }
                auto enc = std::make_unique<net::AudioEncoder>();
                std::string init_err;
                if (!enc->init(audio_bitrate_kbps_ * 1000u, init_err)) {
                    log(PF_LOG_WARNING, "host: audio encoder init failed (%s); continuing without audio",
                        init_err.c_str());
                    encoder_failed = true;
                    continue;
                }
                encoder = std::move(enc);
                log(PF_LOG_INFO, "host: audio pipeline ready (Opus 48 kHz stereo 10 ms @ %u kbps, 1-frame redundancy)",
                    audio_bitrate_kbps_);
            }

            if (generation != seen_generation) {
                seen_generation = generation;
                audio_seq = 0;
                encoder->reset();
                stream_active = false;
                silent_tail_frames = 0;
                next_discontinuous = true;
                if (!wasapi.active()) {
                    std::string open_err;
                    if (!wasapi.open(open_err)) {
                        if (!logged_no_device) {
                            log(PF_LOG_WARNING,
                                "host: WASAPI loopback unavailable (%s); continuing video-only and retrying in background",
                                open_err.c_str());
                            logged_no_device = true;
                        }
                    } else {
                        logged_no_device = false;
                    }
                }
            }

            auto emit_frame = [&](const float *pcm, int64_t capture_ts) {
                const size_t pkt_len = encoder->encode_packet(pcm, audio_seq, capture_ts, next_discontinuous, true,
                                                              packet, sizeof(packet));
                if (pkt_len == 0) {
                    return;
                }
                const MediaSendResult sent = send_audio(peer, generation, packet, pkt_len);
                if (sent == MediaSendResult::sent) {
                    audio_frames_sent_.fetch_add(1);
                    audio_bytes_sent_.fetch_add(pkt_len);
                    ++audio_seq;
                    next_discontinuous = false;
                    last_frame_sent_us = capture_ts;
                } else if (sent == MediaSendResult::failed && send_failures++ == 0) {
                    log(PF_LOG_WARNING, "host: audio UDP send failed; further failures are not logged");
                }
            };

            const int64_t now = now_us();
            bool produced_frame = false;
            std::string poll_err;
            const WasapiLoopbackCapture::PollStatus ps = wasapi.poll(
                now,
                [&](const float *pcm, int64_t capture_ts, bool silent) {
                    produced_frame = true;
                    if (!silent) {
                        stream_active = true;
                        silent_tail_frames = 0;
                        emit_frame(pcm, capture_ts);
                    } else if (stream_active && silent_tail_frames < kMaxSilentTailFrames) {
                        ++silent_tail_frames;
                        emit_frame(pcm, capture_ts);
                        if (silent_tail_frames >= kMaxSilentTailFrames) {
                            stream_active = false;
                            next_discontinuous = true;
                        }
                    }
                },
                poll_err);

            if (ps == WasapiLoopbackCapture::PollStatus::device_changed) {
                next_discontinuous = true;
                logged_no_device = false;
            } else if (ps == WasapiLoopbackCapture::PollStatus::error && !poll_err.empty()) {
                log(PF_LOG_WARNING, "host: WASAPI poll error (%s); will reopen", poll_err.c_str());
                next_discontinuous = true;
            }

            // WASAPI Loopback 在系统静默时不产生任何包：若刚刚处于有声状态，主动补发至多 200 ms 尾静音后进入静音待机。
            if (!produced_frame && stream_active && now - last_frame_sent_us >= 10000) {
                ++silent_tail_frames;
                emit_frame(zero_pcm.data(), now);
                if (silent_tail_frames >= kMaxSilentTailFrames) {
                    stream_active = false;
                    next_discontinuous = true;
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(stream_active ? 5 : 10));
        }

        wasapi.close();
        if (audio_frames_sent_.load() != 0) {
            log(PF_LOG_INFO, "host: audio sent %llu frames (%llu bytes)",
                static_cast<unsigned long long>(audio_frames_sent_.load()),
                static_cast<unsigned long long>(audio_bytes_sent_.load()));
        }
    }

    // 控制线程回调：QUIC + SPAKE2 认证通过。
    void on_client_authenticated(const net::AuthenticatedPeer &peer)
    {
        bool already_failed = false;
        uint64_t next_generation = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            already_failed = failed_;
            next_generation = client_generation_ + 1;
        }
        if (already_failed) {
            notify_error_pending_.store(true);
            return;
        }

        // 先装载双向 AES-256-GCM 媒体会话密钥再唤醒采集线程；旧 generation 的尾包会被 media_tx_generation_ 阻断。
        bool crypto_ok = media_rx_.reset(peer.media_keys.client_to_host);
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            if (crypto_ok) {
                crypto_ok = media_tx_.reset(peer.media_keys.host_to_client);
            }
            if (crypto_ok) {
                media_tx_generation_ = next_generation;
                send_sequence_ = 0;
            } else {
                media_tx_.clear();
                media_tx_generation_ = 0;
            }
        }
        if (!crypto_ok) {
            media_rx_.clear();
            fail("failed to initialize AES-256-GCM media cipher");
            return;
        }
        input_rx_.reset();
        cursor_tx_tracker_.reset();
        input_arbiter_.reset_active_hold();
        release_remote_input_pending_.store(false, std::memory_order_release);
        input_state_dirty_.store(false, std::memory_order_release);
        last_sent_input_blocked_ = false;
        last_sent_input_reason_ = net::InputBlockReason::none;
        uipi_input_blocked_ = false;
        last_uipi_poll_us_ = 0;
        last_input_state_sent_us_ = 0;
        input_state_force_send_ = true;
        display_list_dirty_.store(true, std::memory_order_release);
        display_modes_dirty_.store(true, std::memory_order_release);
        lock_state_dirty_.store(true, std::memory_order_release);
        last_lock_poll_us_ = 0;
        pending_display_select_.store(UINT32_MAX, std::memory_order_release);
        pending_format_select_.store(0, std::memory_order_release);
        stream_caps_dirty_.store(true, std::memory_order_release);
        privacy_screen_.stop();
        privacy_state_dirty_.store(true, std::memory_order_release);
        if (remote_pull_coord_) {
            remote_pull_coord_->shutdown();
        }
        remote_pull_coord_ = std::make_shared<RemotePullCoordinator>(
            [this](const net::FilePullRequestMsg &req) { return queue_file_pull_request(req); });
        local_file_manifests_.clear();
        dropped_file_rx_.reset();
        inbound_bulk_demux_.clear();
        rx_png_streams_.clear();
        {
            const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
            std::string().swap(pending_clipboard_tx_);
            pending_file_manifest_tx_.reset();
            pending_pull_requests_tx_.clear();
            pending_bulk_streams_.clear();
            clipboard_tx_dirty_.store(false, std::memory_order_release);
        }
        if (inject_input_) {
            input_injector_.release_all();
        }
        {
            const std::lock_guard<std::mutex> clock(cursor_mutex_);
            if (has_latest_cursor_) {
                cursor_dirty_.store(true, std::memory_order_release);
            }
        }

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            client_ = {};
            client_.active = true;
            client_.endpoint = peer.endpoint;
            client_.id = peer.media_client_id;
            client_.stream_id = peer.stream_id;
            client_.codec_mask = peer.client_codec_mask;
            client_.preferred_codec = peer.preferred_codec;
            client_.preferred_chroma = peer.preferred_chroma;
            client_.codec = peer.negotiated_codec;
            client_.chroma_444 = peer.negotiated_chroma_444;
            client_.bitrate_kbps = peer.negotiated_bitrate_kbps;
            client_.last_seen_us = now_us();
            client_generation_ = next_generation;
            view_size_pending_ = false;
            view_size_changed_us_ = 0;
            wake_.notify_all();
        }
        {
            const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
            net::AbrConfig acfg{};
            acfg.enabled = !disable_abr_;
            acfg.min_bitrate_kbps = min_bitrate_kbps_;
            acfg.max_bitrate_kbps = peer.negotiated_bitrate_kbps;
            acfg.initial_bitrate_kbps = peer.negotiated_bitrate_kbps;
            abr_.reset(acfg, now_us());
            current_target_bitrate_kbps_.store(abr_.target_bitrate_kbps(), std::memory_order_relaxed);
        }
        pending_abr_bitrate_kbps_.store(0, std::memory_order_release);
        socket_.set_buffer_sizes(kHostActiveSocketBufBytes, kHostActiveSocketBufBytes);
        client_active_.store(true, std::memory_order_release);
#if defined(PF_HAS_MINISKYDIVE_HOST)
        agent_tx_.clear();
        if (miniskydive_) {
            const std::string status = miniskydive_->is_available()
                ? "{\"available\":true}"
                : "{\"available\":false}";
            agent_tx_.push(agent::msg_host_status, std::vector<uint8_t>(status.begin(), status.end()));
        }
#endif
        const bool need_local_input_mon =
            !ephemeral_mode_ && ((inject_input_ && local_input_hold_ms_ > 0) || PrivacyScreen::is_supported());
        if (need_local_input_mon && !local_input_monitor_.running()) {
            std::string mon_err;
            if (!local_input_monitor_.start(
                    [this](LocalInputKind kind, int32_t dx, int32_t dy) { on_local_physical_input(kind, dx, dy); },
                    mon_err, follow_input_desktop_)) {
                log(PF_LOG_WARNING, "host: local physical input monitor unavailable (%s); continuing without auto-yield",
                    mon_err.c_str());
            }
        }
        if (enable_clipboard_ && !ephemeral_mode_ && !clipboard_monitor_.running()) {
            std::string cb_err;
            if (!clipboard_monitor_.start_extended(
                    [this](const std::string &text) { on_local_clipboard_changed(text); },
                    [this](std::vector<uint8_t> png) { on_local_clipboard_png_changed(std::move(png)); },
                    [this](const std::vector<std::wstring> &paths) { on_local_clipboard_files_changed(paths); },
                    follow_input_desktop_, cb_err)) {
                log(PF_LOG_WARNING, "host: clipboard monitor unavailable (%s); clipboard sync disabled",
                    cb_err.c_str());
                enable_clipboard_ = false;
            }
        }
        log(PF_LOG_INFO,
            "host: authenticated client %s (format=%s, bitrate=%u kbps, stream=%u, media=AES-256-GCM, inject=%s, "
            "local_hold=%u ms, audio=%s)",
            net::to_string(peer.endpoint).c_str(),
            net::format_name(peer.negotiated_codec, peer.negotiated_chroma_444).c_str(),
            peer.negotiated_bitrate_kbps, peer.stream_id, inject_input_ ? "on" : "off",
            inject_input_ ? local_input_hold_ms_ : 0u, enable_audio_ ? "on" : "off");
    }

    // 控制线程回调：QUIC 控制连接关闭、超时或被主动断开。
    void on_client_disconnected(const std::string &reason)
    {
#if defined(PF_HAS_MINISKYDIVE_HOST)
        agent_tx_.clear();
        if (miniskydive_) {
            miniskydive_->stop();
        }
#endif
        client_active_.store(false, std::memory_order_release);
        net::Endpoint prev{};
        bool was_active = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (client_.active) {
                was_active = true;
                prev = client_.endpoint;
                client_.active = false;
                client_.codec = static_cast<pf_codec>(0);
                client_.chroma_444 = false;
                client_.view_width = 0;
                client_.view_height = 0;
                client_.disable_abr = false;
            }
            pending_display_mode_.reset();
            view_size_pending_ = false;
            view_size_changed_us_ = 0;
        }
        wake_.notify_all();
        display_mode_mgr_.restore_if_modified();
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            media_tx_.clear();
            media_tx_generation_ = 0;
        }
        media_rx_.clear();
        input_rx_.reset();
        cursor_tx_tracker_.reset();
        input_arbiter_.reset_active_hold();
        release_remote_input_pending_.store(false, std::memory_order_release);
        input_state_dirty_.store(false, std::memory_order_release);
        last_sent_input_blocked_ = false;
        last_sent_input_reason_ = net::InputBlockReason::none;
        uipi_input_blocked_ = false;
        last_uipi_poll_us_ = 0;
        input_state_force_send_ = false;
        display_list_dirty_.store(false, std::memory_order_release);
        display_modes_dirty_.store(false, std::memory_order_release);
        lock_state_dirty_.store(false, std::memory_order_release);
        lock_state_tx_pending_ = false;
        cached_session_locked_ = false;
        last_lock_poll_us_ = 0;
        {
            const std::lock_guard<std::mutex> lock(unlock_mutex_);
            unlock_generation_.fetch_add(1, std::memory_order_acq_rel);
            pending_unlock_result_.reset();
        }
        pending_display_select_.store(UINT32_MAX, std::memory_order_release);
        pending_format_select_.store(0, std::memory_order_release);
        stream_caps_dirty_.store(false, std::memory_order_release);
        center_pointer_pending_.store(false, std::memory_order_release);
        cursor_reset_pending_.store(false, std::memory_order_release);
        cursor_dirty_.store(false, std::memory_order_release);
        {
            const std::lock_guard<std::mutex> lock(cursor_mutex_);
            latest_cursor_ = {};
            has_latest_cursor_ = false;
        }
        {
            const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
            std::string().swap(pending_clipboard_tx_);
            pending_file_manifest_tx_.reset();
            pending_pull_requests_tx_.clear();
            pending_bulk_streams_.clear();
            clipboard_tx_dirty_.store(false, std::memory_order_release);
        }
        privacy_screen_.stop();
        privacy_state_dirty_.store(false, std::memory_order_release);
        if (remote_pull_coord_) {
            remote_pull_coord_->shutdown();
            remote_pull_coord_.reset();
        }
        local_file_manifests_.clear();
        dropped_file_rx_.reset();
        inbound_bulk_demux_.clear();
        rx_png_streams_.clear();
        if (inject_input_) {
            input_injector_.release_all();
        }
        local_input_monitor_.stop();
        clipboard_monitor_.stop();
        if (was_active) {
            if (signaling_.enabled() && signaling_.is_active_logical_peer(prev)) {
                signaling_.clear_active_offer();
            }
            log(PF_LOG_INFO, "host: client %s disconnected (%s)", net::to_string(prev).c_str(), reason.c_str());
        }
    }

    // 采集线程调用：缓存最新光标快照，通知控制线程经 QUIC 可靠下发。
    void publish_cursor(const net::NormalizedCursor &cursor)
    {
        {
            const std::lock_guard<std::mutex> lock(cursor_mutex_);
            latest_cursor_ = cursor;
            has_latest_cursor_ = true;
        }
        cursor_dirty_.store(true, std::memory_order_release);
    }

    // Raw Input 后台线程回调：检测到被控端本机物理键鼠输入。
    void on_local_physical_input(LocalInputKind kind, int32_t dx, int32_t dy)
    {
        if (kind == LocalInputKind::privacy_escape) {
            if (privacy_screen_.enabled()) {
                privacy_screen_.stop();
                privacy_state_dirty_.store(true, std::memory_order_release);
                log(PF_LOG_INFO, "host: privacy screen disabled by local physical shortcut (Ctrl+Alt+P)");
            }
            return;
        }
        if (!client_active_.load(std::memory_order_acquire) || !inject_input_ || local_input_hold_ms_ == 0) {
            return;
        }
        const int64_t now = now_us();
        bool newly_blocked = false;
        if (kind == LocalInputKind::discrete || kind == LocalInputKind::local_pause) {
            newly_blocked = input_arbiter_.on_local_discrete_input(now);
        } else if (kind == LocalInputKind::mouse_motion) {
            newly_blocked = input_arbiter_.on_local_mouse_motion(dx, dy, now);
        } else {
            return;
        }
        if (newly_blocked) {
            release_remote_input_pending_.store(true, std::memory_order_release);
            input_state_dirty_.store(true, std::memory_order_release);
        } else if (input_arbiter_.snapshot(now).blocked) {
            input_state_dirty_.store(true, std::memory_order_release);
        }
    }

    // 剪贴板后台线程回调：被控端本机剪贴板文本发生变化，排队通过 QUIC 控制流同步给控制端。
    void on_local_clipboard_changed(const std::string &utf8_text)
    {
        if (!enable_clipboard_ || !client_active_.load(std::memory_order_acquire)
            || utf8_text.size() > net::kMaxClipboardBytes) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
            pending_clipboard_tx_ = utf8_text;
        }
        clipboard_tx_dirty_.store(true, std::memory_order_release);
    }

    // 控制线程回调：收到控制端发来的剪贴板文本。
    void on_remote_clipboard(const net::ClipboardMsg &msg)
    {
        if (!enable_clipboard_ || msg.text.size() > net::kMaxClipboardBytes) {
            return;
        }
        clipboard_received_.fetch_add(1);
        if (clipboard_monitor_.running()) {
            clipboard_monitor_.set_remote_text(msg.text);
        }
    }

    // 剪贴板后台线程回调：被控端本机复制了截图或图片，通过独立单向 QUIC 流无损发给控制端。
    void on_local_clipboard_png_changed(std::vector<uint8_t> png_bytes)
    {
        if (!enable_clipboard_ || !client_active_.load(std::memory_order_acquire) || png_bytes.empty()
            || png_bytes.size() > net::kMaxClipboardPngBytes) {
            return;
        }
        std::vector<uint8_t> hdr = net::encode_bulk_clipboard_png_header(png_bytes.size());
        if (hdr.empty()) {
            return;
        }
        auto pull_fn = make_bulk_memory_pull_fn(std::move(hdr), std::move(png_bytes));
        {
            const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
            if (pending_bulk_streams_.size() >= kMaxQueuedBulkStreams) {
                return;
            }
            pending_bulk_streams_.push_back(std::move(pull_fn));
        }
        clipboard_sent_.fetch_add(1);
    }

    // 剪贴板后台线程回调：被控端本机 Ctrl+C 复制了文件/文件夹，登记安全白名单并将轻量元数据发给控制端。
    void on_local_clipboard_files_changed(const std::vector<std::wstring> &local_paths)
    {
        if (!enable_clipboard_ || !client_active_.load(std::memory_order_acquire) || local_paths.empty()) {
            return;
        }
        std::vector<LocalResolvedFileEntry> entries;
        uint64_t total_bytes = 0;
        if (!build_transfer_entries_from_wpaths(local_paths, entries, total_bytes) || entries.empty()) {
            return;
        }
        net::FileClipboardManifestMsg manifest{};
        if (local_file_manifests_.register_entries(entries, manifest) == 0) {
            return;
        }
        const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
        pending_file_manifest_tx_ = std::move(manifest);
    }

    bool queue_file_pull_request(const net::FilePullRequestMsg &req)
    {
        if (!enable_clipboard_ || !client_active_.load(std::memory_order_acquire) || req.request_id == 0
            || req.manifest_id == 0) {
            return false;
        }
        const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
        if (pending_pull_requests_tx_.size() >= kMaxQueuedBulkStreams) {
            return false;
        }
        pending_pull_requests_tx_.push_back(req);
        return true;
    }

    void on_remote_set_privacy_screen(const net::SetPrivacyScreenMsg &msg)
    {
        if (ephemeral_mode_ || !PrivacyScreen::is_supported()) {
            privacy_state_dirty_.store(true, std::memory_order_release);
            return;
        }
        if (msg.enabled) {
            if (privacy_screen_.set_enabled(true, follow_input_desktop_)) {
                log(PF_LOG_INFO, "host: pure-black physical privacy screen enabled (Ctrl+Alt+P to exit locally)");
            } else {
                log(PF_LOG_WARNING, "host: failed to enable physical privacy screen");
            }
        } else {
            privacy_screen_.stop();
            log(PF_LOG_INFO, "host: physical privacy screen disabled");
        }
        privacy_state_dirty_.store(true, std::memory_order_release);
        refine_requested_.store(true, std::memory_order_release);
    }

    void on_remote_file_clipboard_manifest(const net::FileClipboardManifestMsg &msg)
    {
        if (!enable_clipboard_ || ephemeral_mode_ || msg.manifest_id == 0 || msg.entries.empty()
            || msg.entries.size() > net::kMaxFileManifestEntries) {
            return;
        }
        if (clipboard_monitor_.running() && remote_pull_coord_) {
            clipboard_monitor_.set_remote_file_manifest(msg, remote_pull_coord_);
        }
    }

    void on_remote_file_pull_request(const net::FilePullRequestMsg &req)
    {
        if (req.request_id == 0 || req.manifest_id == 0) {
            return;
        }
        net::BulkStreamHeader hdr{};
        hdr.kind = net::BulkStreamKind::pulled_file;
        hdr.request_id = req.request_id;
        hdr.manifest_id = req.manifest_id;
        hdr.entry_index = req.entry_index;

        LocalResolvedFileEntry resolved{};
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        bool ok = enable_clipboard_ && local_file_manifests_.resolve_entry(req.manifest_id, req.entry_index, resolved);
        if (ok && !resolved.meta.is_dir) {
            if (!GetFileAttributesExW(resolved.local_full_path.c_str(), GetFileExInfoStandard, &fad)
                || (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
                || (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                ok = false;
            } else {
                resolved.meta.size_bytes =
                    (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
            }
        }

        net::BulkChunkPullFn pull_fn;
        if (!ok) {
            hdr.status = 1;
            hdr.payload_bytes = 0;
            pull_fn = make_bulk_memory_pull_fn(net::encode_bulk_pulled_file_header(hdr), {});
        } else {
            hdr.status = 0;
            hdr.payload_bytes = resolved.meta.is_dir ? 0ull : resolved.meta.size_bytes;
            pull_fn = make_bulk_file_reader_pull_fn(net::encode_bulk_pulled_file_header(hdr), resolved.local_full_path,
                                                    resolved.meta.is_dir, hdr.payload_bytes);
        }
        const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
        if (pending_bulk_streams_.size() < kMaxQueuedBulkStreams) {
            pending_bulk_streams_.push_back(std::move(pull_fn));
        }
    }

    void on_remote_bulk_stream_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
    {
        inbound_bulk_demux_.on_data(
            stream_id, data, len, fin,
            [this](int64_t sid, const net::BulkStreamHeader &hdr) -> bool {
                if (ephemeral_mode_) {
                    return false;
                }
                if (hdr.kind == net::BulkStreamKind::clipboard_png) {
                    if (!enable_clipboard_ || hdr.payload_bytes == 0 || hdr.payload_bytes > net::kMaxClipboardPngBytes
                        || rx_png_streams_.size() >= 4) {
                        return false;
                    }
                    auto &buf = rx_png_streams_[sid];
                    buf.clear();
                    buf.reserve(static_cast<size_t>(std::min<uint64_t>(hdr.payload_bytes, 4u * 1024u * 1024u)));
                    return true;
                }
                if (hdr.kind == net::BulkStreamKind::pulled_file) {
                    if (!enable_clipboard_ || !remote_pull_coord_) {
                        return false;
                    }
                    remote_pull_coord_->on_remote_pull_header(sid, hdr);
                    return true;
                }
                if (hdr.kind == net::BulkStreamKind::dropped_file) {
                    return dropped_file_rx_.begin_stream(sid, hdr);
                }
                return false;
            },
            [this](int64_t sid, const net::BulkStreamHeader &hdr, const uint8_t *chunk, size_t chunk_len,
                   bool is_fin) {
                if (hdr.kind == net::BulkStreamKind::clipboard_png) {
                    auto it = rx_png_streams_.find(sid);
                    if (it == rx_png_streams_.end()) {
                        return;
                    }
                    if (chunk_len > 0 && chunk != nullptr) {
                        if (it->second.size() + chunk_len > hdr.payload_bytes) {
                            rx_png_streams_.erase(it);
                            return;
                        }
                        it->second.insert(it->second.end(), chunk, chunk + chunk_len);
                    }
                    if (is_fin) {
                        std::vector<uint8_t> completed = std::move(it->second);
                        rx_png_streams_.erase(it);
                        if (completed.size() == hdr.payload_bytes && clipboard_monitor_.running()) {
                            clipboard_received_.fetch_add(1);
                            clipboard_monitor_.set_remote_png(std::move(completed));
                        }
                    }
                } else if (hdr.kind == net::BulkStreamKind::pulled_file) {
                    if (remote_pull_coord_) {
                        remote_pull_coord_->on_remote_pull_data(sid, chunk, chunk_len, is_fin);
                    }
                } else if (hdr.kind == net::BulkStreamKind::dropped_file) {
                    dropped_file_rx_.write_stream_chunk(sid, chunk, chunk_len, is_fin);
                }
            });
    }

    void on_remote_bulk_stream_closed(int64_t stream_id, bool aborted)
    {
        inbound_bulk_demux_.on_closed(stream_id, aborted, [this](int64_t sid) {
            rx_png_streams_.erase(sid);
            if (remote_pull_coord_) {
                remote_pull_coord_->on_remote_stream_closed(sid, true);
            }
            dropped_file_rx_.abort_stream(sid);
        });
    }

    bool has_pending_host_tx(bool can_open_bulk) const
    {
        if (privacy_state_dirty_.load(std::memory_order_acquire)
            || clipboard_tx_dirty_.load(std::memory_order_acquire)) {
            return true;
        }
        const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
        return pending_file_manifest_tx_.has_value() || !pending_pull_requests_tx_.empty()
            || (can_open_bulk && !pending_bulk_streams_.empty());
    }

    // 控制线程回调：收到控制端请求切换显示器。
    void on_remote_select_display(const net::SelectDisplayMsg &msg)
    {
        if (msg.display_index >= PF_MAX_DISPLAYS) {
            return;
        }
        pending_display_select_.store(msg.display_index, std::memory_order_release);
        wake_.notify_all();
    }

    // 控制线程回调：收到控制端请求热切换视频编码格式。
    void on_remote_select_format(const net::SelectFormatMsg &msg)
    {
        if (msg.codec != PF_CODEC_H264 && msg.codec != PF_CODEC_HEVC && msg.codec != PF_CODEC_AV1) {
            return;
        }
        const uint32_t packed = static_cast<uint32_t>(msg.codec) | (msg.chroma_444 ? 0x100u : 0u);
        pending_format_select_.store(packed, std::memory_order_release);
        wake_.notify_all();
    }

    // 控制线程回调：收到控制端上报/更新显示画面视口物理像素尺寸。
    void on_remote_set_view_size(const net::SetViewSizeMsg &msg)
    {
        if ((msg.width == 0) != (msg.height == 0)) {
            return;
        }
        const int64_t now = now_us();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!client_.active) {
                return;
            }
            if (client_.view_width == msg.width && client_.view_height == msg.height) {
                return;
            }
            client_.view_width = msg.width;
            client_.view_height = msg.height;
            view_size_changed_us_ = now;
            view_size_pending_ = true;
        }
        wake_.notify_all();
    }

    // 控制线程回调：收到控制端动态码率 / ABR 模式切换请求（零 IDR 即时热生效）。
    void on_remote_set_bitrate(const net::SetBitrateMsg &msg)
    {
        const uint32_t req_kbps = msg.bitrate_kbps != 0
            ? std::clamp<uint32_t>(msg.bitrate_kbps, PF_MIN_BITRATE_KBPS, PF_MAX_BITRATE_KBPS)
            : default_bitrate_kbps_;
        uint32_t cap_w = 0;
        uint32_t cap_h = 0;
        uint32_t enc_w = 0;
        uint32_t enc_h = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!client_.active) {
                return;
            }
            client_.bitrate_kbps = req_kbps;
            client_.disable_abr = msg.disable_abr;
        }
        cap_w = capture_width_atomic_.load(std::memory_order_relaxed);
        cap_h = capture_height_atomic_.load(std::memory_order_relaxed);
        enc_w = encode_width_atomic_.load(std::memory_order_relaxed);
        enc_h = encode_height_atomic_.load(std::memory_order_relaxed);
        const bool effective_abr = !(disable_abr_ || msg.disable_abr);
        const uint32_t max_kbps = (effective_abr && cap_w > 0 && cap_h > 0 && enc_w > 0 && enc_h > 0)
            ? net::scale_bitrate_for_resolution(req_kbps, cap_w, cap_h, enc_w, enc_h, min_bitrate_kbps_)
            : req_kbps;
        uint32_t applied_target = max_kbps;
        {
            const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
            applied_target = abr_.reconfigure(effective_abr, max_kbps, false);
        }
        const uint32_t prev_target = current_target_bitrate_kbps_.exchange(applied_target, std::memory_order_relaxed);
        pending_abr_bitrate_kbps_.store(applied_target, std::memory_order_release);
        if (applied_target > prev_target) {
            // 用户主动调高码率时，请求对静止桌面补发 1 帧低 QP 锐化帧，立刻体现新码率清晰度。
            refine_requested_.store(true, std::memory_order_release);
        }
        log(PF_LOG_INFO, "host: remote bitrate updated to %u kbps (effective %u kbps, abr=%s)", req_kbps,
            applied_target, effective_abr ? "on" : "fixed");
    }

    // 控制线程回调：收到控制端请求热切换被控端当前显示器的 Windows 系统物理分辨率。
    void on_remote_set_display_mode(const net::SetDisplayModeMsg &msg)
    {
        if ((msg.width == 0) != (msg.height == 0)) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!client_.active) {
                return;
            }
            pending_display_mode_ = msg;
        }
        wake_.notify_all();
    }

    // 控制线程回调：收到控制端一次性远程锁屏解锁请求（严格仅在 SYSTEM 服务 + 锁屏态执行，用完立即擦除内存）。
    void on_remote_unlock_request(net::UnlockRequestMsg &&msg)
    {
        auto wipe_secret = [&] {
            if (!msg.secret_utf8.empty()) {
                SecureZeroMemory(msg.secret_utf8.data(), msg.secret_utf8.size());
                msg.secret_utf8.clear();
            }
        };
        const uint32_t req_id = msg.request_id;
        auto queue_result = [this, req_id](pf_unlock_status status, std::string detail) {
            const std::lock_guard<std::mutex> lock(unlock_mutex_);
            pending_unlock_result_ = net::UnlockResultMsg{status, std::move(detail), req_id};
        };

        if (!follow_input_desktop_ || !inject_input_ || ephemeral_mode_) {
            wipe_secret();
            queue_result(PF_UNLOCK_STATUS_UNSUPPORTED, "host service or input injection not enabled");
            return;
        }
        if (!is_current_session_locked()) {
            wipe_secret();
            lock_state_dirty_.store(true, std::memory_order_release);
            queue_result(PF_UNLOCK_STATUS_NOT_LOCKED, "session is not locked");
            return;
        }
        if (unlock_in_progress_.exchange(true, std::memory_order_acq_rel)) {
            wipe_secret();
            queue_result(PF_UNLOCK_STATUS_BUSY, "unlock already in progress");
            return;
        }
        struct UnlockProgressGuard {
            std::atomic<bool> *flag = nullptr;
            void release() noexcept { flag = nullptr; }
            ~UnlockProgressGuard()
            {
                if (flag != nullptr) {
                    flag->store(false, std::memory_order_release);
                }
            }
        } progress_guard{&unlock_in_progress_};

        std::thread prev_thread;
        {
            const std::lock_guard<std::mutex> lock(unlock_mutex_);
            if (unlock_thread_.joinable()) {
                prev_thread = std::move(unlock_thread_);
            }
        }
        if (prev_thread.joinable()) {
            prev_thread.join();
        }

        const pf_unlock_kind req_kind = msg.kind;
        const bool req_sas = msg.send_sas;
        const uint64_t my_gen = unlock_generation_.load(std::memory_order_acquire);
        std::string req_secret = std::move(msg.secret_utf8);
        try {
            std::thread worker([this, req_kind, req_sas, req_id, my_gen, secret = std::move(req_secret)]() mutable {
                struct WorkerProgressGuard {
                    std::atomic<bool> &flag;
                    ~WorkerProgressGuard() { flag.store(false, std::memory_order_release); }
                } worker_guard{unlock_in_progress_};
                auto should_cancel = [this, my_gen]() {
                    return stop_.load(std::memory_order_acquire)
                        || unlock_generation_.load(std::memory_order_acquire) != my_gen;
                };
                const LockScreenUnlockOutcome outcome =
                    perform_lock_screen_unlock(req_kind, secret, req_sas, should_cancel);
                {
                    const std::lock_guard<std::mutex> lock(unlock_mutex_);
                    if (unlock_generation_.load(std::memory_order_acquire) == my_gen
                        && !stop_.load(std::memory_order_acquire)) {
                        pending_unlock_result_ = net::UnlockResultMsg{outcome.status, outcome.detail, req_id};
                    }
                }
                lock_state_dirty_.store(true, std::memory_order_release);
                log(PF_LOG_INFO, "host: remote lock-screen unlock finished (status=%u)",
                    static_cast<unsigned int>(outcome.status));
            });
            progress_guard.release();
            {
                const std::lock_guard<std::mutex> lock(unlock_mutex_);
                unlock_thread_ = std::move(worker);
            }
        } catch (const std::exception &ex) {
            if (!req_secret.empty()) {
                SecureZeroMemory(req_secret.data(), req_secret.size());
                req_secret.clear();
            }
            log(PF_LOG_ERROR, "host: failed to start unlock worker thread: %s", ex.what());
            queue_result(PF_UNLOCK_STATUS_FAILED, "failed to start unlock worker");
        }
    }

    net::DisplayModesMsg build_display_modes_msg()
    {
        const uint32_t active_idx = active_display_index_.load(std::memory_order_acquire);
        DesktopOutput cur_output{};
        net::DisplayModesMsg msg{};
        if (find_desktop_output(active_idx, cur_output)) {
            display_mode_mgr_.enumerate_modes(cur_output.output_desc.DeviceName, active_idx, msg);
        }
        return msg;
    }

    net::DisplayListMsg build_display_list_msg()
    {
        std::vector<DesktopOutput> outputs;
        enumerate_desktop_outputs(outputs);
        const size_t count = std::min<size_t>(outputs.size(), PF_MAX_DISPLAYS);
        display_count_.store(static_cast<uint32_t>(count), std::memory_order_release);

        net::DisplayListMsg msg;
        msg.active_index = active_display_index_.load(std::memory_order_acquire);
        msg.displays.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            const DesktopOutput &o = outputs[i];
            const RECT &r = o.output_desc.DesktopCoordinates;
            net::DisplayItem item{};
            item.index = o.index;
            item.x = static_cast<int32_t>(r.left);
            item.y = static_cast<int32_t>(r.top);
            item.width = r.right > r.left ? static_cast<uint32_t>(r.right - r.left) : 0u;
            item.height = r.bottom > r.top ? static_cast<uint32_t>(r.bottom - r.top) : 0u;
            item.primary = o.primary;
            item.name = narrow(o.output_desc.DeviceName);
            msg.displays.push_back(std::move(item));
        }
        return msg;
    }

    // 控制线程调用：及时释放远端按键、推送待发光标、显示器列表、剪贴板与输入状态变化。
    void flush_cursor_and_input_state(uint64_t ts_ns, const net::SendDatagramFn &send_quic)
    {
        if (host_caps_dirty_.exchange(false, std::memory_order_acq_rel)) {
            uint32_t mask = 0;
            uint8_t ref_win = 1;
            bool can_rec = false;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                mask = pending_host_codec_mask_;
                ref_win = pending_reference_window_;
                can_rec = pending_can_recover_;
            }
            quic_host_.update_host_capabilities(mask, ref_win, can_rec);
        }

        if (release_remote_input_pending_.exchange(false, std::memory_order_acq_rel) && inject_input_) {
            input_injector_.release_all();
        }

        if (!client_active_.load(std::memory_order_acquire)) {
            return;
        }

        if (center_pointer_pending_.exchange(false, std::memory_order_acq_rel) && inject_input_) {
            InputGeometry geometry{};
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                geometry = input_geometry_;
            }
            if (geometry.frame_width > 0 && geometry.frame_height > 0 && input_arbiter_.allow_remote(now_us())) {
                if (follow_input_desktop_) {
                    sync_thread_to_input_desktop();
                }
                POINT cur_pt{};
                if (GetCursorPos(&cur_pt) == FALSE || PtInRect(&geometry.output_rect, cur_pt) == FALSE) {
                    pf_input_event move_ev{};
                    move_ev.type = PF_INPUT_POINTER_MOTION;
                    move_ev.x = static_cast<float>(geometry.frame_width) * 0.5f;
                    move_ev.y = static_cast<float>(geometry.frame_height) * 0.5f;
                    input_injector_.inject(move_ev, geometry.frame_width, geometry.frame_height, geometry.output_rect);
                }
            }
        }

        if (cursor_reset_pending_.exchange(false, std::memory_order_acq_rel)) {
            cursor_tx_tracker_.reset();
        }

        if (display_list_dirty_.exchange(false, std::memory_order_acq_rel)) {
            const net::DisplayListMsg dmsg = build_display_list_msg();
            if (!quic_host_.send_display_list(dmsg, ts_ns, send_quic)) {
                display_list_dirty_.store(true, std::memory_order_release);
            }
        }

        if (display_modes_dirty_.exchange(false, std::memory_order_acq_rel)) {
            const net::DisplayModesMsg mmsg = build_display_modes_msg();
            if (!mmsg.modes.empty() && !quic_host_.send_display_modes(mmsg, ts_ns, send_quic)) {
                display_modes_dirty_.store(true, std::memory_order_release);
            }
        }

        // 每 250 ms 轮询当前会话锁屏态（WTS_SESSIONSTATE_LOCK），变化或初连时主动推送给控制端。
        // 仅在有活跃控制端时查询 WTS，并将“轮询”与“发送重试”分离，避免 send 失败时每轮高频调用 WTS。
        if (quic_host_.has_active_client()) {
            const int64_t now_lock = now_us();
            const bool dirty_now = lock_state_dirty_.exchange(false, std::memory_order_acq_rel);
            const bool can_unlock_now = follow_input_desktop_ && inject_input_ && !ephemeral_mode_;
            if (last_lock_poll_us_ == 0 || now_lock - last_lock_poll_us_ >= 250000 || dirty_now) {
                last_lock_poll_us_ = now_lock;
                const bool locked_now = !ephemeral_mode_ && is_current_session_locked();
                cached_session_locked_ = locked_now;
                if (dirty_now || locked_now != last_sent_locked_ || can_unlock_now != last_sent_can_unlock_) {
                    lock_state_tx_pending_ = true;
                }
            }
            if (lock_state_tx_pending_) {
                net::LockStateMsg lmsg{cached_session_locked_, can_unlock_now};
                if (quic_host_.send_lock_state(lmsg, ts_ns, send_quic)) {
                    last_sent_locked_ = cached_session_locked_;
                    last_sent_can_unlock_ = can_unlock_now;
                    lock_state_tx_pending_ = false;
                }
            }

            std::optional<net::UnlockResultMsg> ures;
            {
                const std::lock_guard<std::mutex> lock(unlock_mutex_);
                if (pending_unlock_result_.has_value()) {
                    ures = std::move(pending_unlock_result_);
                    pending_unlock_result_.reset();
                }
            }
            if (ures.has_value()) {
                if (!quic_host_.send_unlock_result(*ures, ts_ns, send_quic)) {
                    const std::lock_guard<std::mutex> lock(unlock_mutex_);
                    if (!pending_unlock_result_.has_value()) {
                        pending_unlock_result_ = std::move(ures);
                    }
                }
            }
        }

        if (stream_caps_dirty_.exchange(false, std::memory_order_acq_rel)) {
            net::StreamCapabilitiesMsg smsg{};
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                smsg.host_codec_mask =
                    net::effective_host_codec_mask(pending_host_codec_mask_, pinned_codec_, host_chroma_);
                smsg.active_codec = client_.active ? client_.codec : pending_active_codec_;
                smsg.active_chroma_444 = client_.active ? client_.chroma_444 : pending_active_chroma_444_;
            }
            if (!quic_host_.send_stream_capabilities(smsg, ts_ns, send_quic)) {
                stream_caps_dirty_.store(true, std::memory_order_release);
            }
        }

        if (privacy_state_dirty_.exchange(false, std::memory_order_acq_rel)) {
            net::PrivacyStateMsg pmsg{};
            pmsg.supported = !ephemeral_mode_ && PrivacyScreen::is_supported();
            pmsg.enabled = pmsg.supported && privacy_screen_.enabled();
            if (!quic_host_.send_privacy_state(pmsg, ts_ns, send_quic)) {
                privacy_state_dirty_.store(true, std::memory_order_release);
            }
        }

        if (enable_clipboard_ && clipboard_tx_dirty_.exchange(false, std::memory_order_acq_rel)) {
            net::ClipboardMsg cmsg{};
            {
                const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
                cmsg.text = pending_clipboard_tx_;
            }
            if (quic_host_.send_clipboard(cmsg, ts_ns, send_quic)) {
                clipboard_sent_.fetch_add(1);
            } else {
                clipboard_tx_dirty_.store(true, std::memory_order_release);
            }
        }

        {
            std::optional<net::FileClipboardManifestMsg> manifest_tx;
            std::deque<net::FilePullRequestMsg> pull_reqs_tx;
            {
                const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
                if (pending_file_manifest_tx_.has_value()) {
                    manifest_tx = std::move(pending_file_manifest_tx_);
                    pending_file_manifest_tx_.reset();
                }
                pull_reqs_tx.swap(pending_pull_requests_tx_);
            }
            if (manifest_tx.has_value()) {
                if (quic_host_.send_file_clipboard_manifest(*manifest_tx, ts_ns, send_quic)) {
                    clipboard_sent_.fetch_add(1);
                } else {
                    const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
                    if (!pending_file_manifest_tx_.has_value()) {
                        pending_file_manifest_tx_ = std::move(manifest_tx);
                    }
                }
            }
            for (auto it = pull_reqs_tx.begin(); it != pull_reqs_tx.end(); ++it) {
                if (!quic_host_.send_file_pull_request(*it, ts_ns, send_quic)) {
                    const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
                    for (auto rit = pull_reqs_tx.end(); rit != it;) {
                        --rit;
                        pending_pull_requests_tx_.push_front(*rit);
                    }
                    break;
                }
            }
            while (quic_host_.can_open_bulk_uni_stream()) {
                net::BulkChunkPullFn next_pull;
                {
                    const std::lock_guard<std::mutex> lock(clipboard_tx_mutex_);
                    if (pending_bulk_streams_.empty()) {
                        break;
                    }
                    next_pull = std::move(pending_bulk_streams_.front());
                    pending_bulk_streams_.pop_front();
                }
                if (quic_host_.open_bulk_uni_stream(std::move(next_pull), ts_ns, send_quic) < 0) {
                    break;
                }
            }
        }

        if (cursor_dirty_.exchange(false, std::memory_order_acq_rel)) {
            net::NormalizedCursor snapshot{};
            bool have_cursor = false;
            {
                const std::lock_guard<std::mutex> lock(cursor_mutex_);
                if (has_latest_cursor_) {
                    snapshot = latest_cursor_;
                    have_cursor = true;
                }
            }
            if (have_cursor) {
                net::CursorShapeMsg msg{};
                if (cursor_tx_tracker_.prepare(snapshot, msg)) {
                    if (quic_host_.send_cursor_shape(msg, ts_ns, send_quic)) {
                        cursor_updates_sent_.fetch_add(1);
                    } else {
                        // 发送失败时重置发送端缓存视图并保留脏标记，下次 tick 自动补发完整同步。
                        cursor_tx_tracker_.reset();
                        cursor_dirty_.store(true, std::memory_order_release);
                    }
                }
            }
        }

        const int64_t now = now_us();
        const bool desktop_inacc = capture_desktop_inaccessible_.load(std::memory_order_acquire);
        if (!inject_input_) {
            const net::InputBlockReason vo_reason = desktop_inacc
                ? net::InputBlockReason::desktop_inaccessible
                : net::InputBlockReason::view_only;
            if (input_state_force_send_ || !last_sent_input_blocked_ || last_sent_input_reason_ != vo_reason) {
                net::InputStateMsg msg{};
                msg.remote_blocked = true;
                msg.reason = vo_reason;
                msg.remaining_ms = 0;
                if (quic_host_.send_input_state(msg, ts_ns, send_quic)) {
                    input_state_force_send_ = false;
                    input_state_dirty_.store(false, std::memory_order_release);
                    last_sent_input_blocked_ = true;
                    last_sent_input_reason_ = vo_reason;
                    last_input_state_sent_us_ = now;
                }
            }
            return;
        }

        if (current_process_integrity_rid() < SECURITY_MANDATORY_SYSTEM_RID
            && (last_uipi_poll_us_ == 0 || now - last_uipi_poll_us_ >= 250000)) {
            last_uipi_poll_us_ = now;
            const bool uipi_now = is_foreground_uipi_blocked();
            if (uipi_now != uipi_input_blocked_) {
                uipi_input_blocked_ = uipi_now;
                if (uipi_now) {
                    input_injector_.release_all();
                }
            }
        }

        const net::LocalInputArbiterSnapshot arb = input_arbiter_.snapshot(now);
        const bool eff_blocked = desktop_inacc || arb.blocked || uipi_input_blocked_;
        const net::InputBlockReason eff_reason = desktop_inacc
            ? net::InputBlockReason::desktop_inaccessible
            : (arb.blocked
                   ? net::InputBlockReason::local_user_active
                   : (uipi_input_blocked_ ? net::InputBlockReason::uipi_elevated : net::InputBlockReason::none));
        const uint32_t eff_remaining_ms = (!desktop_inacc && arb.blocked) ? arb.remaining_ms : 0u;
        const bool state_changed = (eff_blocked != last_sent_input_blocked_)
            || (eff_reason != last_sent_input_reason_);
        const bool dirty = input_state_dirty_.load(std::memory_order_acquire);
        const bool refresh_due = arb.blocked && dirty && (now - last_input_state_sent_us_ >= 400000);
        if (!arb.blocked && dirty && !state_changed) {
            input_state_dirty_.store(false, std::memory_order_release);
        }
        if (input_state_force_send_ || state_changed || refresh_due) {
            net::InputStateMsg msg{};
            msg.remote_blocked = eff_blocked;
            msg.reason = eff_reason;
            msg.remaining_ms = eff_remaining_ms;
            if (quic_host_.send_input_state(msg, ts_ns, send_quic)) {
                if (state_changed) {
                    if (eff_reason == net::InputBlockReason::desktop_inaccessible) {
                        log(PF_LOG_WARNING,
                            "host: desktop capture blocked by lock screen / screensaver / UAC secure desktop "
                            "(enable PlayfastService SYSTEM service to stream and control secure desktops)");
                    } else if (eff_reason == net::InputBlockReason::local_user_active) {
                        log(PF_LOG_INFO,
                            "host: local physical input detected; suppressing remote input for %u ms",
                            arb.remaining_ms);
                    } else if (eff_reason == net::InputBlockReason::uipi_elevated) {
                        log(PF_LOG_WARNING,
                            "host: remote input blocked by Windows UIPI or secure desktop "
                            "(enable PlayfastService SYSTEM service to control elevated windows and lock screen)");
                    } else {
                        log(PF_LOG_INFO, "host: remote input resumed");
                    }
                }
                input_state_dirty_.store(false, std::memory_order_release);
                input_state_force_send_ = false;
                last_sent_input_blocked_ = eff_blocked;
                last_sent_input_reason_ = eff_reason;
                last_input_state_sent_us_ = now;
            }
        }
    }

    // 控制线程：驱动 QUIC 控制面并收控制端发来的媒体控制包（client_report / nack）。
    void control_main()
    {
        ensure_thread_per_monitor_dpi_aware();
        uint8_t datagram[2048];
        const bool filtered = sim_ && sim_->filters_incoming();
        const net::SendDatagramFn send_quic = [this](const net::Endpoint &to, const uint8_t *data, size_t size) {
            dispatch_datagram(route_for(to), data, size, false);
        };
        const net::SendDatagramFn send_direct = [this](const net::Endpoint &to, const uint8_t *data, size_t size) {
            route_for(to).send(socket_, data, size);
        };

        while (!stop_.load()) {
            const uint64_t ts_ns = now_ns();
            if (signaling_.enabled()) {
                signaling_.tick(now_us(), client_active_.load(std::memory_order_acquire), socket_);
            }
            if (notify_error_pending_.exchange(false)) {
                std::string err_copy;
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    err_copy = error_;
                }
                quic_host_.notify_host_error(PF_ERR_DEVICE, err_copy, ts_ns, send_quic);
            }
            if (disconnect_requested_.exchange(false, std::memory_order_acq_rel)) {
                quic_host_.drop_active_client("disconnected by host", ts_ns, send_quic);
            }
            flush_cursor_and_input_state(ts_ns, send_quic);
            quic_host_.tick(ts_ns, send_quic);

            // 检查已认证控制端的媒体面心跳是否超时（例如对端进程被强杀、来不及发 QUIC CONNECTION_CLOSE）。
            bool media_timed_out = false;
            {
                const int64_t now = now_us();
                const std::lock_guard<std::mutex> lock(mutex_);
                if (client_.active && now - client_.last_seen_us > kClientTimeoutUs) {
                    media_timed_out = true;
                }
            }
            if (media_timed_out) {
                quic_host_.drop_active_client("media heartbeat timeout", now_ns(), send_quic);
            }
#if defined(PF_HAS_MINISKYDIVE_HOST)
            if (client_active_.load(std::memory_order_acquire)) {
                agent::TunnelMessage agent_msg;
                int sent_agent = 0;
                while (sent_agent < 16 && agent_tx_.pop(agent_msg)) {
                    auto frame = agent::encode_tunnel_frame(agent_msg.kind, agent_msg.payload);
                    agent::secure_wipe(agent_msg.payload);
                    if (!frame.empty()) {
                        quic_host_.send_agent_message(frame.data(), frame.size(), ts_ns, send_quic);
                        agent::secure_wipe(frame);
                    }
                    ++sent_agent;
                }
            }
#endif

            // 活跃会话期间把轮询上限收到 4 ms（待发大块控制流如 256 KiB 剪贴板时压到 1 ms），无连接时维持 25 ms 低功耗待机。
            const uint32_t max_wait_ms =
                (quic_host_.has_pending_tx() || has_pending_host_tx(quic_host_.can_open_bulk_uni_stream()))
                ? 1u
                : (client_active_.load(std::memory_order_acquire) ? 4u : 25u);
            uint32_t wait_ms = filtered ? 1u : max_wait_ms;
            const uint64_t expiry = quic_host_.next_expiry_ns();
            const uint64_t cur_ns = now_ns();
            if (expiry != UINT64_MAX && !filtered) {
                const uint64_t delta_ms = expiry > cur_ns ? (expiry - cur_ns + 999999ull) / 1000000ull : 1ull;
                wait_ms = static_cast<uint32_t>(std::clamp<uint64_t>(delta_ms, 1ull, static_cast<uint64_t>(max_wait_ms)));
            }

            net::Endpoint from;
            const int received = socket_.receive(datagram, sizeof(datagram), wait_ms, &from);
            if (received < 0) {
                fail("UDP receive failed");
                break;
            }
            if (received > 0) {
                net::Endpoint effective_from = from;
                const uint8_t *effective_data = datagram;
                size_t effective_size = static_cast<size_t>(received);
                bool deliver = true;
                if (signaling_.enabled()) {
                    const auto act = signaling_.on_datagram(
                        from, datagram, static_cast<size_t>(received), now_us(),
                        client_active_.load(std::memory_order_acquire), socket_, effective_from, effective_data,
                        effective_size);
                    if (act == net::HostSignalingAgent::InboundAction::consumed) {
                        deliver = false;
                    }
                }
                if (deliver) {
                    if (!filtered) {
                        handle_datagram(effective_from, effective_data, effective_size, send_quic);
                    } else {
                        sim_->hold(effective_from, effective_data, effective_size);
                    }
                }
            }
            if (!filtered) {
                continue;
            }
            for (size_t size = 0; (size = sim_->release(from, datagram, sizeof(datagram))) != 0;) {
                handle_datagram(from, datagram, size, send_quic);
            }
        }

        // 优雅退出时直接向活跃控制端发 QUIC CONNECTION_CLOSE（不经过 NetSim 延迟队列），并释放所有未松开按键。
        if (inject_input_) {
            input_injector_.release_all();
        }
#if defined(PF_HAS_MINISKYDIVE_HOST)
        agent_tx_.clear();
        if (miniskydive_) {
            miniskydive_->stop();
        }
#endif
        quic_host_.shutdown(now_ns(), send_direct);
    }

    // 控制线程：按 RFC 9443 首字节分流 QUIC 控制包与自研 UDP 媒体控制包。
    void handle_datagram(const net::Endpoint &from, const uint8_t *datagram, size_t size,
                         const net::SendDatagramFn &send_quic)
    {
        if (size == 0) {
            return;
        }
        if (net::is_quic_packet(datagram, size)) {
            quic_host_.on_packet(from, datagram, size, now_ns(), send_quic);
            return;
        }

        uint64_t active_generation = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            // 仅接受已通过 QUIC 控制面认证的活跃控制端的加密媒体包，绝不为未认证来源启动推流或触发验签。
            if (!client_.active || from != client_.endpoint) {
                if (ignored_++ == 0) {
                    log(PF_LOG_WARNING,
                        "host: ignoring unauthenticated or mismatched media datagram from %s; further ones are not "
                        "logged",
                        net::to_string(from).c_str());
                }
                return;
            }
            active_generation = client_generation_;
        }

        uint8_t plain[2048];
        size_t plain_size = 0;
        const net::MediaDecryptStatus status = media_rx_.decrypt(datagram, size, plain, sizeof(plain), plain_size);
        if (status == net::MediaDecryptStatus::replayed) {
            return;
        }
        if (status != net::MediaDecryptStatus::ok) {
            if (ignored_++ == 0) {
                log(PF_LOG_WARNING,
                    "host: dropping media datagram from %s that failed AEAD authentication; further ones are not "
                    "logged",
                    net::to_string(from).c_str());
            }
            return;
        }

        net::PacketType type{};
        if (!net::classify(plain, plain_size, type)) {
            return;
        }

        if (type == net::PacketType::nack) {
            net::Nack nack;
            if (net::parse_nack(plain, plain_size, nack)) {
                retransmit(from, active_generation, nack);
            }
            return;
        }

        if (type == net::PacketType::input) {
            net::InputPacket input_pkt;
            if (!net::parse_input_packet(plain, plain_size, input_pkt)) {
                return;
            }
            const int64_t now = now_us();
            bool valid_client = false;
            InputGeometry geometry{};
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (client_.active && from == client_.endpoint && client_generation_ == active_generation
                    && input_pkt.client_id == client_.id) {
                    valid_client = true;
                    client_.last_seen_us = now;
                    geometry = input_geometry_;
                }
            }
            if (!valid_client) {
                return;
            }
            input_packets_received_.fetch_add(1);
            if (release_remote_input_pending_.exchange(false, std::memory_order_acq_rel) && inject_input_) {
                input_injector_.release_all();
            }
            // 注意：即便当前处于本地 5 秒防争抢屏蔽期，仍须执行 input_rx_.accept 并回发 input_ack，
            // 从而让控制端 InputSender 立即清理已送达事件，避免 5 秒结束后旧输入被重传“补放”。
            const size_t delivered = input_rx_.accept(input_pkt, [this, &geometry, now](const pf_input_event &ev) {
                if (inject_input_) {
                    if (input_arbiter_.allow_remote(now)) {
                        if (!input_injector_.inject(ev, geometry.frame_width, geometry.frame_height,
                                                    geometry.output_rect)) {
                            last_uipi_poll_us_ = now;
                            if (is_foreground_uipi_blocked() && !uipi_input_blocked_) {
                                uipi_input_blocked_ = true;
                                input_injector_.release_all();
                            }
                        } else if (uipi_input_blocked_) {
                            uipi_input_blocked_ = false;
                            last_uipi_poll_us_ = now;
                        }
                    }
                }
                if (on_input_ != nullptr) {
                    on_input_(&ev, on_input_user_);
                }
            });
            if (delivered != 0) {
                input_events_received_.fetch_add(delivered);
            }
            if (input_rx_.has_delivered()) {
                net::InputAck ack;
                ack.client_id = input_pkt.client_id;
                ack.ack_sequence = input_rx_.last_delivered_sequence();
                uint8_t ack_out[net::kInputAckSize];
                net::write_input_ack(ack, ack_out);
                send_media_control(from, active_generation, ack_out, sizeof(ack_out));
            }
            return;
        }

        if (type != net::PacketType::client_report) {
            return;
        }

        net::ClientReport report;
        if (!net::parse_client_report(plain, plain_size, report)) {
            return;
        }

        const int64_t now = now_us();
        bool reply = false;
        uint32_t stream_id = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!client_.active || from != client_.endpoint || client_generation_ != active_generation
                || report.client_id != client_.id) {
                if (ignored_++ == 0) {
                    log(PF_LOG_WARNING,
                        "host: ignoring mismatched media report from %s; further ones are not logged",
                        net::to_string(from).c_str());
                }
            } else if (report.version != net::kProtocolVersion) {
                reply = true;
                stream_id = client_.stream_id;
            } else {
                reply = true;
                if (static_cast<int32_t>(report.refresh_request - client_.refresh_request) > 0) {
                    client_.refresh_request = report.refresh_request;
                    refresh_.store(kRefreshPending
                                   | (report.have_last_good ? kRefreshRecover | report.last_good : 0));
                }
                client_.last_seen_us = now;
                client_.loss_permille = report.loss_permille;
                client_.nack_disabled = report.nack_disabled || report.relay_active;
                stream_id = client_.stream_id;
            }
        }
        if (reply && report.version == net::kProtocolVersion) {
            net::AbrFeedback fb{};
            fb.standing_queue_us = report.standing_queue_us;
            fb.rx_rate_kbps = report.rx_rate_kbps;
            const uint32_t srv_cap = signaling_.relay_max_kbps();
            fb.max_link_kbps = (report.max_link_kbps != 0) ? report.max_link_kbps : (report.relay_active ? srv_cap : 0u);
            fb.loss_permille = report.loss_permille;
            fb.relay_active = report.relay_active;
            fb.has_abr_telemetry = report.has_abr_telemetry;
            uint32_t pending_kbps = 0;
            bool should_apply = false;
            {
                const std::lock_guard<std::mutex> abr_lock(abr_mutex_);
                abr_.on_feedback(fb, now);
                current_target_bitrate_kbps_.store(abr_.target_bitrate_kbps(), std::memory_order_relaxed);
                should_apply = abr_.take_pending_bitrate(now, pending_kbps);
            }
            if (should_apply && pending_kbps != 0) {
                pending_abr_bitrate_kbps_.store(pending_kbps, std::memory_order_release);
            }
        }
        if (reply) {
            net::HostReport answer;
            answer.client_id = report.client_id;
            answer.client_time_us = report.client_time_us;
            answer.host_time_us = now;
            answer.stream_id = stream_id;
            uint8_t out[net::kHostReportSize];
            net::write_host_report(answer, out);
            send_media_control(from, active_generation, out, sizeof(out));
        }
    }

    // 控制线程：控制端说某一帧的某几个包没收到。那一帧还留着就重发，不在了就不理
    // （控制端等不到会求救）。只听当前这个已认证控制端的。
    void retransmit(const net::Endpoint &from, uint64_t generation, const net::Nack &nack)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!client_.active || from != client_.endpoint || client_generation_ != generation
                || nack.client_id != client_.id) {
                return;
            }
        }
        uint8_t datagram[net::kVideoHeaderSize + net::kMaxVideoPayload];
        const std::lock_guard<std::mutex> lock(sent_mutex_);
        const SentFrame &sent = sent_[nack.frame_index % kSentFrames];
        if (!sent.valid || sent.index != nack.frame_index) {
            return;
        }
        const auto resend = [&](size_t packet) {
            const size_t size = net::build_video_packet(sent.index, sent.ref_distance, sent.data.data(),
                                                        sent.data.size(), packet, datagram);
            if (size == 0) {
                return; // 包序号越界
            }
            if (send_media(from, generation, datagram, size) == MediaSendResult::sent) {
                packets_retransmitted_.fetch_add(1);
            }
        };
        if (nack.packets.empty()) {
            // 整帧。只对小帧这么做：大帧一个包都没到的可能性很小，而重发它很贵。
            const size_t count = net::video_packet_count(sent.data.size());
            if (count <= net::kMaxWholeFrameResend) {
                for (size_t i = 0; i < count; ++i) {
                    resend(i);
                }
            }
            return;
        }
        for (const uint16_t packet : nack.packets) {
            resend(packet);
        }
    }

    enum class MediaSendResult { sent, stale, failed };

    // 根据对端是局域网直连还是 WAN 逻辑对端，自动走零拷贝 4B 中继封装或直连 UDP 发出。
    net::PeerRoute route_for(const net::Endpoint &to) const
    {
        if (signaling_.enabled()) return signaling_.route().for_host_peer(to);
        return {PF_CONN_DIRECT, to};
    }

    bool dispatch_datagram(const net::PeerRoute &route, const uint8_t *data, size_t size, bool is_media_packet)
    {
        if (!sim_) return route.send(socket_, data, size);
        uint8_t wrapped[net::kRelayHeaderSize + net::kMaxDatagram];
        if (route.mode == PF_CONN_RELAY) {
            if (size > net::kMaxDatagram) return false;
            net::write_relay_header(route.relay_dir_byte, route.relay_slot_token24, wrapped);
            std::memcpy(wrapped + net::kRelayHeaderSize, data, size);
            data = wrapped;
            size += net::kRelayHeaderSize;
        } else if (route.mode != PF_CONN_DIRECT) return false;
        if (is_media_packet) {
            sim_->send(route.wire_target, data, size);
        } else {
            sim_->send_control(route.wire_target, data, size);
        }
        return true;
    }

    // 发一个视频包或冗余包：在加密锁内填发送序号、做 AES-256-GCM 封装，再过一遍坏网络模拟（开了的话）。
    // 采集线程和控制线程都会调。
    MediaSendResult send_media(const net::Endpoint &to, uint64_t generation, uint8_t *data, size_t size)
    {
        // Resolve before checking the media generation. A suspended sender
        // must never look up a replacement session's route after encryption.
        const auto route = route_for(to);
        uint8_t cipher[net::kMaxDatagram];
        size_t cipher_size = 0;
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            if (!media_tx_.active() || media_tx_generation_ != generation) {
                return MediaSendResult::stale;
            }
            net::set_packet_sequence(data, send_sequence_++);
            if (!media_tx_.encrypt(data, size, cipher, sizeof(cipher), cipher_size)) {
                return MediaSendResult::failed;
            }
        }
        return dispatch_datagram(route, cipher, cipher_size, true) ? MediaSendResult::sent : MediaSendResult::failed;
    }

    // 发一个音频数据报：独立于视频发送序号（不改写音频包头），用同一方向 AES-256-GCM 加密器封装。
    MediaSendResult send_audio(const net::Endpoint &to, uint64_t generation, const uint8_t *plain, size_t size)
    {
        const auto route = route_for(to);
        uint8_t cipher[net::kMaxDatagram];
        size_t cipher_size = 0;
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            if (!media_tx_.active() || media_tx_generation_ != generation) {
                return MediaSendResult::stale;
            }
            if (!media_tx_.encrypt(plain, size, cipher, sizeof(cipher), cipher_size)) {
                return MediaSendResult::failed;
            }
        }
        return dispatch_datagram(route, cipher, cipher_size, true) ? MediaSendResult::sent : MediaSendResult::failed;
    }

    // 发一个媒体面控制回复包（host_report）：用同一方向加密器封装，走控制通道（只叠加对称延迟和断流）。
    bool send_media_control(const net::Endpoint &to, uint64_t generation, const uint8_t *plain, size_t size)
    {
        const auto route = route_for(to);
        uint8_t cipher[net::kMaxDatagram];
        size_t cipher_size = 0;
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            if (!media_tx_.active() || media_tx_generation_ != generation) {
                return false;
            }
            if (!media_tx_.encrypt(plain, size, cipher, sizeof(cipher), cipher_size)) {
                return false;
            }
        }
        return dispatch_datagram(route, cipher, cipher_size, false);
    }

    struct SentFrame {
        bool valid = false;
        uint32_t index = 0;
        uint16_t ref_distance = 0; // 它依赖前面第几帧；关键帧是 0
        std::vector<uint8_t> data; // 帧信息 + 码流
    };

    net::HostIdentity identity_;
    HANDLE local_host_marker_ = nullptr;
    std::string data_dir_;
    bool disable_abr_ = false;
    uint32_t min_bitrate_kbps_ = 1500;
    std::mutex abr_mutex_;
    net::AbrController abr_;
    std::atomic<uint32_t> pending_abr_bitrate_kbps_{0};
    std::atomic<uint32_t> current_target_bitrate_kbps_{kDefaultBitrateKbps};
    std::atomic<bool> refine_requested_{false};
    net::HostSignalingAgent signaling_;
    pf_codec pinned_codec_ = static_cast<pf_codec>(0);
    pf_chroma host_chroma_ = PF_CHROMA_420;
    uint32_t default_bitrate_kbps_ = kDefaultBitrateKbps;
    uint32_t host_codec_mask_ = 0;
    uint8_t initial_reference_window_ = 1;
    bool initial_can_recover_ = false;
    uint32_t pending_host_codec_mask_ = 0;
    pf_codec pending_active_codec_ = static_cast<pf_codec>(0);
    bool pending_active_chroma_444_ = false;
    uint8_t pending_reference_window_ = 1;
    bool pending_can_recover_ = false;
    std::atomic<bool> host_caps_dirty_{false};
    std::atomic<bool> stream_caps_dirty_{false};

    pf_codec codec_ = PF_CODEC_HEVC;
    bool chroma_444_ = false;
    uint32_t bitrate_kbps_ = kDefaultBitrateKbps;
    uint32_t reference_window_ = EncoderConfig().reference_window;
    DesktopOutput output_;
    bool restrict_addr_ = false;
    uint32_t allow_addr_ = 0;

    // 采集线程独占
    ComPtr<ID3D11Device> device_;
    std::unique_ptr<DxgiCapture> capture_;
    std::unique_ptr<VideoConverter> converter_;
    std::unique_ptr<VideoEncoder> encoder_;
    uint32_t pipeline_capture_width_ = 0;
    uint32_t pipeline_capture_height_ = 0;
    uint32_t pipeline_width_ = 0;
    uint32_t pipeline_height_ = 0;
    std::atomic<uint32_t> capture_width_atomic_{0};
    std::atomic<uint32_t> capture_height_atomic_{0};
    std::atomic<uint32_t> encode_width_atomic_{0};
    std::atomic<uint32_t> encode_height_atomic_{0};

    // 控制线程独占（初始化完成后）
#if defined(PF_HAS_MINISKYDIVE_HOST)
    std::unique_ptr<agent::MiniSkydiveHostProcess> miniskydive_;
    agent::TunnelQueue agent_tx_;
#endif
    net::QuicControlHost quic_host_;
    net::MediaDecryptor media_rx_;
    net::InputReceiver input_rx_;
    WinInputInjector input_injector_;
    net::CursorTxTracker cursor_tx_tracker_;
    bool inject_input_ = false;
    uint32_t local_input_hold_ms_ = PF_DEFAULT_LOCAL_INPUT_HOLD_MS;
    bool last_sent_input_blocked_ = false;
    net::InputBlockReason last_sent_input_reason_ = net::InputBlockReason::none;
    bool uipi_input_blocked_ = false;
    int64_t last_uipi_poll_us_ = 0;
    bool input_state_force_send_ = false;
    int64_t last_input_state_sent_us_ = 0;
    pf_input_callback on_input_ = nullptr;
    void *on_input_user_ = nullptr;
    uint64_t ignored_ = 0;

    // 跨线程共享：本地物理键鼠仲裁器（Raw Input 线程写，控制线程/status 读）与光标最新快照（采集线程写，控制线程读）。
    net::LocalInputArbiter input_arbiter_;
    LocalInputMonitor local_input_monitor_;
    ClipboardMonitor clipboard_monitor_;
    PrivacyScreen privacy_screen_;
    LocalFileManifestRegistry local_file_manifests_;
    std::shared_ptr<RemotePullCoordinator> remote_pull_coord_;
    DroppedFileReceiver dropped_file_rx_;
    net::InboundBulkStreamDemux inbound_bulk_demux_;
    std::map<int64_t, std::vector<uint8_t>> rx_png_streams_;
    DisplayModeManager display_mode_mgr_;
    bool ephemeral_mode_ = false;
    bool follow_input_desktop_ = false;
    bool enable_clipboard_ = true;
    std::atomic<bool> client_active_{false};
    std::atomic<bool> disconnect_requested_{false};
    std::atomic<bool> release_remote_input_pending_{false};
    std::atomic<bool> input_state_dirty_{false};
    std::atomic<bool> capture_desktop_inaccessible_{false};
    std::atomic<bool> center_pointer_pending_{false};
    std::atomic<bool> cursor_reset_pending_{false};
    std::atomic<bool> display_list_dirty_{false};
    std::atomic<bool> display_modes_dirty_{false};
    std::atomic<bool> lock_state_dirty_{false};
    std::atomic<bool> privacy_state_dirty_{false};
    int64_t last_lock_poll_us_ = 0;
    bool cached_session_locked_ = false;
    bool lock_state_tx_pending_ = false;
    bool last_sent_locked_ = false;
    bool last_sent_can_unlock_ = false;
    std::atomic<bool> unlock_in_progress_{false};
    std::atomic<uint64_t> unlock_generation_{0};
    std::mutex unlock_mutex_;
    std::thread unlock_thread_;
    std::optional<net::UnlockResultMsg> pending_unlock_result_;
    std::atomic<uint32_t> pending_display_select_{UINT32_MAX};
    std::atomic<uint32_t> pending_format_select_{0};
    uint32_t initial_capture_output_ = 0;
    std::atomic<uint32_t> active_display_index_{0};
    std::atomic<uint32_t> display_count_{0};
    static constexpr size_t kMaxQueuedBulkStreams = 1024;
    mutable std::mutex clipboard_tx_mutex_;
    std::string pending_clipboard_tx_;
    std::optional<net::FileClipboardManifestMsg> pending_file_manifest_tx_;
    std::deque<net::FilePullRequestMsg> pending_pull_requests_tx_;
    std::deque<net::BulkChunkPullFn> pending_bulk_streams_;
    std::atomic<bool> clipboard_tx_dirty_{false};
    std::atomic<uint64_t> clipboard_sent_{0};
    std::atomic<uint64_t> clipboard_received_{0};
    std::mutex cursor_mutex_;
    net::NormalizedCursor latest_cursor_;
    bool has_latest_cursor_ = false;
    std::atomic<bool> cursor_dirty_{false};
    std::atomic<uint64_t> cursor_updates_sent_{0};

    // 由 media_tx_mutex_ 保护：采集线程和控制线程共用发送加密器与发送序号。
    std::mutex media_tx_mutex_;
    net::MediaEncryptor media_tx_;
    uint64_t media_tx_generation_ = 0;
    uint16_t send_sequence_ = 0;

    net::UdpSocket socket_;
    std::unique_ptr<net::NetSim> sim_; // 声明在 socket_ 之后，先于它销毁
    std::thread capture_thread_;
    std::thread audio_thread_;
    std::thread control_thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> notify_error_pending_{false};
    // 控制端的求救：控制线程写，采集线程取走。0 = 没有；格式见 kRefreshPending。
    std::atomic<uint64_t> refresh_{0};
    std::atomic<uint64_t> frames_sent_{0};
    std::atomic<uint64_t> bytes_sent_{0};
    std::atomic<uint64_t> keyframes_sent_{0};
    std::atomic<uint64_t> recovery_frames_sent_{0};
    std::atomic<uint64_t> packets_retransmitted_{0};
    std::atomic<uint64_t> fec_packets_sent_{0};
    std::atomic<uint32_t> fec_percent_{0};
    std::atomic<uint64_t> input_events_received_{0};
    std::atomic<uint64_t> input_packets_received_{0};
    std::atomic<uint64_t> audio_frames_sent_{0};
    std::atomic<uint64_t> audio_bytes_sent_{0};
    bool enable_audio_ = false;
    uint32_t audio_bitrate_kbps_ = PF_AUDIO_DEFAULT_BITRATE_KBPS;
    int fixed_fec_percent_ = -1; // >= 0：由 PF_FEC 定死

    // 最近发过的帧，按帧序号取模存放。采集线程写，控制线程读。
    std::mutex sent_mutex_;
    SentFrame sent_[kSentFrames];

    // 由 mutex_ 保护
    struct InputGeometry {
        uint32_t frame_width = 0;
        uint32_t frame_height = 0;
        RECT output_rect{};
    };
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Client client_;
    std::optional<net::SetDisplayModeMsg> pending_display_mode_;
    InputGeometry input_geometry_;
    uint64_t client_generation_ = 0;
    bool view_size_pending_ = false;
    int64_t view_size_changed_us_ = 0;
    bool failed_ = false;
    std::string error_;
};

} // namespace

pf_result create_host(const pf_host_config &config, bool ephemeral_port, std::unique_ptr<Host> &host,
                      std::string &error)
{
    auto stream_host = std::make_unique<StreamHost>();
    const pf_result result = stream_host->init(config, ephemeral_port, error);
    if (result != PF_OK) {
        return result;
    }
    host = std::move(stream_host);
    return PF_OK;
}

pf_result get_capture_output(uint32_t index, pf_output_info &info)
{
    DesktopOutput output;
    if (!find_desktop_output(index, output)) {
        return PF_ERR_NOT_FOUND;
    }
    info = {};
    std::snprintf(info.name, sizeof(info.name), "%s", narrow(output.output_desc.DeviceName).c_str());
    std::snprintf(info.adapter, sizeof(info.adapter), "%s", narrow(output.adapter_desc.Description).c_str());
    const RECT &rect = output.output_desc.DesktopCoordinates;
    info.x = rect.left;
    info.y = rect.top;
    info.width = static_cast<uint32_t>(rect.right - rect.left);
    info.height = static_cast<uint32_t>(rect.bottom - rect.top);
    info.native_monitor = output.output_desc.Monitor;
    return PF_OK;
}

} // namespace pf
