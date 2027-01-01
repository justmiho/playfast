// 基于 ngtcp2 1.17.0 + OpenSSL 3.6.0（ngtcp2_crypto_ossl）的 QUIC 控制面状态机。
//
// 特点：
//   - 不碰 socket、不建线程：收到的 QUIC 包由调用方喂入，生成的 QUIC 包通过 SendDatagram 回调发出，
//     从而按 RFC 9443 与自研 UDP 媒体面共用同一个 UDP 端口（grease_quic_bit = 0，max_datagram_frame_size = 0）。
//   - 认证：TLS 1.3（ALPN "playfast/1"）+ 可选证书指纹钉扎 + 通道绑定 RFC 9382 SPAKE2（P-256）。
//   - 能力协商：双方交换硬件编解码能力掩码，默认按 AV1 > HEVC > H.264 取交集，绝不退回软解。
//   - 密钥导出：握手并认证通过后导出双向 32 字节媒体会话密钥，供 M2 第 6 步媒体 AEAD 加密直接使用。
#pragma once

#include "control_protocol.h"
#include "identity.h"
#include "udp_socket.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace pf::net {

// 按 RFC 9443 判断首字节是否属于 QUIC 包（64..127 短头，192..255 长头），与媒体包 128..191 零重叠。
inline bool is_quic_packet(const uint8_t *data, size_t size)
{
    if (size == 0 || data == nullptr) {
        return false;
    }
    const uint8_t first = data[0];
    return (first >= 64 && first <= 127) || first >= 192;
}

using SendDatagramFn = std::function<void(const Endpoint &to, const uint8_t *data, size_t size)>;
using BulkChunkPullFn = std::function<bool(std::vector<uint8_t> &out_chunk, bool &out_eof)>;
using BulkStreamDataFn = std::function<void(int64_t stream_id, const uint8_t *data, size_t len, bool fin)>;
using BulkStreamClosedFn = std::function<void(int64_t stream_id, bool aborted)>;

// 从 TLS 1.3 exporter + SPAKE2 会话密钥派生的双向媒体会话密钥（M2 第 6 步 AEAD 直接使用）。
struct MediaSessionKeys {
    std::array<uint8_t, 32> host_to_client{};
    std::array<uint8_t, 32> client_to_host{};
};

struct QuicClientConfig {
    Endpoint local{};
    Endpoint remote{};
    std::string access_code;
    std::string expected_device_id;      // 可空
    std::string expected_cert_fingerprint; // 可空（64 位十六进制）
    uint32_t client_codec_mask = 0;
    pf_codec preferred_codec = static_cast<pf_codec>(0); // 0 = 自动协商
    pf_chroma preferred_chroma = PF_CHROMA_420;
    uint32_t preferred_bitrate_kbps = 0;                 // 0 = 用被控端默认
    uint32_t initial_view_width = 0;                     // 非 0 时握手验证阶段即附带初始显示视口像素宽高
    uint32_t initial_view_height = 0;
    uint32_t media_client_id = 0;
    uint64_t handshake_timeout_ms = 5000;
    // 已认证后由 QUIC 控制流收到的可选实时通知回调。
    std::function<void(const CursorShapeMsg &msg)> on_cursor_shape;
    std::function<void(const InputStateMsg &msg)> on_input_state;
    std::function<void(const ClipboardMsg &msg)> on_clipboard;
    std::function<void(const DisplayListMsg &msg)> on_display_list;
    std::function<void(const StreamCapabilitiesMsg &msg)> on_stream_capabilities;
    std::function<void(const DisplayModesMsg &msg)> on_display_modes;
    std::function<void(const LockStateMsg &msg)> on_lock_state;
    std::function<void(const UnlockResultMsg &msg)> on_unlock_result;
    std::function<void(const PrivacyStateMsg &msg)> on_privacy_state;
    std::function<void(const FileClipboardManifestMsg &msg)> on_file_clipboard_manifest;
    std::function<void(const FilePullRequestMsg &msg)> on_file_pull_request;
    std::function<void(std::vector<uint8_t> payload)> on_agent_message;
    BulkStreamDataFn on_bulk_stream_data;
    BulkStreamClosedFn on_bulk_stream_closed;
};

struct QuicClientSessionInfo {
    uint32_t stream_id = 0;
    uint32_t host_codec_mask = 0;
    pf_codec negotiated_codec = static_cast<pf_codec>(0);
    bool negotiated_chroma_444 = false;
    uint32_t negotiated_bitrate_kbps = 0;
    uint8_t reference_window = 1;
    bool can_recover = false;
    std::string host_device_id;
    std::string host_name;
    std::string host_platform;
    std::string peer_cert_fingerprint;
    MediaSessionKeys media_keys;
};

class QuicControlClient {
public:
    enum class State {
        idle,
        connecting,
        authenticating,
        authenticated,
        closed,
        failed,
    };

    QuicControlClient();
    ~QuicControlClient();
    QuicControlClient(const QuicControlClient &) = delete;
    QuicControlClient &operator=(const QuicControlClient &) = delete;

    // 启动 QUIC 握手并立即发出首个 Initial 包。now_ns 为单调时钟纳秒。
    bool start(const QuicClientConfig &config, uint64_t now_ns, const SendDatagramFn &send, std::string &error);

    // 喂入从共享 UDP socket 收到的 QUIC 数据报。
    void on_packet(const Endpoint &from, const uint8_t *data, size_t size, uint64_t now_ns, const SendDatagramFn &send);

    // 定期驱动定时器、重传和保活。
    void tick(uint64_t now_ns, const SendDatagramFn &send);

    // 下次需要调用 tick() 的时间（纳秒）；UINT64_MAX 表示无定时器。
    uint64_t next_expiry_ns() const;

    // 优雅关闭：立刻发出 QUIC CONNECTION_CLOSE，让被控端无需等超时即停采停编。
    void close(uint64_t now_ns, const SendDatagramFn &send);

    // 已认证期间通过 QUIC 控制流发送双向文本剪贴板更新、切屏请求或切换画面编码格式请求。
    bool send_clipboard(const ClipboardMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_select_display(const SelectDisplayMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_select_format(const SelectFormatMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_set_view_size(const SetViewSizeMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_set_bitrate(const SetBitrateMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_set_display_mode(const SetDisplayModeMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_unlock_request(const UnlockRequestMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_set_privacy_screen(const SetPrivacyScreenMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_file_clipboard_manifest(const FileClipboardManifestMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_file_pull_request(const FilePullRequestMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_agent_message(const uint8_t *payload, size_t len, uint64_t now_ns, const SendDatagramFn &send);
    bool can_open_bulk_uni_stream() const;
    int64_t open_bulk_uni_stream(BulkChunkPullFn pull_fn, uint64_t now_ns, const SendDatagramFn &send);
    void cancel_bulk_uni_stream(int64_t stream_id, uint64_t now_ns, const SendDatagramFn &send);
    bool has_pending_tx() const;

    State state() const;
    pf_result error_result() const;
    const std::string &error_message() const;
    bool auth_rejected() const; // 明确被对端拒绝（校验码错、忙碌、无共同硬件 codec、主机设备出错），不应盲目重连
    const QuicClientSessionInfo &session_info() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct QuicHostConfig {
    Endpoint local{};
    HostIdentity identity;
    std::string host_name;     // 认证通过后回传给控制端的本机主机名（UTF-8）
    std::string host_platform; // 认证通过后回传给控制端的本机系统平台（windows/macos/android/ios）
    uint32_t host_codec_mask = 0;
    pf_codec pinned_codec = static_cast<pf_codec>(0); // 0 = 开放本机全部可用硬编，与对端自动协商
    pf_chroma host_chroma = PF_CHROMA_420;
    uint32_t default_bitrate_kbps = 20000;
    uint8_t reference_window = 1;
    bool can_recover = false;
    bool restrict_addr = false;
    uint32_t allow_addr = 0; // 网络字节序 IPv4
};

struct AuthenticatedPeer {
    Endpoint endpoint{};
    uint32_t media_client_id = 0;
    uint32_t stream_id = 0;
    uint32_t client_codec_mask = 0;
    pf_codec preferred_codec = static_cast<pf_codec>(0);
    pf_chroma preferred_chroma = PF_CHROMA_420;
    pf_codec negotiated_codec = static_cast<pf_codec>(0);
    bool negotiated_chroma_444 = false;
    uint32_t negotiated_bitrate_kbps = 0;
    MediaSessionKeys media_keys;
};

struct QuicHostCallbacks {
    std::function<bool(const Endpoint &peer)> peer_current;
    std::function<void()> on_prepare_capabilities;
    std::function<void(const AuthenticatedPeer &peer)> on_authenticated;
    std::function<void(const std::string &reason)> on_disconnected;
    std::function<void(const Endpoint &from, const std::string &reason)> on_rejected;
    std::function<void(const ClipboardMsg &msg)> on_clipboard;
    std::function<void(const SelectDisplayMsg &msg)> on_select_display;
    std::function<void(const SelectFormatMsg &msg)> on_select_format;
    std::function<void(const SetViewSizeMsg &msg)> on_set_view_size;
    std::function<void(const SetBitrateMsg &msg)> on_set_bitrate;
    std::function<void(const SetDisplayModeMsg &msg)> on_set_display_mode;
    std::function<void(UnlockRequestMsg &&msg)> on_unlock_request;
    std::function<void(const SetPrivacyScreenMsg &msg)> on_set_privacy_screen;
    std::function<void(const FileClipboardManifestMsg &msg)> on_file_clipboard_manifest;
    std::function<void(const FilePullRequestMsg &msg)> on_file_pull_request;
    std::function<void(std::vector<uint8_t> payload)> on_agent_message;
    BulkStreamDataFn on_bulk_stream_data;
    BulkStreamClosedFn on_bulk_stream_closed;
};

class QuicControlHost {
public:
    QuicControlHost();
    ~QuicControlHost();
    QuicControlHost(const QuicControlHost &) = delete;
    QuicControlHost &operator=(const QuicControlHost &) = delete;

    bool start(const QuicHostConfig &config, QuicHostCallbacks callbacks, std::string &error);

    // 喂入从共享 UDP socket 收到的 QUIC 数据报。
    void on_packet(const Endpoint &from, const uint8_t *data, size_t size, uint64_t now_ns, const SendDatagramFn &send);

    // 驱动所有在途连接和活跃连接的定时器。
    void tick(uint64_t now_ns, const SendDatagramFn &send);

    // 下次需要调用 tick() 的时间（纳秒）。
    uint64_t next_expiry_ns() const;

    // 采编链路发生不可恢复错误时立刻通过控制流通知已认证的控制端并关闭控制连接。
    void notify_host_error(pf_result code, const std::string &reason, uint64_t now_ns, const SendDatagramFn &send);

    // 通过有序可靠的 QUIC 控制流向当前已认证控制端推送远端光标形状或可见性更新。
    bool send_cursor_shape(const CursorShapeMsg &msg, uint64_t now_ns, const SendDatagramFn &send);

    // 通过有序可靠的 QUIC 控制流向当前已认证控制端同步远端键鼠控制权状态（如被控端本地优先 5 秒屏蔽）。
    bool send_input_state(const InputStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send);

    // 通过有序可靠的 QUIC 控制流向当前已认证控制端推送本机剪贴板文本、显示器列表或编码能力/格式状态。
    bool send_clipboard(const ClipboardMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_display_list(const DisplayListMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_display_modes(const DisplayModesMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_lock_state(const LockStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_unlock_result(const UnlockResultMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_privacy_state(const PrivacyStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_file_clipboard_manifest(const FileClipboardManifestMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_file_pull_request(const FilePullRequestMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_stream_capabilities(const StreamCapabilitiesMsg &msg, uint64_t now_ns, const SendDatagramFn &send);
    bool send_agent_message(const uint8_t *payload, size_t len, uint64_t now_ns, const SendDatagramFn &send);
    bool can_open_bulk_uni_stream() const;
    int64_t open_bulk_uni_stream(BulkChunkPullFn pull_fn, uint64_t now_ns, const SendDatagramFn &send);
    void cancel_bulk_uni_stream(int64_t stream_id, uint64_t now_ns, const SendDatagramFn &send);
    bool has_pending_tx() const;

    // 被控端退出时向活跃控制端发 CONNECTION_CLOSE。
    void shutdown(uint64_t now_ns, const SendDatagramFn &send);

    // 媒体面心跳超时或需要主动踢掉当前活跃控制端时调用。
    void drop_active_client(const std::string &reason, uint64_t now_ns, const SendDatagramFn &send);

    bool has_active_client() const;
    const AuthenticatedPeer *active_client() const;

    // 当被控端在启动后动态更新了参考帧能力或硬编掩码时同步给后续握手。
    void update_host_capabilities(uint32_t host_codec_mask, uint8_t reference_window, bool can_recover);

    // 当信令服务器因 9 位设备 ID 碰撞重分配了新 ID 时同步更新控制面握手身份。
    void update_host_device_id(const std::string &new_device_id);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pf::net
