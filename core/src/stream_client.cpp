// 控制端：先走 QUIC 控制面（TLS 1.3 + SPAKE2 + 硬件编解码能力协商），认证通过后再收视频码流并硬解，
// 把显存纹理交给调用方。
//
//   接收线程                                             调用方线程（上屏用的 D3D11 设备）
//   QUIC 控制面（与媒体面共用同一个 UDP socket，首字节分流）  D3D11VA 解码 -> 纹理交给调用方
//   认证通过后：每 100 ms 发 client_report（保活/对时/求救）
//   收 host_report -> 估计时钟差
//   收视频包 -> 拼回帧（缺包就催重传）-> 队列          ==>
//
// 本机回环（LoopbackSession）就是在同一个进程里起一个只听 127.0.0.1 的临时被控端（纯内存临时身份），
// 再用这里的 RemoteSession 连它，完整走一遍 QUIC 控制面和 UDP 媒体面。
//
// 丢了包怎么办，一层一层来：
//   1. 冗余包（FEC）够就直接算回来；
//   2. 不够就催重传（nack）；
//   3. 催过之后等一小会儿还没补齐，就向被控端求救，带上手里最新的一帧好画面：被控端发一个只依赖它的
//      普通帧（参考帧失效），不用发关键帧。重传照样等着，哪个先到用哪个；
//   4. 求救几次都没用，或者手里根本没有好画面（刚连上、解码出了错），才要关键帧。

#include "session.h"

#include "log.h"
#include "net/abr_controller.h"
#if defined(PF_HAS_AGENT_SESSION)
#include "agent_tunnel.h"
#endif
#include "net/audio_channel.h"
#include "net/clock_sync.h"
#include "net/control_protocol.h"
#include "net/cursor_shape.h"
#include "net/identity.h"
#include "net/input_channel.h"
#include "net/media_crypto.h"
#include "net/media_packet.h"
#include "net/nat_traversal.h"
#include "net/quic_control.h"
#include "net/udp_socket.h"
#if defined(_WIN32)
#  include "win/clipboard_monitor.h"
#  include "win/d3d11_util.h"
#  include "win/file_transfer_win.h"
#  include "win/hw_decoder.h"
#elif defined(__ANDROID__)
#  include "android/mediacodec_decoder.h"
#  include <android/native_window.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <vector>

namespace pf {

namespace {

#if defined(_WIN32)
using namespace pf::win;
#endif

// 解码端来不及时最多积压几帧。再多就全部丢掉、让编码器重发关键帧：迟到的画面不如不要。
// 要装得下一次"等重传"攒下的帧：前面的帧卡了 100 ms（kMaxReorderWaitUs），补齐时后面 6–7 帧会一起交付，
// 解码比实时快得多，很快就消化掉。原来是 4，实测会被这种一拥而上冲爆，白要一次关键帧。
constexpr size_t kMaxQueuedPackets = 12;
constexpr int kMaxConsecutiveDecodeFailures = 3;
// 要了关键帧之后隔多久再要一次（万一请求或者关键帧自己丢了）。
constexpr int64_t kKeyframeRetryUs = 500000;
constexpr int64_t kReportIntervalUs = 100000;
// 求救之后、画面接上之前，report 发得勤一点：求救是搭在 report 里的，丢一个就要等下一个。
constexpr int64_t kUrgentReportIntervalUs = 20000;
// 这么久没收到被控端的任何包，就当连不上 / 断了。
constexpr int64_t kHostTimeoutUs = 5000000;
// 已认证状态下若持续这么久完全没收到被控端任何媒体心跳或视频包（例如对端被强杀重启、来不及发 CONNECTION_CLOSE），
// 主动重建 QUIC 控制连接尝试重连；总超时仍严格受 kHostTimeoutUs 限制。
constexpr int64_t kSilentHostReconnectUs = 1500000;
// 断线重连间隔。
constexpr int64_t kReconnectBackoffUs = 200000;
// 一帧缺了包，后面到齐了的帧最多等它这么久（等重传）。再久就放弃它：
// 等的这段时间画面是停住的，等太久不如跳过去。
constexpr int64_t kMaxReorderWaitUs = 100000;
// 发现缺包之后先等这么久再催重传：只是乱序的话，包自己就到了。
// 这是起点；看到乱序的包晚到得多，就跟着加长（到 kMaxNackGraceUs 为止），网络好了再慢慢降回来。
constexpr int64_t kNackGraceUs = 3000;
constexpr int64_t kMaxNackGraceUs = 20000;
// 恢复帧从要到拿到，除了一个往返之外还要多久：等被控端的下一次采集（60 fps 下最多 17 ms）、编码（约 10 ms），
// 再留一点余量。用来算"最晚什么时候求救，恢复帧还赶得上"（见下面求救那一段）。
constexpr int64_t kRecoveryLeadUs = 35000;
// 要了恢复帧之后隔多久再要一次：一个往返再加这么多，不超过上限。
constexpr int64_t kRecoveryRetryUs = 100000;
constexpr int64_t kMaxRecoveryRetryUs = 500000;
// 恢复帧连要几次画面都没接上，就改要关键帧。
constexpr int kMaxRecoveryAttempts = 3;
// 帧信息里的参考帧窗口最大认到多少（H.264 / HEVC 的解码缓冲最多 16 帧）。
constexpr uint8_t kMaxReferenceWindow = 16;
// 控制端连续拖拽窗口期间向被控端发送视口大小控制帧的最小合并间隔（40 ms），单次点击最大化/全屏则零延迟发出。
constexpr int64_t kMinViewSizeTxIntervalUs = 40000;
static_assert(net::kAeadOverhead == net::kMediaCipherOverhead, "kAeadOverhead must match MediaEncryptor overhead");

uint64_t now_ns()
{
    return static_cast<uint64_t>(std::max<int64_t>(clock_now_us(), 1)) * 1000ull;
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

struct RemoteConnectParams {
    bool use_wan = false;
    net::Endpoint peer{};
    std::string server_address;
    std::string server_key;
    bool force_relay = false;
    bool disable_abr = false;
    std::string access_code;
    std::string expected_device_id;
    std::string expected_cert_fingerprint;
    pf_codec preferred_codec = static_cast<pf_codec>(0);
    pf_chroma preferred_chroma = PF_CHROMA_420;
    uint32_t preferred_bitrate_kbps = 0;
    uint32_t initial_view_width = 0;
    uint32_t initial_view_height = 0;
    bool enable_clipboard = true;
    bool attach_system_clipboard = true;
    bool disable_audio = false;
};

struct Packet {
    std::vector<uint8_t> data; // 帧信息 + 码流
    bool keyframe = false;
    uint32_t index = 0;
    pf_codec codec = PF_CODEC_HEVC;
    bool chroma_444 = false;
    uint32_t reference_window = 1;
    pf_frame_timing timing{};
};

struct PacketInfo {
    uint32_t index = 0;
    uint32_t bytes = 0;
    bool keyframe = false;
    pf_frame_timing timing{};
};

class RemoteSession final : public Session {
public:
#if defined(PF_HAS_AGENT_SESSION)
    pf_result agent_send(uint32_t kind, const uint8_t *data, size_t size) override
    {
        if (kind < agent::msg_ws_json || kind > agent::msg_host_status || size > agent::max_payload_bytes) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        std::vector<uint8_t> payload(data, data + size);
        return agent_tx_.push(static_cast<uint8_t>(kind), std::move(payload)) ? PF_OK : PF_ERR_OUT_OF_MEMORY;
    }

    pf_result agent_recv(uint32_t &out_kind, uint8_t *out_buf, size_t capacity, size_t &out_size) override
    {
        agent::TunnelMessage msg;
        if (!agent_rx_.pop(msg)) {
            out_kind = 0;
            out_size = 0;
            return PF_NO_FRAME;
        }
        out_kind = msg.kind;
        out_size = msg.payload.size();
        if (msg.payload.size() > capacity) {
            agent::secure_wipe(msg.payload);
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (!msg.payload.empty()) {
            std::memcpy(out_buf, msg.payload.data(), msg.payload.size());
        }
        agent::secure_wipe(msg.payload);
        return PF_OK;
    }
#endif
    ~RemoteSession() override
    {
#if defined(_WIN32)
        if (remote_pull_coord_) {
            remote_pull_coord_->shutdown();
        }
        clipboard_monitor_.stop();
#endif
        stop_.store(true);
        if (receive_thread_.joinable()) {
            receive_thread_.join();
        }
        reset_unlock_state();
#if defined(__ANDROID__)
        {
            const std::lock_guard<std::mutex> lock(render_mutex_);
            decoder_.reset();
            retired_decoder_.reset();
            if (native_window_ != nullptr) {
                ANativeWindow_release(native_window_);
                native_window_ = nullptr;
            }
        }
#endif
    }

    pf_result init(void *platform_handle, RemoteConnectParams &&params, std::string &error)
    {
        params_ = std::move(params);
        peer_ = params_.peer;
        peer_text_ = params_.use_wan ? ("device:" + params_.expected_device_id) : net::to_string(params_.peer);

        if (params_.preferred_codec != 0 && params_.preferred_codec != PF_CODEC_H264
            && params_.preferred_codec != PF_CODEC_HEVC && params_.preferred_codec != PF_CODEC_AV1) {
            error = "unknown codec";
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (params_.preferred_chroma != PF_CHROMA_420 && params_.preferred_chroma != PF_CHROMA_444
            && params_.preferred_chroma != PF_CHROMA_444_STRICT) {
            error = "unknown chroma mode";
            return PF_ERR_INVALID_ARGUMENT;
        }
        if ((params_.initial_view_width == 0) != (params_.initial_view_height == 0)) {
            error = "view_width and view_height must both be non-zero or both be zero";
            return PF_ERR_INVALID_ARGUMENT;
        }
        current_view_width_ = params_.initial_view_width;
        current_view_height_ = params_.initial_view_height;
        current_bitrate_kbps_ = params_.preferred_bitrate_kbps;
        current_disable_abr_ = params_.disable_abr;
        abr_disabled_.store(params_.disable_abr, std::memory_order_relaxed);

        strict_444_requested_ = (params_.preferred_chroma == PF_CHROMA_444_STRICT);
#if defined(_WIN32)
        device_ = static_cast<ID3D11Device *>(platform_handle);
        ComPtr<ID3D11DeviceContext> context;
        device_->GetImmediateContext(&context);
        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(context.As(&multithread))) {
            multithread->SetMultithreadProtected(TRUE);
        }

        // 先探测本机 GPU 的硬件解码能力，绝不退回软解；
        // 纯 4:2:0 偏好时跳过 NVDEC CUDA / oneVPL 4:4:4 探测，避免拉入 nvcuda64.dll / libmfx-gen.dll。
        const bool probe_444 = (params_.preferred_chroma != PF_CHROMA_420);
        client_codec_mask_ = probe_hw_decoder_codecs(device_, probe_444);
#elif defined(__ANDROID__)
        if (platform_handle != nullptr) {
            native_window_ = static_cast<ANativeWindow *>(platform_handle);
            ANativeWindow_acquire(native_window_);
        }
        // Android SoC 仅按真实硬件 MediaCodec 能力上报 4:2:0 位掩码，严禁软解。
        client_codec_mask_ = android::probe_mediacodec_hw_codecs();
#else
        (void)platform_handle;
        error = "this platform is not implemented yet";
        return PF_ERR_UNSUPPORTED;
#endif
        if (client_codec_mask_ == 0) {
            error = "no hardware video decoder available on this GPU (refusing software decode)";
            return PF_ERR_UNSUPPORTED;
        }
        if (params_.preferred_codec != 0
            && (client_codec_mask_
                & (net::codec_to_bit(params_.preferred_codec) | net::codec_to_bit_444(params_.preferred_codec)))
                == 0) {
            error = std::string("requested codec ") + net::codec_name(params_.preferred_codec)
                + " is not supported by hardware decoder on this GPU (available: "
                + net::codec_mask_to_string(client_codec_mask_) + ")";
            return PF_ERR_UNSUPPORTED;
        }
        if (params_.preferred_chroma == PF_CHROMA_444_STRICT) {
            const uint32_t req_444 = params_.preferred_codec != 0
                ? net::codec_to_bit_444(params_.preferred_codec)
                : net::kCodecMask444;
            if ((client_codec_mask_ & req_444) == 0) {
                error = "strict hardware 4:4:4 decoding requested, but not supported on this GPU (available: "
                    + net::codec_mask_to_string(client_codec_mask_) + ")";
                return PF_ERR_UNSUPPORTED;
            }
        }
        log(PF_LOG_INFO, "session: hardware decode capabilities: %s (requested: %s, chroma: %s)",
            net::codec_mask_to_string(client_codec_mask_).c_str(),
            params_.preferred_codec != 0 ? net::codec_name(params_.preferred_codec) : "auto",
            net::chroma_name(params_.preferred_chroma));

        // 音频接收器（OpusDecoder + 抖动缓冲）仅在未禁用音频时按需初始化，--no-audio 时零分配。
        if (!params_.disable_audio) {
            auto rx = std::make_unique<net::AudioReceiver>();
            if (!rx->init(error)) {
                return PF_ERR_INTERNAL;
            }
            audio_rx_ = std::move(rx);
        }

        // 往回环地址发就绑在回环地址上，别的情况让系统按路由挑网卡。
        const bool bind_loopback = !params_.use_wan && peer_.is_loopback();
        if (!socket_.open(bind_loopback ? "127.0.0.1" : "0.0.0.0", 0, error)) {
            return PF_ERR_DEVICE;
        }
        // 控制端下行收视频需要 4 MiB RX 缓冲，上行仅键鼠/报告/QUIC，256 KiB TX 缓冲即可。
        socket_.set_buffer_sizes(4 << 20, 256 << 10);
        if (params_.use_wan) {
            if (!wan_.init(params_.server_address, params_.server_key, params_.expected_device_id, socket_.port(),
                           params_.force_relay, error)) {
                return PF_ERR_INVALID_ARGUMENT;
            }
        }
#if defined(_WIN32)
        remote_pull_coord_ = std::make_shared<RemotePullCoordinator>(
            [this](const net::FilePullRequestMsg &req) { return queue_file_pull_request(req); });
        if (params_.enable_clipboard && params_.attach_system_clipboard) {
            std::string clip_err;
            if (!clipboard_monitor_.start_extended(
                    [this](const std::string &utf8) { queue_clipboard_send(utf8); },
                    [this](std::vector<uint8_t> png) { queue_clipboard_png_send(std::move(png)); },
                    [this](const std::vector<std::wstring> &paths) { queue_clipboard_files_send(paths); },
                    false, clip_err)) {
                log(PF_LOG_WARNING, "session: clipboard monitor unavailable (%s); continuing without local sync",
                    clip_err.c_str());
            }
        }
#endif
        log(PF_LOG_INFO, "session: connecting to %s over %s", peer_text_.c_str(),
            params_.use_wan ? "signaling + P2P/4B-relay + QUIC/UDP" : "QUIC control + UDP media");
        receive_thread_ = std::thread([this] { receive_main(); });
        return PF_OK;
    }

    pf_result acquire_frame(uint32_t timeout_ms, pf_frame &frame) override
    {
        Packet packet;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return !queue_.empty() || failed_; });
            if (queue_.empty()) {
                if (failed_) {
                    last_error_ = error_;
                    return fail_result_;
                }
                return PF_NO_FRAME;
            }
            packet = std::move(queue_.front());
            queue_.pop_front();
        }

#if defined(__ANDROID__)
        const std::lock_guard<std::mutex> render_lock(render_mutex_);
        // Surface 销毁（切后台看验证码/旋转屏幕）期间暂停解码与送显，但保持 QUIC 会话存活不断连。
        if (native_window_ == nullptr) {
            waiting_for_keyframe_ = true;
            return PF_NO_FRAME;
        }
#endif

        // 解码出过错之后，在下一个关键帧之前的帧都没法解，直接跳过。
        if (waiting_for_keyframe_) {
            if (!packet.keyframe) {
                return PF_NO_FRAME;
            }
            waiting_for_keyframe_ = false;
        }

        // 用什么 codec / 色度、参考帧窗口多大由控制面协商并在每帧里带着。第一帧来了才建解码器；
        // 窗口变大了（被控端重建了编码器）或切屏导致分辨率变化时，帧池可能不够用，也要重建；只能在关键帧上换。
        const bool need_recreate = packet.keyframe && decoder_recreate_needed_.exchange(false);
        if (!decoder_ || packet.codec != decoder_codec_ || packet.chroma_444 != decoder_chroma_444_ || need_recreate
            || (packet.keyframe && packet.reference_window > decoder_->reference_window())) {
            if (!packet.keyframe) {
                ask_for_keyframe();
                return PF_NO_FRAME;
            }
            pending_.clear();
            // 旧解码器先留着：调用方手里的上一帧是它的纹理，要到下一帧交出去之后才能放。
            // （已经留着一个的话，说明那之后还没交出过新帧，现在这个的纹理没人拿着，直接换掉。）
            if (decoder_ && !retired_decoder_) {
                retired_decoder_ = std::move(decoder_);
            }
            bool unsupported = false;
            std::string error;
#if defined(_WIN32)
            decoder_ = create_hw_decoder(device_, packet.codec, packet.chroma_444, packet.reference_window,
                                         unsupported, error);
#elif defined(__ANDROID__)
            retired_decoder_.reset();
            decoder_ = android::create_mediacodec_decoder(native_window_, packet.codec, packet.chroma_444,
                                                          packet.reference_window, unsupported, error);
#endif
            if (!decoder_) {
                last_error_ = error;
                return unsupported ? PF_ERR_UNSUPPORTED : PF_ERR_DEVICE;
            }
            decoder_codec_ = packet.codec;
            decoder_chroma_444_ = packet.chroma_444;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                negotiated_codec_ = packet.codec;
                negotiated_chroma_444_ = packet.chroma_444;
            }
        }

        const uint8_t *bitstream = packet.data.data() + net::kVideoFrameMetaSize;
        const size_t bitstream_size = packet.data.size() - net::kVideoFrameMetaSize;
        pending_.push_back({packet.index, static_cast<uint32_t>(bitstream_size), packet.keyframe, packet.timing});

        DecodedFrame decoded;
        bool got_frame = false;
        std::string error;
        if (!decoder_->decode(bitstream, bitstream_size, static_cast<int64_t>(packet.index), decoded, got_frame,
                              error)) {
            pending_.clear();
            ask_for_keyframe();
            last_error_ = error;
            if (++decode_failures_ >= kMaxConsecutiveDecodeFailures) {
                return PF_ERR_DEVICE;
            }
            log(PF_LOG_WARNING, "decode failed (%s); requesting a keyframe", error.c_str());
            return PF_NO_FRAME;
        }
        if (!got_frame) {
            return PF_NO_FRAME;
        }
        decode_failures_ = 0;
        retired_decoder_.reset(); // 调用方这就拿到新的一帧了，上一个解码器的纹理不会再用
        const int64_t decoded_us = clock_now_us();

        // 找回这一帧进解码器时留下的记录。
        PacketInfo info{};
        while (!pending_.empty()) {
            info = pending_.front();
            pending_.pop_front();
            if (static_cast<int64_t>(info.index) == decoded.tag) {
                break;
            }
        }

        frame = {};
        frame.format = decoded.format;
        frame.texture = decoded.texture;
        frame.array_index = decoded.array_index;
        frame.width = decoded.width;
        frame.height = decoded.height;
        frame.index = static_cast<uint64_t>(decoded.tag);
        frame.encoded_bytes = info.bytes;
        frame.keyframe = info.keyframe ? 1u : 0u;
        frame.timing = info.timing;
        frame.timing.decoded_us = decoded_us;
        return PF_OK;
    }

    pf_result read_audio(float *out_pcm, uint32_t max_frames, uint32_t &out_frames) override
    {
        const std::lock_guard<std::mutex> lock(audio_mutex_);
        if (!audio_rx_) {
            out_frames = 0;
            return PF_OK;
        }
        out_frames = audio_rx_->read_pcm(out_pcm, max_frames);
        const net::AudioReceiverStats s = audio_rx_->stats();
        audio_frames_decoded_.store(audio_decoded_base_ + s.frames_decoded);
        audio_frames_plc_.store(audio_plc_base_ + s.frames_plc);
        audio_frames_recovered_.store(audio_recovered_base_ + s.frames_recovered);
        return PF_OK;
    }

    pf_result send_input(const pf_input_event &event) override
    {
        uint8_t packet[net::kMaxInputPacketSize];
        size_t packet_size = 0;
        {
            const std::lock_guard<std::mutex> lock(input_mutex_);
            if (!input_sender_.active()) {
                return PF_OK;
            }
            packet_size = input_sender_.enqueue(event, clock_now_us(), packet);
        }
        if (packet_size == 0) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        input_events_sent_.fetch_add(1);
        if (send_encrypted_media(packet, packet_size)) {
            input_packets_sent_.fetch_add(1);
        }
        return PF_OK;
    }

    pf_result poll_cursor(uint64_t last_serial, pf_cursor_shape &out_cursor, uint8_t *out_rgba,
                          size_t out_rgba_cap) override
    {
        const std::lock_guard<std::mutex> lock(cursor_mutex_);
        if (cursor_serial_ == 0 || cursor_serial_ == last_serial) {
            return PF_NO_FRAME;
        }
        out_cursor = {};
        out_cursor.serial = cursor_serial_;
        out_cursor.shape_hash = latest_cursor_.shape_hash;
        out_cursor.visible = latest_cursor_.visible ? 1u : 0u;
        out_cursor.has_shape = latest_cursor_.has_shape ? 1u : 0u;
        out_cursor.width = latest_cursor_.width;
        out_cursor.height = latest_cursor_.height;
        out_cursor.hotspot_x = latest_cursor_.hotspot_x;
        out_cursor.hotspot_y = latest_cursor_.hotspot_y;
        out_cursor.relative_mode = latest_cursor_.relative_mode ? 1u : 0u;
        if (latest_cursor_.has_shape && !latest_cursor_.rgba.empty()) {
            const size_t need = latest_cursor_.rgba.size();
            if (out_rgba == nullptr || out_rgba_cap < need) {
                return PF_ERR_OUT_OF_MEMORY;
            }
            std::memcpy(out_rgba, latest_cursor_.rgba.data(), need);
        }
        return PF_OK;
    }

    pf_result get_displays(pf_display_info *out_displays, uint32_t max_displays, uint32_t &out_count,
                           uint32_t &out_active_index) const override
    {
        const std::lock_guard<std::mutex> lock(display_mutex_);
        out_count = static_cast<uint32_t>(displays_.size());
        out_active_index = active_display_index_;
        if (out_displays != nullptr && max_displays > 0 && !displays_.empty()) {
            const uint32_t copy_n = std::min(max_displays, out_count);
            std::memcpy(out_displays, displays_.data(), static_cast<size_t>(copy_n) * sizeof(pf_display_info));
        }
        return PF_OK;
    }

    pf_result select_display(uint32_t display_index) override
    {
        {
            const std::lock_guard<std::mutex> lock(display_mutex_);
            if (!displays_.empty() && display_index >= displays_.size()) {
                return PF_ERR_INVALID_ARGUMENT;
            }
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            pending_select_display_ = display_index;
        }
        return PF_OK;
    }

    pf_result select_format(pf_codec codec, bool chroma_444) override
    {
        if (codec != PF_CODEC_H264 && codec != PF_CODEC_HEVC && codec != PF_CODEC_AV1) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        const uint32_t bit = chroma_444 ? net::codec_to_bit_444(codec) : net::codec_to_bit(codec);
        const uint32_t common = compute_common_format_mask();
        if (bit == 0 || (common & bit) == 0) {
            return PF_ERR_UNSUPPORTED;
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            pending_select_format_ = net::SelectFormatMsg{codec, chroma_444};
        }
        return PF_OK;
    }

    pf_result set_view_size(uint32_t width, uint32_t height) override
    {
        if ((width == 0) != (height == 0)) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            if (current_view_width_ == width && current_view_height_ == height && !pending_view_size_.has_value()) {
                return PF_OK;
            }
            current_view_width_ = width;
            current_view_height_ = height;
            pending_view_size_ = net::SetViewSizeMsg{width, height};
        }
        return PF_OK;
    }

    pf_result set_bitrate(uint32_t bitrate_kbps, bool disable_abr) override
    {
        if (bitrate_kbps != 0 && (bitrate_kbps < PF_MIN_BITRATE_KBPS || bitrate_kbps > PF_MAX_BITRATE_KBPS)) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            current_bitrate_kbps_ = bitrate_kbps;
            current_disable_abr_ = disable_abr;
            pending_set_bitrate_ = net::SetBitrateMsg{bitrate_kbps, disable_abr};
        }
        abr_disabled_.store(disable_abr, std::memory_order_relaxed);
        return PF_OK;
    }

    pf_result get_display_modes(pf_display_mode *out_modes, uint32_t max_modes, uint32_t &out_count,
                                uint32_t &out_modified, uint32_t &out_orig_width,
                                uint32_t &out_orig_height) const override
    {
        const std::lock_guard<std::mutex> lock(display_mutex_);
        out_count = static_cast<uint32_t>(display_modes_.size());
        out_modified = display_mode_modified_ ? 1u : 0u;
        out_orig_width = display_orig_width_;
        out_orig_height = display_orig_height_;
        if (out_modes != nullptr && max_modes > 0 && out_count > 0) {
            const uint32_t copy_n = std::min(max_modes, out_count);
            std::memcpy(out_modes, display_modes_.data(), static_cast<size_t>(copy_n) * sizeof(pf_display_mode));
        }
        return PF_OK;
    }

    pf_result set_display_mode(uint32_t width, uint32_t height, uint32_t refresh_hz) override
    {
        if ((width == 0) != (height == 0)) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            pending_set_display_mode_ = net::SetDisplayModeMsg{width, height, refresh_hz};
        }
        return PF_OK;
    }

    pf_result unlock_remote(pf_unlock_kind kind, const char *secret_utf8, size_t byte_len, bool send_sas) override
    {
        if ((kind != PF_UNLOCK_PASSWORD && kind != PF_UNLOCK_PIN) || byte_len > PF_MAX_UNLOCK_SECRET_BYTES
            || (byte_len == 0 && !send_sas)) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (!connected_.load(std::memory_order_acquire)) {
            return PF_ERR_CONNECTION;
        }
        net::UnlockRequestMsg req{};
        req.kind = kind;
        req.send_sas = send_sas;
        if (byte_len > 0 && secret_utf8 != nullptr) {
            req.secret_utf8.assign(secret_utf8, byte_len);
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            if (++next_unlock_req_id_ == 0) {
                next_unlock_req_id_ = 1;
            }
            req.request_id = next_unlock_req_id_;
            active_unlock_req_id_.store(req.request_id, std::memory_order_release);
            if (pending_unlock_req_.has_value() && !pending_unlock_req_->secret_utf8.empty()) {
                volatile char *p = pending_unlock_req_->secret_utf8.data();
                for (size_t i = 0; i < pending_unlock_req_->secret_utf8.size(); ++i) {
                    p[i] = 0;
                }
            }
            pending_unlock_req_ = std::move(req);
        }
        return PF_OK;
    }

    pf_result send_clipboard_text(const char *utf8_text, size_t byte_len) override
    {
        if (!params_.enable_clipboard) {
            return PF_ERR_UNSUPPORTED;
        }
        if (utf8_text == nullptr && byte_len != 0) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (byte_len > PF_MAX_CLIPBOARD_BYTES) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        std::string text;
        if (byte_len > 0) {
            text.assign(utf8_text, byte_len);
        }
        queue_clipboard_send(std::move(text));
        return PF_OK;
    }

    pf_result set_native_window(void *native_window) override
    {
#if defined(__ANDROID__)
        auto *next_win = static_cast<ANativeWindow *>(native_window);
        bool need_keyframe = false;
        {
            const std::lock_guard<std::mutex> render_lock(render_mutex_);
            if (next_win == native_window_) {
                return PF_OK;
            }
            if (next_win == nullptr) {
                // Surface 即将销毁：同步销毁解码器并释放窗口引用，杜绝悬空 BufferQueue，保持 QUIC 不断连。
                decoder_.reset();
                retired_decoder_.reset();
                pending_.clear();
                waiting_for_keyframe_ = true;
                decoder_recreate_needed_.store(true);
                if (native_window_ != nullptr) {
                    ANativeWindow_release(native_window_);
                    native_window_ = nullptr;
                }
                {
                    const std::lock_guard<std::mutex> q_lock(mutex_);
                    queue_.clear();
                }
                return PF_OK;
            }

            ANativeWindow_acquire(next_win);
            ANativeWindow *old_win = native_window_;
            native_window_ = next_win;
            if (decoder_) {
                std::string rebind_err;
                if (!decoder_->set_native_window(next_win, rebind_err)) {
                    log(PF_LOG_WARNING, "session: setOutputSurface failed (%s); recreating decoder on keyframe",
                        rebind_err.c_str());
                    decoder_.reset();
                    retired_decoder_.reset();
                    pending_.clear();
                    waiting_for_keyframe_ = true;
                    decoder_recreate_needed_.store(true);
                    need_keyframe = true;
                }
            } else {
                waiting_for_keyframe_ = true;
                decoder_recreate_needed_.store(true);
                need_keyframe = true;
            }
            if (old_win != nullptr) {
                ANativeWindow_release(old_win);
            }
        }
        if (need_keyframe) {
            ask_for_keyframe();
        }
        return PF_OK;
#else
        (void)native_window;
        return PF_ERR_UNSUPPORTED;
#endif
    }

    pf_result poll_clipboard_text(uint64_t last_serial, uint64_t &out_serial, char *out_utf8, size_t capacity,
                                  size_t &out_byte_len) override
    {
        const std::lock_guard<std::mutex> lock(clipboard_rx_mutex_);
        if (clipboard_rx_serial_ == 0 || clipboard_rx_serial_ <= last_serial) {
            out_serial = clipboard_rx_serial_;
            out_byte_len = 0;
            return PF_NO_FRAME;
        }
        out_serial = clipboard_rx_serial_;
        out_byte_len = clipboard_rx_text_.size();
        if (out_utf8 == nullptr || capacity <= out_byte_len) {
            return PF_ERR_OUT_OF_MEMORY;
        }
        if (out_byte_len > 0) {
            std::memcpy(out_utf8, clipboard_rx_text_.data(), out_byte_len);
        }
        out_utf8[out_byte_len] = '\0';
        return PF_OK;
    }

    pf_result set_privacy_screen(bool enabled) override
    {
        if (!connected_.load(std::memory_order_acquire)) {
            return PF_ERR_CONNECTION;
        }
        if (!privacy_screen_supported_.load(std::memory_order_acquire)) {
            return PF_ERR_UNSUPPORTED;
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            pending_set_privacy_ = net::SetPrivacyScreenMsg{enabled};
        }
        return PF_OK;
    }

    pf_result send_dropped_paths(const std::vector<std::string> &utf8_paths) override
    {
#if defined(_WIN32)
        if (utf8_paths.empty()) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        if (!connected_.load(std::memory_order_acquire)) {
            return PF_ERR_CONNECTION;
        }
        std::vector<LocalResolvedFileEntry> entries;
        uint64_t total_bytes = 0;
        if (!build_transfer_entries_from_utf8_paths(utf8_paths, entries, total_bytes) || entries.empty()) {
            return PF_ERR_NOT_FOUND;
        }

        uint64_t batch_id = 0;
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            if (pending_bulk_streams_.size() + entries.size() > kMaxQueuedBulkStreams) {
                return PF_ERR_BUSY;
            }
            batch_id = ++next_drop_batch_id_;
        }
        {
            const std::lock_guard<std::mutex> xlock(xfer_mutex_);
            if (!xfer_active_) {
                xfer_active_ = true;
                xfer_files_done_ = 0;
                xfer_files_total_ = static_cast<uint32_t>(entries.size());
                xfer_bytes_sent_ = 0;
                xfer_bytes_total_ = total_bytes;
            } else {
                xfer_files_total_ += static_cast<uint32_t>(entries.size());
                xfer_bytes_total_ += total_bytes;
            }
            sync_xfer_atomics_locked();
        }

        std::vector<net::BulkChunkPullFn> batch_pulls;
        batch_pulls.reserve(entries.size());
        const auto batch_count = static_cast<uint32_t>(entries.size());
        for (uint32_t i = 0; i < batch_count; ++i) {
            const auto &ent = entries[i];
            net::BulkStreamHeader hdr{};
            hdr.kind = net::BulkStreamKind::dropped_file;
            hdr.batch_id = batch_id;
            hdr.file_index = i;
            hdr.batch_total_files = batch_count;
            hdr.total_batch_bytes = total_bytes;
            hdr.payload_bytes = ent.meta.is_dir ? 0ull : ent.meta.size_bytes;
            hdr.mtime_unix_sec = ent.meta.mtime_unix_sec;
            hdr.is_dir = ent.meta.is_dir;
            hdr.rel_path_utf8 = ent.meta.rel_path_utf8;

            auto inner = make_bulk_file_reader_pull_fn(
                net::encode_bulk_dropped_file_header(hdr), ent.local_full_path, ent.meta.is_dir, hdr.payload_bytes,
                [this](uint64_t delta) { on_drop_bytes_sent(delta); });
            auto settled = std::make_shared<bool>(false);
            batch_pulls.emplace_back([this, fn = std::move(inner), settled](std::vector<uint8_t> &chunk,
                                                                            bool &eof) mutable -> bool {
                const bool ok = fn(chunk, eof);
                if ((!ok || eof) && !*settled) {
                    *settled = true;
                    on_drop_entry_finished();
                }
                return ok;
            });
        }
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            for (auto &fn : batch_pulls) {
                pending_bulk_streams_.push_back(std::move(fn));
            }
        }
        return PF_OK;
#else
        (void)utf8_paths;
        return PF_ERR_UNSUPPORTED;
#endif
    }

    void stats(pf_session_stats &out) const override
    {
        out.connected = connected_.load() ? 1u : 0u;
        out.rtt_us = rtt_us_.load();
        out.frames_received = frames_received_.load();
        out.frames_lost = frames_lost_.load();
        out.datagrams_invalid = datagrams_invalid_.load();
        out.queue_overflows = queue_overflows_.load();
        out.keyframe_requests = keyframe_requests_.load();
        out.retransmit_requests = nacks_sent_.load();
        out.packets_recovered = packets_recovered_.load();
        out.loss_permille = loss_permille_.load();
        out.recovery_requests = recovery_requests_.load();
        out.input_events_sent = input_events_sent_.load();
        out.input_events_acked = input_events_acked_.load();
        out.input_packets_sent = input_packets_sent_.load();
        out.audio_packets_received = audio_packets_received_.load();
        out.audio_frames_decoded = audio_frames_decoded_.load();
        out.audio_frames_plc = audio_frames_plc_.load();
        out.audio_frames_recovered = audio_frames_recovered_.load();
        out.cursor_updates_received = cursor_updates_received_.load();
        out.clipboard_sent = clipboard_sent_.load();
        out.clipboard_received = clipboard_received_.load();
        out.active_display_index = active_display_index_atomic_.load();
        out.display_count = display_count_atomic_.load();
        out.connection_mode = connection_mode_.load(std::memory_order_relaxed);
        out.target_bitrate_kbps = target_bitrate_kbps_.load(std::memory_order_relaxed);
        out.nack_disabled = nack_disabled_.load(std::memory_order_relaxed) ? 1u : 0u;
        out.common_format_mask = compute_common_format_mask();
        out.rx_bitrate_kbps = rx_bitrate_kbps_.load(std::memory_order_relaxed);
        out.abr_disabled = abr_disabled_.load(std::memory_order_relaxed) ? 1u : 0u;
        out.display_modes_serial = display_modes_serial_.load(std::memory_order_acquire);
        out.remote_locked = remote_locked_.load(std::memory_order_acquire) ? 1u : 0u;
        out.remote_can_unlock = remote_can_unlock_.load(std::memory_order_acquire) ? 1u : 0u;
        out.unlock_result_serial = unlock_result_serial_.load(std::memory_order_acquire);
        out.unlock_result_status = unlock_result_status_.load(std::memory_order_acquire);
        out.privacy_screen_supported = privacy_screen_supported_.load(std::memory_order_acquire) ? 1u : 0u;
        out.privacy_screen_enabled = privacy_screen_enabled_.load(std::memory_order_acquire) ? 1u : 0u;
        out.transfer_active = transfer_active_.load(std::memory_order_acquire) ? 1u : 0u;
        out.transfer_progress_permille = transfer_progress_permille_.load(std::memory_order_acquire);
        out.transfer_files_done = transfer_files_done_.load(std::memory_order_acquire);
        out.transfer_files_total = transfer_files_total_.load(std::memory_order_acquire);
        out.transfer_completed_serial = transfer_completed_serial_.load(std::memory_order_acquire);

        {
            const std::lock_guard<std::mutex> lock(input_state_mutex_);
            out.remote_input_blocked = remote_input_blocked_ ? 1u : 0u;
            out.remote_input_block_reason = remote_input_block_reason_;
            if (remote_input_blocked_ && remote_input_block_until_us_ > 0) {
                const int64_t rem_us = remote_input_block_until_us_ - clock_now_us();
                out.remote_input_block_remaining_ms =
                    rem_us > 0 ? static_cast<uint32_t>((rem_us + 999) / 1000) : 0u;
            } else {
                out.remote_input_block_remaining_ms = 0;
            }
        }

        const std::lock_guard<std::mutex> lock(mutex_);
        out.negotiated_codec = negotiated_codec_;
        out.negotiated_chroma_444 = negotiated_chroma_444_ ? 1u : 0u;
        copy_cstr(out.peer_device_id, sizeof(out.peer_device_id), peer_device_id_);
        copy_cstr(out.peer_cert_fingerprint, sizeof(out.peer_cert_fingerprint), peer_cert_fingerprint_);
        copy_cstr(out.peer_host_name, sizeof(out.peer_host_name), peer_host_name_);
        copy_cstr(out.peer_platform, sizeof(out.peer_platform), peer_platform_);
    }

    const std::string &last_error() const override { return last_error_; }

private:
    // 调用方线程：解不了，后面的帧在下一个关键帧之前都不要了。
    void ask_for_keyframe()
    {
        waiting_for_keyframe_ = true;
        decoder_needs_keyframe_.store(true);
    }

    void fail(pf_result code, const std::string &error)
    {
        log(PF_LOG_ERROR, "session: %s", error.c_str());
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            fail_result_ = code;
            error_ = error;
            failed_ = true;
        }
        wake_.notify_all();
    }

    bool send_to_peer_raw(const net::Endpoint &to, const uint8_t *data, size_t size)
    {
        if (params_.use_wan) {
            const auto route = wan_.route().snapshot();
            return route.matches(to) && route.send(socket_, data, size);
        }
        return socket_.send_to(to, data, size);
    }

    // 线程安全：用当前会话的 client->host 媒体密钥做 AES-256-GCM 加密并通过 UDP 发出。
    bool send_encrypted_media(const uint8_t *plain, size_t size)
    {
        uint8_t cipher[net::kMaxDatagram];
        size_t cipher_size = 0;
        net::PeerRoute route;
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            if (!media_tx_.active()) {
                return false;
            }
            if (!media_tx_.encrypt(plain, size, cipher, sizeof(cipher), cipher_size)) {
                return false;
            }
            // Capture the route before a reconnect can replace the session's
            // media state. Do not hold the encryption mutex during socket I/O.
            if (params_.use_wan) route = wan_.route().snapshot();
        }
        if (params_.use_wan) return route.send(socket_, cipher, cipher_size);
        return socket_.send_to(peer_, cipher, cipher_size);
    }

    void reset_unlock_state()
    {
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            if (pending_unlock_req_.has_value()) {
                if (!pending_unlock_req_->secret_utf8.empty()) {
                    volatile char *p = pending_unlock_req_->secret_utf8.data();
                    for (size_t i = 0; i < pending_unlock_req_->secret_utf8.size(); ++i) {
                        p[i] = 0;
                    }
                }
                pending_unlock_req_.reset();
            }
        }
        active_unlock_req_id_.store(0, std::memory_order_release);
        remote_locked_.store(false, std::memory_order_release);
        remote_can_unlock_.store(false, std::memory_order_release);
        privacy_screen_supported_.store(false, std::memory_order_release);
        privacy_screen_enabled_.store(false, std::memory_order_release);
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            pending_set_privacy_.reset();
#if defined(_WIN32)
            pending_file_manifest_tx_.reset();
            pending_pull_requests_tx_.clear();
            pending_bulk_streams_.clear();
#endif
        }
#if defined(_WIN32)
        {
            const std::lock_guard<std::mutex> xlock(xfer_mutex_);
            xfer_active_ = false;
            xfer_files_done_ = 0;
            xfer_files_total_ = 0;
            xfer_bytes_sent_ = 0;
            xfer_bytes_total_ = 0;
            sync_xfer_atomics_locked();
        }
        if (remote_pull_coord_) {
            remote_pull_coord_->shutdown();
            remote_pull_coord_ = std::make_shared<RemotePullCoordinator>(
                [this](const net::FilePullRequestMsg &req) { return queue_file_pull_request(req); });
        }
        local_file_manifests_.clear();
        inbound_bulk_demux_.clear();
        rx_png_streams_.clear();
#endif
    }

    // 接收线程：立刻擦除当前会话的双向媒体加密状态并暂停输入通道、重置音频缓冲与待发解锁请求/锁屏态。
    void clear_media_crypto()
    {
        media_rx_.clear();
        {
            const std::lock_guard<std::mutex> lock(media_tx_mutex_);
            media_tx_.clear();
        }
        {
            const std::lock_guard<std::mutex> lock(input_mutex_);
            input_sender_.reset(0);
        }
        reset_audio_receiver();
        reset_unlock_state();
    }

    void reset_audio_receiver()
    {
        const std::lock_guard<std::mutex> lock(audio_mutex_);
        if (!audio_rx_) {
            return;
        }
        const net::AudioReceiverStats s = audio_rx_->stats();
        audio_packets_base_ += s.packets_received;
        audio_decoded_base_ += s.frames_decoded;
        audio_plc_base_ += s.frames_plc;
        audio_recovered_base_ += s.frames_recovered;
        audio_rx_->reset();
    }

    void reset_remote_input_state()
    {
        const std::lock_guard<std::mutex> lock(input_state_mutex_);
        remote_input_blocked_ = false;
        remote_input_block_reason_ = PF_INPUT_BLOCK_NONE;
        remote_input_block_until_us_ = 0;
    }

    void on_cursor_shape(const net::CursorShapeMsg &msg)
    {
        net::NormalizedCursor decoded{};
        if (!cursor_rx_cache_.apply(msg, decoded)) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(cursor_mutex_);
            latest_cursor_ = std::move(decoded);
            ++cursor_serial_;
        }
        cursor_updates_received_.fetch_add(1);
    }

    void on_input_state(const net::InputStateMsg &msg)
    {
        const int64_t now = clock_now_us();
        const std::lock_guard<std::mutex> lock(input_state_mutex_);
        remote_input_blocked_ = msg.remote_blocked;
        switch (msg.reason) {
        case net::InputBlockReason::local_user_active:
            remote_input_block_reason_ = PF_INPUT_BLOCK_LOCAL_USER;
            break;
        case net::InputBlockReason::view_only:
            remote_input_block_reason_ = PF_INPUT_BLOCK_VIEW_ONLY;
            break;
        case net::InputBlockReason::uipi_elevated:
            remote_input_block_reason_ = PF_INPUT_BLOCK_ELEVATED;
            break;
        case net::InputBlockReason::desktop_inaccessible:
            remote_input_block_reason_ = PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE;
            break;
        case net::InputBlockReason::none:
        default:
            remote_input_block_reason_ = PF_INPUT_BLOCK_NONE;
            break;
        }
        remote_input_block_until_us_ = (msg.remote_blocked && msg.remaining_ms > 0)
            ? (now + static_cast<int64_t>(msg.remaining_ms) * 1000ll)
            : 0;
    }

    void queue_clipboard_send(std::string utf8)
    {
        if (!params_.enable_clipboard || utf8.size() > PF_MAX_CLIPBOARD_BYTES) {
            return;
        }
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        pending_clipboard_tx_ = std::move(utf8);
    }

    void on_clipboard(const net::ClipboardMsg &msg)
    {
        if (!params_.enable_clipboard || msg.format != net::ClipboardFormat::utf8_text
            || msg.text.size() > PF_MAX_CLIPBOARD_BYTES) {
            return;
        }
#if defined(_WIN32)
        if (clipboard_monitor_.running()) {
            clipboard_monitor_.set_remote_text(msg.text);
        }
#endif
        {
            const std::lock_guard<std::mutex> lock(clipboard_rx_mutex_);
            clipboard_rx_text_ = msg.text;
            ++clipboard_rx_serial_;
        }
        clipboard_received_.fetch_add(1);
    }

    void on_display_list(const net::DisplayListMsg &msg)
    {
        std::vector<pf_display_info> next;
        next.reserve(msg.displays.size());
        for (const net::DisplayItem &item : msg.displays) {
            pf_display_info info{};
            info.index = item.index;
            info.x = item.x;
            info.y = item.y;
            info.width = item.width;
            info.height = item.height;
            info.primary = item.primary ? 1u : 0u;
            copy_cstr(info.name, sizeof(info.name), item.name);
            next.push_back(info);
        }

        bool switched = false;
        {
            const std::lock_guard<std::mutex> lock(display_mutex_);
            switched = !displays_.empty() && active_display_index_ != msg.active_index;
            displays_ = std::move(next);
            active_display_index_ = msg.active_index;
        }
        active_display_index_atomic_.store(msg.active_index);
        display_count_atomic_.store(static_cast<uint32_t>(msg.displays.size()));
        if (switched) {
            decoder_recreate_needed_.store(true);
            log(PF_LOG_INFO, "session: host switched active display to %u/%zu", msg.active_index + 1u,
                msg.displays.size());
        }
    }

    uint32_t compute_common_format_mask() const
    {
        uint32_t common = host_codec_mask_.load(std::memory_order_acquire) & client_codec_mask_;
        if (strict_444_requested_) {
            common &= net::kCodecMask444;
        }
        return common & net::kCodecMaskAll;
    }

    void on_stream_capabilities(const net::StreamCapabilitiesMsg &msg)
    {
        host_codec_mask_.store(msg.host_codec_mask & net::kCodecMaskAll, std::memory_order_release);
        if (msg.active_codec != 0) {
            const std::lock_guard<std::mutex> lock(mutex_);
            negotiated_codec_ = msg.active_codec;
            negotiated_chroma_444_ = msg.active_chroma_444;
        }
    }

    void on_display_modes(const net::DisplayModesMsg &msg)
    {
        std::vector<pf_display_mode> next;
        next.reserve(msg.modes.size());
        for (const net::DisplayModeItem &item : msg.modes) {
            next.push_back(pf_display_mode{item.width, item.height, item.refresh_hz});
        }
        {
            const std::lock_guard<std::mutex> lock(display_mutex_);
            display_modes_ = std::move(next);
            display_mode_modified_ = msg.modified;
            display_orig_width_ = msg.original_width;
            display_orig_height_ = msg.original_height;
        }
        display_modes_serial_.fetch_add(1, std::memory_order_release);
    }

    void on_lock_state(const net::LockStateMsg &msg)
    {
        remote_locked_.store(msg.locked, std::memory_order_release);
        remote_can_unlock_.store(msg.can_unlock, std::memory_order_release);
    }

    void on_unlock_result(const net::UnlockResultMsg &msg)
    {
        const uint32_t expected_id = active_unlock_req_id_.load(std::memory_order_acquire);
        if (msg.request_id != 0 && expected_id != 0 && msg.request_id != expected_id) {
            return;
        }
        unlock_result_status_.store(static_cast<uint32_t>(msg.status), std::memory_order_release);
        unlock_result_serial_.fetch_add(1, std::memory_order_release);
    }

    void on_privacy_state(const net::PrivacyStateMsg &msg)
    {
        privacy_screen_supported_.store(msg.supported, std::memory_order_release);
        privacy_screen_enabled_.store(msg.supported && msg.enabled, std::memory_order_release);
    }

#if defined(_WIN32)
    void sync_xfer_atomics_locked()
    {
        transfer_active_.store(xfer_active_, std::memory_order_release);
        transfer_files_done_.store(xfer_files_done_, std::memory_order_release);
        transfer_files_total_.store(xfer_files_total_, std::memory_order_release);
        uint32_t pct = 0;
        if (xfer_bytes_total_ > 0) {
            pct = static_cast<uint32_t>(
                std::clamp<uint64_t>((xfer_bytes_sent_ * 1000ull) / xfer_bytes_total_, 0ull, 1000ull));
        } else if (xfer_files_total_ > 0) {
            pct = static_cast<uint32_t>(
                std::clamp<uint64_t>((static_cast<uint64_t>(xfer_files_done_) * 1000ull) / xfer_files_total_, 0ull,
                                     1000ull));
        }
        transfer_progress_permille_.store(pct, std::memory_order_release);
    }

    void on_drop_bytes_sent(uint64_t delta)
    {
        const std::lock_guard<std::mutex> xlock(xfer_mutex_);
        if (!xfer_active_) {
            return;
        }
        xfer_bytes_sent_ = std::min(xfer_bytes_total_, xfer_bytes_sent_ + delta);
        sync_xfer_atomics_locked();
    }

    void on_drop_entry_finished()
    {
        const std::lock_guard<std::mutex> xlock(xfer_mutex_);
        if (!xfer_active_) {
            return;
        }
        if (xfer_files_done_ < xfer_files_total_) {
            ++xfer_files_done_;
        }
        if (xfer_files_done_ >= xfer_files_total_) {
            xfer_bytes_sent_ = xfer_bytes_total_;
            sync_xfer_atomics_locked();
            xfer_active_ = false;
            transfer_active_.store(false, std::memory_order_release);
            transfer_progress_permille_.store(1000u, std::memory_order_release);
            transfer_completed_serial_.fetch_add(1, std::memory_order_release);
        } else {
            sync_xfer_atomics_locked();
        }
    }

    void queue_clipboard_png_send(std::vector<uint8_t> png_bytes)
    {
        if (!params_.enable_clipboard || !connected_.load(std::memory_order_acquire) || png_bytes.empty()
            || png_bytes.size() > net::kMaxClipboardPngBytes) {
            return;
        }
        std::vector<uint8_t> hdr = net::encode_bulk_clipboard_png_header(png_bytes.size());
        if (hdr.empty()) {
            return;
        }
        auto pull_fn = make_bulk_memory_pull_fn(std::move(hdr), std::move(png_bytes));
        {
            const std::lock_guard<std::mutex> lock(control_tx_mutex_);
            if (pending_bulk_streams_.size() >= kMaxQueuedBulkStreams) {
                return;
            }
            pending_bulk_streams_.push_back(std::move(pull_fn));
        }
        clipboard_sent_.fetch_add(1);
    }

    void queue_clipboard_files_send(const std::vector<std::wstring> &local_paths)
    {
        if (!params_.enable_clipboard || !connected_.load(std::memory_order_acquire) || local_paths.empty()) {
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
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        pending_file_manifest_tx_ = std::move(manifest);
    }

    bool queue_file_pull_request(const net::FilePullRequestMsg &req)
    {
        if (!params_.enable_clipboard || !connected_.load(std::memory_order_acquire) || req.request_id == 0
            || req.manifest_id == 0) {
            return false;
        }
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        if (pending_pull_requests_tx_.size() >= kMaxQueuedBulkStreams) {
            return false;
        }
        pending_pull_requests_tx_.push_back(req);
        return true;
    }

    void on_file_clipboard_manifest(const net::FileClipboardManifestMsg &msg)
    {
        if (!params_.enable_clipboard || !params_.attach_system_clipboard || msg.manifest_id == 0
            || msg.entries.empty() || msg.entries.size() > net::kMaxFileManifestEntries) {
            return;
        }
        if (clipboard_monitor_.running() && remote_pull_coord_) {
            clipboard_monitor_.set_remote_file_manifest(msg, remote_pull_coord_);
        }
    }

    void on_file_pull_request(const net::FilePullRequestMsg &req)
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
        bool ok =
            params_.enable_clipboard && local_file_manifests_.resolve_entry(req.manifest_id, req.entry_index, resolved);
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
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        if (pending_bulk_streams_.size() < kMaxQueuedBulkStreams) {
            pending_bulk_streams_.push_back(std::move(pull_fn));
        }
    }

    void on_bulk_stream_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
    {
        inbound_bulk_demux_.on_data(
            stream_id, data, len, fin,
            [this](int64_t sid, const net::BulkStreamHeader &hdr) -> bool {
                if (hdr.kind == net::BulkStreamKind::clipboard_png) {
                    if (!params_.enable_clipboard || !params_.attach_system_clipboard || hdr.payload_bytes == 0
                        || hdr.payload_bytes > net::kMaxClipboardPngBytes || rx_png_streams_.size() >= 4) {
                        return false;
                    }
                    auto &buf = rx_png_streams_[sid];
                    buf.clear();
                    buf.reserve(static_cast<size_t>(std::min<uint64_t>(hdr.payload_bytes, 4u * 1024u * 1024u)));
                    return true;
                }
                if (hdr.kind == net::BulkStreamKind::pulled_file) {
                    if (!params_.enable_clipboard || !remote_pull_coord_) {
                        return false;
                    }
                    remote_pull_coord_->on_remote_pull_header(sid, hdr);
                    return true;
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
                }
            });
    }

    void on_bulk_stream_closed(int64_t stream_id, bool aborted)
    {
        inbound_bulk_demux_.on_closed(stream_id, aborted, [this](int64_t sid) {
            rx_png_streams_.erase(sid);
            if (remote_pull_coord_) {
                remote_pull_coord_->on_remote_stream_closed(sid, true);
            }
        });
    }
#endif

    bool has_pending_control_tx(bool can_open_bulk) const
    {
#if defined(PF_HAS_AGENT_SESSION)
        if (!agent_tx_.empty()) {
            return true;
        }
#endif
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        return pending_select_display_.has_value() || pending_select_format_.has_value()
            || pending_set_bitrate_.has_value() || pending_set_display_mode_.has_value()
            || pending_unlock_req_.has_value() || pending_set_privacy_.has_value()
#if defined(_WIN32)
            || pending_file_manifest_tx_.has_value() || !pending_pull_requests_tx_.empty()
            || (can_open_bulk && !pending_bulk_streams_.empty())
#endif
            || pending_clipboard_tx_.has_value();
    }

    bool has_pending_view_size_tx() const
    {
        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
        return pending_view_size_.has_value();
    }

    // 接收线程：驱动 QUIC 控制面，认证通过后保活/对时、收包、拼回帧、放进队列等调用方来解。
    void receive_main()
    {
#if defined(_WIN32)
        const HighResolutionTimer timer_guard;
#endif
        net::FrameAssembler assembler;
        assembler.set_max_wait_us(kMaxReorderWaitUs);
        net::ClockSync clock;
        net::ClientReport report;

        const net::SendDatagramFn send_quic = [this](const net::Endpoint &to, const uint8_t *data, size_t size) {
            send_to_peer_raw(to, data, size);
        };

        net::ArrivalDelayTracker abr_tracker;
        std::unique_ptr<net::QuicControlClient> quic_client;
        auto start_quic_handshake = [&](uint64_t ts_ns, uint64_t timeout_ms, std::string &err) -> bool {
            std::random_device random;
            do {
                report.client_id = random();
            } while (report.client_id == 0);
            report.refresh_request = 0;
            report.have_last_good = false;
            report.last_good = 0;

            net::QuicClientConfig qcfg;
            qcfg.local = socket_.local_endpoint();
            qcfg.remote = peer_;
            qcfg.access_code = params_.access_code;
            qcfg.expected_device_id = params_.expected_device_id;
            qcfg.expected_cert_fingerprint = params_.expected_cert_fingerprint;
#if defined(PF_HAS_AGENT_SESSION)
            qcfg.on_agent_message = [this](std::vector<uint8_t> raw) {
                uint8_t kind = 0;
                std::vector<uint8_t> body;
                if (agent::decode_tunnel_frame(raw, kind, body)) {
                    agent_rx_.push(kind, std::move(body));
                }
                agent::secure_wipe(raw);
            };
#endif
            qcfg.client_codec_mask = client_codec_mask_;
            qcfg.preferred_codec = params_.preferred_codec;
            qcfg.preferred_chroma = params_.preferred_chroma;
            qcfg.preferred_bitrate_kbps = params_.preferred_bitrate_kbps;
            {
                const std::lock_guard<std::mutex> lock(control_tx_mutex_);
                qcfg.initial_view_width = current_view_width_;
                qcfg.initial_view_height = current_view_height_;
                if (pending_view_size_.has_value() && pending_view_size_->width == current_view_width_
                    && pending_view_size_->height == current_view_height_) {
                    pending_view_size_.reset();
                }
            }
            qcfg.media_client_id = report.client_id;
            qcfg.handshake_timeout_ms = timeout_ms;
            qcfg.on_cursor_shape = [this](const net::CursorShapeMsg &msg) { on_cursor_shape(msg); };
            qcfg.on_input_state = [this](const net::InputStateMsg &msg) { on_input_state(msg); };
            qcfg.on_clipboard = [this](const net::ClipboardMsg &msg) { on_clipboard(msg); };
            qcfg.on_display_list = [this](const net::DisplayListMsg &msg) { on_display_list(msg); };
            qcfg.on_stream_capabilities = [this](const net::StreamCapabilitiesMsg &msg) { on_stream_capabilities(msg); };
            qcfg.on_display_modes = [this](const net::DisplayModesMsg &msg) { on_display_modes(msg); };
            qcfg.on_lock_state = [this](const net::LockStateMsg &msg) { on_lock_state(msg); };
            qcfg.on_unlock_result = [this](const net::UnlockResultMsg &msg) { on_unlock_result(msg); };
            qcfg.on_privacy_state = [this](const net::PrivacyStateMsg &msg) { on_privacy_state(msg); };
#if defined(_WIN32)
            qcfg.on_file_clipboard_manifest = [this](const net::FileClipboardManifestMsg &msg) {
                on_file_clipboard_manifest(msg);
            };
            qcfg.on_file_pull_request = [this](const net::FilePullRequestMsg &msg) { on_file_pull_request(msg); };
            qcfg.on_bulk_stream_data = [this](int64_t sid, const uint8_t *d, size_t l, bool fin) {
                on_bulk_stream_data(sid, d, l, fin);
            };
            qcfg.on_bulk_stream_closed = [this](int64_t sid, bool aborted) { on_bulk_stream_closed(sid, aborted); };
            inbound_bulk_demux_.clear();
            rx_png_streams_.clear();
#endif
            cursor_rx_cache_.reset();
            reset_remote_input_state();
            reset_unlock_state();

            auto client = std::make_unique<net::QuicControlClient>();
            if (!client->start(qcfg, ts_ns, send_quic, err)) {
                return false;
            }
            quic_client = std::move(client);
            return true;
        };

        // 向被控端求救的状态。求的是什么：恢复帧（带着手里最新的好帧），还是关键帧。
        enum class Asked { nothing, recovery, keyframe };
        Asked asked = Asked::nothing;
        int64_t asked_us = 0;
        int recovery_attempts = 0; // 画面接上之前要过几次恢复帧
        bool answered_since_ask = false;
        bool answer_sighted = false;
        bool stream_recovery = false;
        bool first_frame_delivered = false;

        uint8_t datagram[2048];
        const int64_t started_us = clock_now_us();
        int64_t next_report_us = started_us;
        int64_t last_media_host_us = 0;
        int64_t last_view_size_tx_us = 0;
        int64_t disconnected_since_us = 0;
        int64_t next_reconnect_us = 0;
        bool authed = false;
        bool ever_authenticated = false;
        bool reconnecting = false;
        bool have_stream = false;
        uint32_t stream_id = 0;
        uint64_t foreign = 0;
        // 换流时重组器会重建，它的计数要接着之前的往上加。
        uint64_t lost_base = 0;
        uint64_t invalid_base = 0;
        uint64_t nacks_base = 0;
        uint64_t recovered_base = 0;
        net::LossMeter loss;
        int64_t nack_grace_us = kNackGraceUs;
        int64_t grace_decay_us = started_us;

        auto reset_media_stream = [&](int64_t now) {
            lost_base += assembler.frames_lost();
            invalid_base += assembler.packets_invalid();
            nacks_base += assembler.nacks_sent();
            recovered_base += assembler.packets_recovered();
            assembler = net::FrameAssembler();
            assembler.set_max_wait_us(kMaxReorderWaitUs);
            clock = net::ClockSync();
            abr_tracker.reset();
            loss = net::LossMeter();
            first_frame_delivered = false;
            asked = Asked::keyframe;
            asked_us = now;
            recovery_attempts = 0;
            answered_since_ask = false;
            answer_sighted = false;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                queue_.clear();
            }
            reset_audio_receiver();
        };

        std::string init_err;
        if (params_.use_wan) {
            wan_.start_attempt(started_us, socket_);
        } else {
            connection_mode_.store(PF_CONN_DIRECT, std::memory_order_relaxed);
            if (!start_quic_handshake(now_ns(), static_cast<uint64_t>(kHostTimeoutUs / 1000), init_err)) {
                fail(PF_ERR_INTERNAL, init_err);
                return;
            }
        }

        while (!stop_.load()) {
            int64_t now = clock_now_us();
            uint64_t ts_ns = now_ns();

            if (params_.use_wan) {
                wan_.tick(now, socket_);
                if (wan_.failed() && (wan_.permanent_rejection() || !ever_authenticated)) {
                    clear_media_crypto();
                    fail(wan_.error_result(), wan_.error_message());
                    break;
                }
                if (wan_.ready()) {
                    connection_mode_.store(wan_.route().mode(), std::memory_order_relaxed);
                    if (!quic_client) {
                        peer_ = wan_.logical_peer();
                        if (params_.expected_cert_fingerprint.empty()
                            && !wan_.resolved_host_cert_fingerprint().empty()) {
                            params_.expected_cert_fingerprint = wan_.resolved_host_cert_fingerprint();
                        }
                        const uint64_t timeout_ms = reconnecting
                            ? static_cast<uint64_t>(
                                  std::clamp<int64_t>((kHostTimeoutUs - (now - disconnected_since_us)) / 1000, 500, 2000))
                            : static_cast<uint64_t>(kHostTimeoutUs / 1000);
                        std::string qerr;
                        if (!start_quic_handshake(ts_ns, timeout_ms, qerr)) {
                            fail(PF_ERR_INTERNAL, qerr);
                            break;
                        }
                    }
                }
            }

            const pf_connection_mode active_mode =
                params_.use_wan ? wan_.route().mode() : PF_CONN_DIRECT;
            const bool path_is_relay = (active_mode == PF_CONN_RELAY);
            const bool disable_nack = path_is_relay || (clock.last_rtt_us() >= 25000);
            nack_disabled_.store(disable_nack, std::memory_order_relaxed);
            assembler.set_max_wait_us(disable_nack ? 6000 : kMaxReorderWaitUs);

            if (authed && now >= next_report_us) {
                const net::ReceiverAbrMetrics abr_m = abr_tracker.snapshot(now);
                const bool abr_off = abr_disabled_.load(std::memory_order_relaxed);
                rx_bitrate_kbps_.store(abr_m.rx_rate_kbps, std::memory_order_relaxed);
                report.client_time_us = now;
                report.loss_permille =
                    static_cast<uint16_t>(std::max<uint32_t>(loss.permille(), abr_m.fast_loss_permille));
                report.has_abr_telemetry = !abr_off;
                report.relay_active = path_is_relay;
                report.nack_disabled = disable_nack;
                report.standing_queue_us = abr_m.standing_queue_us;
                report.rx_rate_kbps = abr_m.rx_rate_kbps;
                report.max_link_kbps = path_is_relay ? wan_.relay_max_kbps() : 0u;
                uint8_t out[net::kClientReportExtSize];
                const size_t report_len = net::write_client_report_ext(report, out);
                send_encrypted_media(out, report_len);
                next_report_us = now + (asked != Asked::nothing ? kUrgentReportIntervalUs : kReportIntervalUs);
            }

            if (authed && quic_client) {
                std::optional<uint32_t> select_disp;
                std::optional<net::SelectFormatMsg> select_fmt;
                std::optional<net::SetViewSizeMsg> view_sz;
                std::optional<net::SetBitrateMsg> set_br;
                std::optional<net::SetDisplayModeMsg> set_dm;
                std::optional<net::UnlockRequestMsg> unlock_req;
                std::optional<net::SetPrivacyScreenMsg> set_priv;
                std::optional<std::string> clip_text;
#if defined(_WIN32)
                std::optional<net::FileClipboardManifestMsg> file_manifest_tx;
                std::deque<net::FilePullRequestMsg> pull_reqs_tx;
#endif
                {
                    const std::lock_guard<std::mutex> lock(control_tx_mutex_);
                    if (pending_select_display_.has_value()) {
                        select_disp = pending_select_display_;
                        pending_select_display_.reset();
                    }
                    if (pending_select_format_.has_value()) {
                        select_fmt = pending_select_format_;
                        pending_select_format_.reset();
                    }
                    if (pending_view_size_.has_value()
                        && (last_view_size_tx_us == 0 || now - last_view_size_tx_us >= kMinViewSizeTxIntervalUs)) {
                        view_sz = pending_view_size_;
                        pending_view_size_.reset();
                    }
                    if (pending_set_bitrate_.has_value()) {
                        set_br = pending_set_bitrate_;
                        pending_set_bitrate_.reset();
                    }
                    if (pending_set_display_mode_.has_value()) {
                        set_dm = pending_set_display_mode_;
                        pending_set_display_mode_.reset();
                    }
                    if (pending_unlock_req_.has_value()) {
                        unlock_req = std::move(pending_unlock_req_);
                        pending_unlock_req_.reset();
                    }
                    if (pending_set_privacy_.has_value()) {
                        set_priv = pending_set_privacy_;
                        pending_set_privacy_.reset();
                    }
                    if (pending_clipboard_tx_.has_value() && !quic_client->has_pending_tx()) {
                        clip_text = std::move(pending_clipboard_tx_);
                        pending_clipboard_tx_.reset();
                    }
#if defined(_WIN32)
                    if (pending_file_manifest_tx_.has_value()) {
                        file_manifest_tx = std::move(pending_file_manifest_tx_);
                        pending_file_manifest_tx_.reset();
                    }
                    pull_reqs_tx.swap(pending_pull_requests_tx_);
#endif
                }
                if (select_disp.has_value()) {
                    quic_client->send_select_display(net::SelectDisplayMsg{*select_disp}, ts_ns, send_quic);
                }
                if (select_fmt.has_value()) {
                    if (quic_client->send_select_format(*select_fmt, ts_ns, send_quic)) {
                        params_.preferred_codec = select_fmt->codec;
                        if (!strict_444_requested_) {
                            params_.preferred_chroma = select_fmt->chroma_444 ? PF_CHROMA_444 : PF_CHROMA_420;
                        }
                    }
                }
                if (view_sz.has_value()) {
                    if (quic_client->send_set_view_size(*view_sz, ts_ns, send_quic)) {
                        last_view_size_tx_us = now;
                    }
                }
                if (set_br.has_value()) {
                    if (quic_client->send_set_bitrate(*set_br, ts_ns, send_quic)) {
                        params_.preferred_bitrate_kbps = set_br->bitrate_kbps;
                        params_.disable_abr = set_br->disable_abr;
                        const uint32_t eff = set_br->bitrate_kbps != 0 ? set_br->bitrate_kbps : PF_DEFAULT_BITRATE_KBPS;
                        target_bitrate_kbps_.store(eff, std::memory_order_relaxed);
                    }
                }
                if (set_dm.has_value()) {
                    quic_client->send_set_display_mode(*set_dm, ts_ns, send_quic);
                }
                if (unlock_req.has_value()) {
                    quic_client->send_unlock_request(*unlock_req, ts_ns, send_quic);
                    if (!unlock_req->secret_utf8.empty()) {
                        volatile char *p = unlock_req->secret_utf8.data();
                        for (size_t i = 0; i < unlock_req->secret_utf8.size(); ++i) {
                            p[i] = 0;
                        }
                        unlock_req->secret_utf8.clear();
                    }
                }
                if (set_priv.has_value()) {
                    quic_client->send_set_privacy_screen(*set_priv, ts_ns, send_quic);
                }
                if (clip_text.has_value()) {
                    net::ClipboardMsg msg{};
                    msg.format = net::ClipboardFormat::utf8_text;
                    msg.text = std::move(*clip_text);
                    if (quic_client->send_clipboard(msg, ts_ns, send_quic)) {
                        clipboard_sent_.fetch_add(1);
                    }
                }
#if defined(_WIN32)
                if (file_manifest_tx.has_value()) {
                    if (quic_client->send_file_clipboard_manifest(*file_manifest_tx, ts_ns, send_quic)) {
                        clipboard_sent_.fetch_add(1);
                    }
                }
                for (auto it = pull_reqs_tx.begin(); it != pull_reqs_tx.end(); ++it) {
                    if (!quic_client->send_file_pull_request(*it, ts_ns, send_quic)) {
                        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
                        for (auto rit = pull_reqs_tx.end(); rit != it;) {
                            --rit;
                            pending_pull_requests_tx_.push_front(*rit);
                        }
                        break;
                    }
                }
                while (quic_client->can_open_bulk_uni_stream()) {
                    net::BulkChunkPullFn next_pull;
                    {
                        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
                        if (pending_bulk_streams_.empty()) {
                            break;
                        }
                        next_pull = std::move(pending_bulk_streams_.front());
                        pending_bulk_streams_.pop_front();
                    }
                    if (quic_client->open_bulk_uni_stream(std::move(next_pull), ts_ns, send_quic) < 0) {
                        break;
                    }
                }
#endif
#if defined(PF_HAS_AGENT_SESSION)
                agent::TunnelMessage agent_msg;
                int sent_agent = 0;
                while (sent_agent < 16 && agent_tx_.pop(agent_msg)) {
                    auto frame = agent::encode_tunnel_frame(agent_msg.kind, agent_msg.payload);
                    agent::secure_wipe(agent_msg.payload);
                    if (!frame.empty()) {
                        quic_client->send_agent_message(frame.data(), frame.size(), ts_ns, send_quic);
                        agent::secure_wipe(frame);
                    }
                    ++sent_agent;
                }
#endif
            }

            // 综合媒体重传定时、未确认输入补发定时、client_report 定时、QUIC 定时、WAN 探测定时和重连定时，算出本次最多等多久。
            int64_t wait_ms = (authed && assembler.waiting()) ? 2 : 25;
            if (params_.use_wan && (!wan_.ready() || wan_.route().mode() == PF_CONN_RELAY)) {
                wait_ms = std::min<int64_t>(wait_ms, !wan_.ready() ? 2 : 10);
            }
            if (authed) {
                wait_ms = std::min<int64_t>(wait_ms, std::max<int64_t>((next_report_us - now) / 1000, 1));
                bool input_pending = false;
                {
                    const std::lock_guard<std::mutex> lock(input_mutex_);
                    input_pending = input_sender_.has_unacked();
                }
                if (input_pending) {
                    wait_ms = std::min<int64_t>(wait_ms, 5);
                }
                const bool can_open_bulk = (quic_client != nullptr && quic_client->can_open_bulk_uni_stream());
                if ((quic_client && quic_client->has_pending_tx()) || has_pending_control_tx(can_open_bulk)) {
                    wait_ms = 1;
                } else if (has_pending_view_size_tx()) {
                    const int64_t due_us = last_view_size_tx_us + kMinViewSizeTxIntervalUs;
                    const int64_t rem_ms = due_us > now ? ((due_us - now + 999) / 1000) : 1;
                    wait_ms = std::min<int64_t>(wait_ms, std::max<int64_t>(rem_ms, 1));
                }
            }
            if (quic_client) {
                const uint64_t expiry = quic_client->next_expiry_ns();
                if (expiry != UINT64_MAX) {
                    const int64_t delta_ms = expiry > ts_ns
                        ? static_cast<int64_t>((expiry - ts_ns + 999999ull) / 1000000ull)
                        : 1;
                    wait_ms = std::min<int64_t>(wait_ms, std::max<int64_t>(delta_ms, 1));
                }
            } else if (reconnecting && (!params_.use_wan || wan_.retry_due())) {
                wait_ms = std::min<int64_t>(wait_ms, std::max<int64_t>((next_reconnect_us - now) / 1000, 1));
            }
            const uint32_t clamped_wait_ms = static_cast<uint32_t>(std::clamp<int64_t>(wait_ms, 1, 25));

            net::Endpoint from;
            const int received = socket_.receive(datagram, sizeof(datagram), clamped_wait_ms, &from);
            if (received < 0) {
                fail(PF_ERR_CONNECTION, "UDP receive failed");
                break;
            }
            now = clock_now_us();
            ts_ns = now_ns();

            net::PacketType type{};
            if (received > 0) {
                const uint8_t *inner_data = datagram;
                size_t inner_size = static_cast<size_t>(received);
                net::Endpoint effective_from = from;
                bool deliver_inner = false;

                if (params_.use_wan) {
                    const auto act = wan_.on_datagram(from, datagram, inner_size, now, socket_, inner_data, inner_size);
                    if (wan_.failed() && wan_.permanent_rejection()) {
                        clear_media_crypto();
                        fail(wan_.error_result(), wan_.error_message());
                        break;
                    }
                    if (act == net::ClientWanConnector::InboundAction::deliver_inner) {
                        effective_from = peer_;
                        deliver_inner = true;
                    } else if (act == net::ClientWanConnector::InboundAction::ignored) {
                        ++foreign;
                    }
                } else {
                    if (from != peer_) {
                        ++foreign;
                    } else {
                        deliver_inner = true;
                    }
                }

                if (!deliver_inner) {
                    // 已由 WAN 状态机消费或忽略。
                } else if (net::is_quic_packet(inner_data, inner_size)) {
                    if (quic_client) {
                        quic_client->on_packet(effective_from, inner_data, inner_size, ts_ns, send_quic);
                    }
                } else if (!authed) {
                    // 控制面尚未完成认证（或正在重连），忽略迟到的旧媒体包。
                } else {
                    uint8_t plain[2048];
                    size_t plain_size = 0;
                    const net::MediaDecryptStatus dec =
                        media_rx_.decrypt(inner_data, inner_size, plain, sizeof(plain), plain_size);
                    if (dec == net::MediaDecryptStatus::replayed) {
                        // 网络重复包或重放包静默丢弃，既不污染丢包统计也不算非法包。
                    } else if (dec != net::MediaDecryptStatus::ok) {
                        ++foreign;
                    } else if (!net::classify(plain, plain_size, type)) {
                        ++foreign;
                    } else if (type == net::PacketType::video || type == net::PacketType::video_fec) {
                        last_media_host_us = now;
                        if (plain_size >= net::kVideoHeaderSize) {
                            const uint16_t seq = net::packet_sequence(plain);
                            loss.add(seq, now);
                            abr_tracker.on_packet(seq, inner_size, now);
                        }
                        assembler.add(plain, plain_size, now);
                    } else if (type == net::PacketType::audio) {
                        last_media_host_us = now;
                        if (audio_rx_) {
                            bool ok = false;
                            {
                                const std::lock_guard<std::mutex> lock(audio_mutex_);
                                ok = audio_rx_->on_packet(plain, plain_size);
                                if (ok) {
                                    const net::AudioReceiverStats s = audio_rx_->stats();
                                    audio_packets_received_.store(audio_packets_base_ + s.packets_received);
                                    audio_frames_recovered_.store(audio_recovered_base_ + s.frames_recovered);
                                }
                            }
                            if (!ok) {
                                ++foreign;
                            }
                        }
                    } else if (net::HostReport answer; type == net::PacketType::host_report
                               && net::parse_host_report(plain, plain_size, answer)) {
                        last_media_host_us = now;
                        if (answer.version != net::kProtocolVersion) {
                            fail(PF_ERR_CONNECTION,
                                 "protocol version mismatch: the host speaks version " + std::to_string(answer.version)
                                     + ", this build speaks " + std::to_string(net::kProtocolVersion));
                            break;
                        }
                        if (answer.client_id != report.client_id) {
                            continue; // 回给别人（或者上一次运行）的
                        }
                        if (have_stream && answer.stream_id != stream_id) {
                            log(PF_LOG_INFO, "session: the host started a new stream; resynchronizing");
                            reset_media_stream(now);
                        }
                        have_stream = true;
                        stream_id = answer.stream_id;
                        if (clock.add(answer.client_time_us, answer.host_time_us, now)) {
                            rtt_us_.store(clock.last_rtt_us());
                            if (!connected_.exchange(true)) {
                                log(PF_LOG_INFO, "session: connected to %s, round trip %.2f ms", peer_text_.c_str(),
                                    static_cast<double>(clock.last_rtt_us()) / 1000.0);
                                asked = Asked::keyframe;
                                asked_us = now;
                                answered_since_ask = false;
                                answer_sighted = false;
                            }
                        }
                    } else if (net::InputAck ack; type == net::PacketType::input_ack
                               && net::parse_input_ack(plain, plain_size, ack)) {
                        last_media_host_us = now;
                        if (ack.client_id == report.client_id) {
                            uint8_t next_pkt[net::kMaxInputPacketSize];
                            net::InputSender::AckResult ack_res{};
                            {
                                const std::lock_guard<std::mutex> lock(input_mutex_);
                                ack_res = input_sender_.on_ack(ack.ack_sequence, now, next_pkt);
                            }
                            if (ack_res.newly_acked != 0) {
                                input_events_acked_.fetch_add(ack_res.newly_acked);
                            }
                            if (ack_res.next_packet_size != 0 && send_encrypted_media(next_pkt, ack_res.next_packet_size)) {
                                input_packets_sent_.fetch_add(1);
                            }
                        }
                    } else {
                        ++foreign;
                    }
                }
            }

            // 驱动 QUIC 控制面定时器与状态跃迁。
            if (quic_client) {
                quic_client->tick(ts_ns, send_quic);
                const auto state = quic_client->state();
                if (state == net::QuicControlClient::State::authenticated && !authed) {
                    const net::QuicClientSessionInfo &info = quic_client->session_info();
                    bool crypto_ok = media_rx_.reset(info.media_keys.host_to_client);
                    {
                        const std::lock_guard<std::mutex> lock(media_tx_mutex_);
                        crypto_ok = crypto_ok && media_tx_.reset(info.media_keys.client_to_host);
                    }
                    if (!crypto_ok) {
                        clear_media_crypto();
                        fail(PF_ERR_INTERNAL, "failed to initialize AES-256-GCM media cipher");
                        break;
                    }
                    {
                        const std::lock_guard<std::mutex> lock(input_mutex_);
                        input_sender_.reset(report.client_id);
                    }
                    authed = true;
                    if (params_.use_wan) wan_.mark_authenticated();
                    reconnecting = false;
                    disconnected_since_us = 0;
                    last_media_host_us = now;
                    host_codec_mask_.store(info.host_codec_mask & net::kCodecMaskAll, std::memory_order_release);
                    {
                        const std::lock_guard<std::mutex> lock(mutex_);
                        negotiated_codec_ = info.negotiated_codec;
                        negotiated_chroma_444_ = info.negotiated_chroma_444;
                        peer_device_id_ = info.host_device_id;
                        peer_cert_fingerprint_ = info.peer_cert_fingerprint;
                        peer_host_name_ = info.host_name;
                        peer_platform_ = info.host_platform;
                    }
                    if (ever_authenticated) {
                        log(PF_LOG_INFO,
                            "session: re-authenticated with %s (format=%s, bitrate=%u kbps, stream=%u, "
                            "media=AES-256-GCM); resynchronizing",
                            peer_text_.c_str(),
                            net::format_name(info.negotiated_codec, info.negotiated_chroma_444).c_str(),
                            info.negotiated_bitrate_kbps, info.stream_id);
                        reset_media_stream(now);
                    } else {
                        log(PF_LOG_INFO,
                            "session: authenticated with %s (device_id=%s, format=%s, bitrate=%u kbps, stream=%u, "
                            "media=AES-256-GCM)",
                            peer_text_.c_str(), info.host_device_id.c_str(),
                            net::format_name(info.negotiated_codec, info.negotiated_chroma_444).c_str(),
                            info.negotiated_bitrate_kbps, info.stream_id);
                    }
                    ever_authenticated = true;
                    have_stream = true;
                    stream_id = info.stream_id;
                    target_bitrate_kbps_.store(info.negotiated_bitrate_kbps, std::memory_order_relaxed);
                    {
                        const std::lock_guard<std::mutex> lock(control_tx_mutex_);
                        if (current_disable_abr_ || params_.disable_abr) {
                            const uint32_t req_kbps = current_bitrate_kbps_ != 0
                                ? current_bitrate_kbps_
                                : params_.preferred_bitrate_kbps;
                            pending_set_bitrate_ = net::SetBitrateMsg{req_kbps, true};
                        }
                    }
                    next_report_us = now; // 认证通过后立刻发首包 client_report 启动对时
                } else if (state == net::QuicControlClient::State::failed
                           || state == net::QuicControlClient::State::closed) {
                    if (quic_client->auth_rejected()) {
                        // 对端明确拒绝（校验码错、忙碌、设备 ID/指纹不匹配、无共同硬件 codec、或被控端设备出错）：立刻失败。
                        clear_media_crypto();
                        fail(quic_client->error_result(), quic_client->error_message());
                        break;
                    }
                    if (!ever_authenticated) {
                        std::string msg = quic_client->error_message().empty()
                            ? "no response from " + peer_text_
                                  + " (is playfast-host running there, and is the UDP port reachable?)"
                            : quic_client->error_message();
                        if (params_.use_wan && !wan_.relay_bound() && !wan_.has_direct_candidate()
                            && quic_client->error_result() == PF_ERR_CONNECTION) {
                            msg += " (no direct or relay response; relay unbound)";
                        }
                        clear_media_crypto();
                        fail(quic_client->error_result(), msg);
                        break;
                    }
                    // 曾经成功认证过，对端关闭或重启：在 kHostTimeoutUs 窗口内自动重连。
                    authed = false;
                    clear_media_crypto();
                    connected_.store(false);
                    if (disconnected_since_us == 0) {
                        disconnected_since_us = now;
                        log(PF_LOG_INFO, "session: control connection lost (%s); reconnecting",
                            quic_client->error_message().c_str());
                    }
#if defined(PF_HAS_AGENT_SESSION)
                    agent_tx_.clear();
#endif
                    quic_client.reset();
                    if (params_.use_wan) {
                        wan_.retire_attempt();
                        connection_mode_.store(PF_CONN_NONE, std::memory_order_relaxed);
                    }
                    reconnecting = true;
                    next_reconnect_us = now + kReconnectBackoffUs;
                }
            }

            // 已认证但对端静默（例如被控端被强杀重启，来不及发 CONNECTION_CLOSE）：提前发起重连。
            if (authed && now - last_media_host_us > kSilentHostReconnectUs) {
                log(PF_LOG_INFO, "session: host %s silent for %.1f s; re-establishing control connection",
                    peer_text_.c_str(), static_cast<double>(now - last_media_host_us) / 1000000.0);
                authed = false;
                clear_media_crypto();
                connected_.store(false);
                disconnected_since_us = last_media_host_us;
#if defined(PF_HAS_AGENT_SESSION)
                agent_tx_.clear();
#endif
                quic_client.reset();
                if (params_.use_wan) {
                    wan_.retire_attempt();
                    connection_mode_.store(PF_CONN_NONE, std::memory_order_relaxed);
                }
                reconnecting = true;
                next_reconnect_us = now;
            }

            // 重连窗口调度与总超时判定。
            if (reconnecting) {
                if (now - disconnected_since_us > kHostTimeoutUs) {
                    fail(PF_ERR_CONNECTION, "the host at " + peer_text_ + " stopped responding");
                    break;
                }
                // In-flight discovery/probing owns its own retransmission and
                // fallback timers. Do not restart it every 200 ms.
                if (!quic_client && now >= next_reconnect_us && (!params_.use_wan || wan_.retry_due())) {
                    if (params_.use_wan) {
                        wan_.start_attempt(now, socket_);
                        next_reconnect_us = now + kReconnectBackoffUs;
                    } else {
                        const int64_t remain_us = kHostTimeoutUs - (now - disconnected_since_us);
                        const uint64_t attempt_timeout_ms =
                            static_cast<uint64_t>(std::clamp<int64_t>(remain_us / 1000, 500, 2000));
                        std::string retry_err;
                        if (!start_quic_handshake(now_ns(), attempt_timeout_ms, retry_err)) {
                            fail(PF_ERR_INTERNAL, retry_err);
                            break;
                        }
                    }
                }
            }

            if (!authed) {
                continue;
            }

            // 解码端出了错：它手里的帧不能再当参考了，接下来只收关键帧。
            if (decoder_needs_keyframe_.exchange(false)) {
                assembler.require_keyframe();
            }

            // 把到齐了、解得了的帧都取出来交给解码端。
            net::AssembledFrame frame;
            while (assembler.poll(now, frame)) {
                net::VideoFrameMeta meta;
                if (!net::read_frame_meta(frame.data.data(), frame.data.size(), meta)
                    || frame.data.size() == net::kVideoFrameMetaSize
                    || (meta.codec != PF_CODEC_H264 && meta.codec != PF_CODEC_HEVC && meta.codec != PF_CODEC_AV1)) {
                    assembler.require_keyframe();
                    ++foreign;
                    continue;
                }

                // 喂入首包到达单向排队延迟样本（消除大帧体积序列化时间与静态时钟偏置）。
                if (frame.first_packet_rx_us > 0) {
                    abr_tracker.on_frame_sample(meta.encoded_us, frame.first_packet_rx_us);
                }

                Packet packet;
                packet.index = frame.index;
                packet.keyframe = frame.keyframe;
                packet.codec = static_cast<pf_codec>(meta.codec);
                packet.chroma_444 = meta.chroma_444;
                packet.reference_window = std::min(meta.reference_window, kMaxReferenceWindow);
                stream_recovery = meta.recovery;
                packet.data = std::move(frame.data);
                const bool answer = frame.ref_distance != 1; // 关键帧（0）或者越过了几帧的恢复帧
                pf_frame_timing &t = packet.timing;
                t.received_us = now;
                t.encoded_us = clock.valid() ? clock.to_local(meta.encoded_us) : now;
                t.converted_us = t.encoded_us - meta.converted_to_encoded_us;
                t.captured_us = t.converted_us - meta.captured_to_converted_us;
                t.source_present_us = t.captured_us - meta.present_to_captured_us;

                const std::lock_guard<std::mutex> lock(mutex_);
                if (queue_.size() >= kMaxQueuedPackets && !packet.keyframe) {
                    queue_.clear();
                    assembler.require_keyframe();
                    queue_overflows_.fetch_add(1);
                    continue;
                }
                if (packet.keyframe) {
                    queue_.clear();
                }
                queue_.push_back(std::move(packet));
                first_frame_delivered = true;
                frames_received_.fetch_add(1);
                answered_since_ask = answered_since_ask || answer;
                wake_.notify_one();
            }

            // 缺了包：让被控端重发。
            if (const int64_t late = assembler.take_reorder_us(); late * 5 / 4 + 1000 > nack_grace_us) {
                nack_grace_us = std::min(late * 5 / 4 + 1000, kMaxNackGraceUs);
            }
            if (now - grace_decay_us >= 1000000) {
                grace_decay_us = now;
                nack_grace_us = std::max(kNackGraceUs, nack_grace_us * 9 / 10);
            }
            const int64_t rtt = std::max<int64_t>(clock.last_rtt_us(), 0);
            const int64_t nack_interval = std::clamp<int64_t>(rtt * 3 / 2 + 5000, 10000, 100000);
            // 中继路径或 RTT >= 25 ms 时彻底关闭视频分包 NACK 重传（绝不排队等过期包，纯靠帧内 FEC + RFI 恢复）。
            if (connected_.load() && !disable_nack) {
                assembler.collect_nacks(now, nack_grace_us, nack_interval,
                                        [&](uint32_t frame_index, const std::vector<uint16_t> &packets) {
                                            net::Nack nack;
                                            nack.client_id = report.client_id;
                                            nack.frame_index = frame_index;
                                            nack.packets = packets;
                                            uint8_t out[net::kMaxNackSize];
                                            send_encrypted_media(out, net::write_nack(nack, out));
                                        });
            }

            // 未确认的尾部输入定时补发（防止最后一个按键/松键包丢包导致粘键）。
            {
                uint8_t retry_pkt[net::kMaxInputPacketSize];
                size_t retry_size = 0;
                {
                    const std::lock_guard<std::mutex> lock(input_mutex_);
                    retry_size = input_sender_.poll_retransmit(now, rtt, retry_pkt);
                }
                if (retry_size != 0 && send_encrypted_media(retry_pkt, retry_size)) {
                    input_packets_sent_.fetch_add(1);
                }
            }

            frames_lost_.store(lost_base + assembler.frames_lost());
            datagrams_invalid_.store(invalid_base + assembler.packets_invalid() + foreign);
            nacks_sent_.store(nacks_base + assembler.nacks_sent());
            packets_recovered_.store(recovered_base + assembler.packets_recovered());
            loss_permille_.store(loss.permille());

            // ---- 画面接不下去了就求救 ----
            uint32_t last_good = 0;
            const bool have_good = assembler.last_good(last_good);
            const bool can_recover = have_good && stream_recovery;
            const int64_t first_overdue = rtt * 3 / 2 + 5000;
            const int64_t patience = can_recover
                ? std::max(first_overdue,
                           std::min(first_overdue + nack_interval, kMaxReorderWaitUs - rtt - kRecoveryLeadUs))
                : INT64_MAX;
            const bool need =
                assembler.needs_refresh() || (have_good && assembler.retransmission_overdue(now, patience));
            if (asked != Asked::nothing && !answer_sighted && assembler.rescue_pending()) {
                answer_sighted = true;
                asked_us = now;
            }
            // 首帧丢失时还没有可显示的画面，按 RTT 留出采集、编码及传输余量后尽快重试。
            int64_t retry = kKeyframeRetryUs;
            if (asked == Asked::recovery) {
                retry = std::min(rtt + kRecoveryRetryUs, kMaxRecoveryRetryUs);
            } else if (!first_frame_delivered) {
                retry = std::clamp<int64_t>(2 * rtt + kRecoveryLeadUs, 120000, kKeyframeRetryUs);
            }
            bool timed_out = asked != Asked::nothing && now - asked_us >= retry;
            if (answered_since_ask || (timed_out && !need)) {
                asked = Asked::nothing;
                recovery_attempts = 0;
                answered_since_ask = false;
                answer_sighted = false;
                timed_out = false;
            }
            if (need && connected_.load()) {
                Asked want = Asked::keyframe;
                if (can_recover) {
                    want = (asked == Asked::recovery && !timed_out) || recovery_attempts < kMaxRecoveryAttempts
                        ? Asked::recovery
                        : Asked::keyframe;
                }
                if (want != asked || timed_out) {
                    asked = want;
                    asked_us = now;
                    answered_since_ask = false;
                    answer_sighted = false;
                    ++report.refresh_request;
                    report.have_last_good = want == Asked::recovery;
                    report.last_good = last_good;
                    if (want == Asked::recovery) {
                        ++recovery_attempts;
                        recovery_requests_.fetch_add(1);
                    } else {
                        keyframe_requests_.fetch_add(1);
                    }
                    next_report_us = now;
                }
            }
        }

        // 优雅断开：立刻向被控端发 QUIC CONNECTION_CLOSE，让它马上停采停编并释放占用。
#if defined(PF_HAS_AGENT_SESSION)
        agent_tx_.clear();
        agent_rx_.clear();
#endif
        if (quic_client) {
            quic_client->close(now_ns(), send_quic);
        }
        clear_media_crypto();

        log(PF_LOG_INFO,
            "transport: %llu frames delivered, %llu lost, %llu invalid or foreign datagrams, %llu queue overflows, "
            "%llu datagrams recovered by FEC, %llu retransmission requests, %llu recovery requests, "
            "%llu keyframe requests",
            static_cast<unsigned long long>(frames_received_.load()),
            static_cast<unsigned long long>(frames_lost_.load()),
            static_cast<unsigned long long>(datagrams_invalid_.load()),
            static_cast<unsigned long long>(queue_overflows_.load()),
            static_cast<unsigned long long>(packets_recovered_.load()),
            static_cast<unsigned long long>(nacks_sent_.load()),
            static_cast<unsigned long long>(recovery_requests_.load()),
            static_cast<unsigned long long>(keyframe_requests_.load()));
        if (input_events_sent_.load() != 0) {
            log(PF_LOG_INFO, "input: %llu events sent, %llu acked, %llu encrypted packets sent",
                static_cast<unsigned long long>(input_events_sent_.load()),
                static_cast<unsigned long long>(input_events_acked_.load()),
                static_cast<unsigned long long>(input_packets_sent_.load()));
        }
        if (audio_packets_received_.load() != 0) {
            log(PF_LOG_INFO, "audio: %llu packets received, %llu frames decoded, %llu recovered, %llu PLC",
                static_cast<unsigned long long>(audio_packets_received_.load()),
                static_cast<unsigned long long>(audio_frames_decoded_.load()),
                static_cast<unsigned long long>(audio_frames_recovered_.load()),
                static_cast<unsigned long long>(audio_frames_plc_.load()));
        }
        if (cursor_updates_received_.load() != 0) {
            log(PF_LOG_INFO, "cursor: %llu shape/visibility updates received",
                static_cast<unsigned long long>(cursor_updates_received_.load()));
        }
        if (clipboard_sent_.load() != 0 || clipboard_received_.load() != 0) {
            log(PF_LOG_INFO, "clipboard: %llu sent, %llu received",
                static_cast<unsigned long long>(clipboard_sent_.load()),
                static_cast<unsigned long long>(clipboard_received_.load()));
        }
    }

    RemoteConnectParams params_{};
#if defined(PF_HAS_AGENT_SESSION)
    agent::TunnelQueue agent_tx_;
    agent::TunnelQueue agent_rx_;
#endif
    net::Endpoint peer_;
    std::string peer_text_;
    uint32_t client_codec_mask_ = 0;
    bool strict_444_requested_ = false;
    std::atomic<uint32_t> host_codec_mask_{0};
    net::UdpSocket socket_;
    net::ClientWanConnector wan_;

    // 媒体面加密器与解密器：media_rx_ 由接收线程独占，media_tx_ 由 media_tx_mutex_ 保护供多线程安全发包。
    net::MediaDecryptor media_rx_;
    std::mutex media_tx_mutex_;
    net::MediaEncryptor media_tx_;

    // 输入发送状态机：调用方线程入队直发，接收线程处理 input_ack 和超时补发；绝不与 media_tx_mutex_ 嵌套加锁。
    std::mutex input_mutex_;
    net::InputSender input_sender_;

    // 音频接收与 Opus 解码：接收线程喂入包，音频播放线程独立拉取 PCM；绝不与 mutex_ / media_tx_mutex_ 嵌套加锁。
    std::mutex audio_mutex_;
    std::unique_ptr<net::AudioReceiver> audio_rx_;
    uint64_t audio_packets_base_ = 0;
    uint64_t audio_decoded_base_ = 0;
    uint64_t audio_plc_base_ = 0;
    uint64_t audio_recovered_base_ = 0;

    // 远端光标接收缓存与最新快照：cursor_rx_cache_ 仅在接收线程使用，latest_cursor_ 由 cursor_mutex_ 保护。
    net::CursorRxCache cursor_rx_cache_;
    mutable std::mutex cursor_mutex_;
    net::NormalizedCursor latest_cursor_;
    uint64_t cursor_serial_ = 0;

    // 被控端输入仲裁状态：由 input_state_mutex_ 保护，不与其它锁嵌套。
    mutable std::mutex input_state_mutex_;
    bool remote_input_blocked_ = false;
    pf_input_block_reason remote_input_block_reason_ = PF_INPUT_BLOCK_NONE;
    int64_t remote_input_block_until_us_ = 0;

    // 远端显示器列表与活动屏快照：由 display_mutex_ 保护，不与其它锁嵌套。
    mutable std::mutex display_mutex_;
    std::vector<pf_display_info> displays_;
    uint32_t active_display_index_ = 0;
    std::vector<pf_display_mode> display_modes_;
    bool display_mode_modified_ = false;
    uint32_t display_orig_width_ = 0;
    uint32_t display_orig_height_ = 0;

    // 待经 QUIC 控制流发出的切屏、切格式、显示视口尺寸、码率/ABR、物理分辨率请求与文本剪贴板：由 control_tx_mutex_ 保护。
    mutable std::mutex control_tx_mutex_;
    uint32_t current_view_width_ = 0;
    uint32_t current_view_height_ = 0;
    uint32_t current_bitrate_kbps_ = 0;
    bool current_disable_abr_ = false;
    std::optional<uint32_t> pending_select_display_;
    std::optional<net::SelectFormatMsg> pending_select_format_;
    std::optional<net::SetViewSizeMsg> pending_view_size_;
    std::optional<net::SetBitrateMsg> pending_set_bitrate_;
    std::optional<net::SetDisplayModeMsg> pending_set_display_mode_;
    std::optional<net::UnlockRequestMsg> pending_unlock_req_;
    std::optional<net::SetPrivacyScreenMsg> pending_set_privacy_;
    std::optional<std::string> pending_clipboard_tx_;
#if defined(_WIN32)
    static constexpr size_t kMaxQueuedBulkStreams = 1024;
    uint64_t next_drop_batch_id_ = 0;
    std::optional<net::FileClipboardManifestMsg> pending_file_manifest_tx_;
    std::deque<net::FilePullRequestMsg> pending_pull_requests_tx_;
    std::deque<net::BulkChunkPullFn> pending_bulk_streams_;
#endif

    mutable std::mutex clipboard_rx_mutex_;
    uint64_t clipboard_rx_serial_ = 0;
    std::string clipboard_rx_text_;

#if defined(_WIN32)
    ClipboardMonitor clipboard_monitor_;
    LocalFileManifestRegistry local_file_manifests_;
    std::shared_ptr<RemotePullCoordinator> remote_pull_coord_;
    net::InboundBulkStreamDemux inbound_bulk_demux_;
    std::map<int64_t, std::vector<uint8_t>> rx_png_streams_;
    mutable std::mutex xfer_mutex_;
    bool xfer_active_ = false;
    uint32_t xfer_files_done_ = 0;
    uint32_t xfer_files_total_ = 0;
    uint64_t xfer_bytes_sent_ = 0;
    uint64_t xfer_bytes_total_ = 0;
#endif

    std::thread receive_thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> decoder_needs_keyframe_{false};
    std::atomic<bool> decoder_recreate_needed_{false};
    std::atomic<bool> connected_{false};
    std::atomic<int64_t> rtt_us_{-1};
    std::atomic<uint64_t> frames_received_{0};
    std::atomic<uint64_t> frames_lost_{0};
    std::atomic<uint64_t> datagrams_invalid_{0};
    std::atomic<uint64_t> queue_overflows_{0};
    std::atomic<uint64_t> keyframe_requests_{0};
    std::atomic<uint64_t> recovery_requests_{0};
    std::atomic<uint64_t> nacks_sent_{0};
    std::atomic<uint64_t> packets_recovered_{0};
    std::atomic<uint32_t> loss_permille_{0};
    std::atomic<uint64_t> input_events_sent_{0};
    std::atomic<uint64_t> input_events_acked_{0};
    std::atomic<uint64_t> input_packets_sent_{0};
    std::atomic<uint64_t> audio_packets_received_{0};
    std::atomic<uint64_t> audio_frames_decoded_{0};
    std::atomic<uint64_t> audio_frames_plc_{0};
    std::atomic<uint64_t> audio_frames_recovered_{0};
    std::atomic<uint64_t> cursor_updates_received_{0};
    std::atomic<uint64_t> clipboard_sent_{0};
    std::atomic<uint64_t> clipboard_received_{0};
    std::atomic<uint32_t> active_display_index_atomic_{0};
    std::atomic<uint32_t> display_count_atomic_{0};
    std::atomic<pf_connection_mode> connection_mode_{PF_CONN_NONE};
    std::atomic<uint32_t> target_bitrate_kbps_{0};
    std::atomic<uint32_t> rx_bitrate_kbps_{0};
    std::atomic<bool> abr_disabled_{false};
    std::atomic<uint32_t> display_modes_serial_{0};
    std::atomic<bool> remote_locked_{false};
    std::atomic<bool> remote_can_unlock_{false};
    std::atomic<uint32_t> unlock_result_serial_{0};
    std::atomic<uint32_t> unlock_result_status_{PF_UNLOCK_STATUS_NONE};
    std::atomic<bool> privacy_screen_supported_{false};
    std::atomic<bool> privacy_screen_enabled_{false};
    std::atomic<bool> transfer_active_{false};
    std::atomic<uint32_t> transfer_progress_permille_{0};
    std::atomic<uint32_t> transfer_files_done_{0};
    std::atomic<uint32_t> transfer_files_total_{0};
    std::atomic<uint32_t> transfer_completed_serial_{0};
    std::atomic<uint32_t> active_unlock_req_id_{0};
    uint32_t next_unlock_req_id_ = 0;
    std::atomic<bool> nack_disabled_{false};

    // 由 mutex_ 保护
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Packet> queue_;
    bool failed_ = false;
    pf_result fail_result_ = PF_ERR_CONNECTION;
    std::string error_;
    pf_codec negotiated_codec_ = static_cast<pf_codec>(0);
    bool negotiated_chroma_444_ = false;
    std::string peer_device_id_;
    std::string peer_cert_fingerprint_;
    std::string peer_host_name_;
    std::string peer_platform_;

    // 调用方线程独占（Android 下 render_mutex_ 同步保护 acquire_frame 与 set_native_window）
#if defined(_WIN32)
    ComPtr<ID3D11Device> device_;
#elif defined(__ANDROID__)
    std::mutex render_mutex_;
    ANativeWindow *native_window_ = nullptr;
#endif
    std::unique_ptr<VideoDecoder> retired_decoder_; // 换解码器时，旧的留到下一帧交出去为止
    std::unique_ptr<VideoDecoder> decoder_;
    pf_codec decoder_codec_ = PF_CODEC_HEVC;
    bool decoder_chroma_444_ = false;
    std::deque<PacketInfo> pending_;
    bool waiting_for_keyframe_ = false;
    int decode_failures_ = 0;
    std::string last_error_;
};

#if defined(_WIN32)
// 本机回环：被控端和控制端在同一个进程里，完整走一遍 QUIC 控制面和 UDP 媒体面。
class LoopbackSession final : public Session {
public:
    pf_result init(const pf_session_config &config, std::string &error)
    {
        pf_host_config host_config{};
        host_config.bind_address = "127.0.0.1";
        host_config.allow_address = "127.0.0.1";
        host_config.capture_output = config.capture_output;
        host_config.codec = config.codec;
        host_config.chroma = config.chroma;
        host_config.bitrate_kbps = config.bitrate_kbps;
        host_config.enable_audio = config.enable_audio;
        // 回环模式下不挂宿主真实剪贴板，避免本机单机自测意外改动用户的系统剪贴板。
        host_config.disable_clipboard = 1u;
        host_config.disable_abr = config.disable_abr;
        pf_result result = create_host(host_config, true, host_, error);
        if (result != PF_OK) {
            return result;
        }

        pf_host_status status{};
        std::string ignored;
        host_->status(status, ignored);
        net::Endpoint peer;
        if (!net::resolve("127.0.0.1", status.port, peer, error)) {
            return PF_ERR_INTERNAL;
        }

        RemoteConnectParams params;
        params.peer = peer;
        params.access_code = status.access_code;
        params.expected_device_id = status.device_id;
        params.expected_cert_fingerprint = status.cert_fingerprint;
        params.preferred_codec = config.codec;
        params.preferred_chroma = config.chroma;
        params.preferred_bitrate_kbps = config.bitrate_kbps;
        params.initial_view_width = config.view_width;
        params.initial_view_height = config.view_height;
        params.enable_clipboard = false;
        params.attach_system_clipboard = false;
        params.disable_audio = (config.disable_audio != 0 || config.enable_audio == 0);

        auto client = std::make_unique<RemoteSession>();
        result = client->init(config.d3d11_device, std::move(params), error);
        if (result != PF_OK) {
            return result;
        }
        client_ = std::move(client);
        return PF_OK;
    }

    pf_result acquire_frame(uint32_t timeout_ms, pf_frame &frame) override
    {
        const pf_result result = client_->acquire_frame(timeout_ms, frame);
        if (result == PF_NO_FRAME) {
            pf_host_status status{};
            if (host_->status(status, host_error_) != PF_OK) {
                host_failed_ = true;
                return PF_ERR_DEVICE;
            }
        }
        host_failed_ = false;
        return result;
    }

    pf_result read_audio(float *out_pcm, uint32_t max_frames, uint32_t &out_frames) override
    {
        return client_->read_audio(out_pcm, max_frames, out_frames);
    }

    pf_result send_input(const pf_input_event &event) override { return client_->send_input(event); }

    pf_result poll_cursor(uint64_t last_serial, pf_cursor_shape &out_cursor, uint8_t *out_rgba,
                          size_t out_rgba_cap) override
    {
        return client_->poll_cursor(last_serial, out_cursor, out_rgba, out_rgba_cap);
    }

    pf_result get_displays(pf_display_info *out_displays, uint32_t max_displays, uint32_t &out_count,
                           uint32_t &out_active_index) const override
    {
        return client_->get_displays(out_displays, max_displays, out_count, out_active_index);
    }

    pf_result select_display(uint32_t display_index) override { return client_->select_display(display_index); }

    pf_result select_format(pf_codec codec, bool chroma_444) override
    {
        return client_->select_format(codec, chroma_444);
    }

    pf_result set_view_size(uint32_t width, uint32_t height) override
    {
        return client_->set_view_size(width, height);
    }

    pf_result set_bitrate(uint32_t bitrate_kbps, bool disable_abr) override
    {
        return client_->set_bitrate(bitrate_kbps, disable_abr);
    }

    pf_result get_display_modes(pf_display_mode *out_modes, uint32_t max_modes, uint32_t &out_count,
                                uint32_t &out_modified, uint32_t &out_orig_width,
                                uint32_t &out_orig_height) const override
    {
        return client_->get_display_modes(out_modes, max_modes, out_count, out_modified, out_orig_width,
                                          out_orig_height);
    }

    pf_result set_display_mode(uint32_t width, uint32_t height, uint32_t refresh_hz) override
    {
        return client_->set_display_mode(width, height, refresh_hz);
    }

    pf_result unlock_remote(pf_unlock_kind kind, const char *secret_utf8, size_t byte_len, bool send_sas) override
    {
        return client_->unlock_remote(kind, secret_utf8, byte_len, send_sas);
    }

    pf_result send_clipboard_text(const char *utf8_text, size_t byte_len) override
    {
        return client_->send_clipboard_text(utf8_text, byte_len);
    }

    pf_result poll_clipboard_text(uint64_t last_serial, uint64_t &out_serial, char *out_utf8, size_t capacity,
                                  size_t &out_byte_len) override
    {
        return client_->poll_clipboard_text(last_serial, out_serial, out_utf8, capacity, out_byte_len);
    }

    pf_result set_privacy_screen(bool enabled) override
    {
        return client_->set_privacy_screen(enabled);
    }

    pf_result send_dropped_paths(const std::vector<std::string> &utf8_paths) override
    {
        return client_->send_dropped_paths(utf8_paths);
    }

    pf_result agent_send(uint32_t kind, const uint8_t *data, size_t size) override
    {
        return client_->agent_send(kind, data, size);
    }

    pf_result agent_recv(uint32_t &out_kind, uint8_t *out_buf, size_t capacity, size_t &out_size) override
    {
        return client_->agent_recv(out_kind, out_buf, capacity, out_size);
    }

    void stats(pf_session_stats &out) const override { client_->stats(out); }

    const std::string &last_error() const override { return host_failed_ ? host_error_ : client_->last_error(); }

private:
    // 声明顺序决定析构顺序：先停控制端，再停被控端。
    std::unique_ptr<Host> host_;
    std::unique_ptr<Session> client_;
    bool host_failed_ = false;
    std::string host_error_;
};
#endif

} // namespace

pf_result create_session(const pf_session_config &config, std::unique_ptr<Session> &session, std::string &error)
{
#if defined(_WIN32)
    if (config.loopback != 0) {
        auto loopback = std::make_unique<LoopbackSession>();
        const pf_result result = loopback->init(config, error);
        if (result != PF_OK) {
            return result;
        }
        session = std::move(loopback);
        return PF_OK;
    }
#else
    if (config.loopback != 0) {
        error = "loopback mode is only supported on Windows";
        return PF_ERR_UNSUPPORTED;
    }
#endif

    RemoteConnectParams params;
    const bool has_server = (config.server_address != nullptr && config.server_address[0] != '\0');
    const std::string host_str = config.host != nullptr ? config.host : "";
    const std::string id_str = config.device_id != nullptr ? config.device_id : "";
    const bool host_is_device_id = !host_str.empty() && net::is_valid_device_id(host_str);

    if (has_server && (host_str.empty() || host_is_device_id)) {
        params.use_wan = true;
        params.server_address = config.server_address;
        params.server_key = config.server_key != nullptr ? config.server_key : "";
        params.force_relay = config.force_relay != 0;
        params.expected_device_id = !id_str.empty() ? id_str : host_str;
        if (!net::is_valid_device_id(params.expected_device_id)) {
            error = "valid 6..32 digit device_id is required when connecting via signaling server";
            return PF_ERR_INVALID_ARGUMENT;
        }
    } else {
        net::Endpoint peer;
        if (!net::resolve(host_str, PF_DEFAULT_PORT, peer, error)) {
            return PF_ERR_NOT_FOUND;
        }
        params.peer = peer;
        params.expected_device_id = id_str;
    }

    params.disable_abr = config.disable_abr != 0;
    params.access_code = config.access_code != nullptr ? config.access_code : "";
    params.expected_cert_fingerprint = config.cert_fingerprint != nullptr ? config.cert_fingerprint : "";
    params.preferred_codec = config.codec;
    params.preferred_chroma = config.chroma;
    params.preferred_bitrate_kbps = config.bitrate_kbps;
    params.initial_view_width = config.view_width;
    params.initial_view_height = config.view_height;
    params.enable_clipboard = (config.disable_clipboard == 0);
    params.attach_system_clipboard = (config.disable_clipboard == 0);
    params.disable_audio = (config.disable_audio != 0);

    auto remote = std::make_unique<RemoteSession>();
#if defined(_WIN32)
    void *platform_handle = config.d3d11_device;
#elif defined(__ANDROID__)
    void *platform_handle = config.native_window;
#else
    void *platform_handle = nullptr;
#endif
    const pf_result result = remote->init(platform_handle, std::move(params), error);
    if (result != PF_OK) {
        return result;
    }
    session = std::move(remote);
    return PF_OK;
}

#if defined(_WIN32)
pf_result can_decode_d3d11(void *d3d11_device, pf_codec codec, pf_chroma chroma)
{
    if (d3d11_device == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    ComPtr<ID3D11Device> device(static_cast<ID3D11Device *>(d3d11_device));
    const uint32_t mask = probe_hw_decoder_codecs(device, chroma != PF_CHROMA_420);
    if (mask == 0) {
        return PF_ERR_UNSUPPORTED;
    }
    uint32_t required_bits = 0;
    if (chroma == PF_CHROMA_420) {
        required_bits = (codec != 0) ? net::codec_to_bit(codec) : net::kCodecMask420;
    } else {
        required_bits = (codec != 0) ? net::codec_to_bit_444(codec) : net::kCodecMask444;
    }
    return (mask & required_bits) != 0 ? PF_OK : PF_ERR_UNSUPPORTED;
}
#endif

} // namespace pf
