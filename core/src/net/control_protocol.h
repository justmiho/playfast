// QUIC 控制面（Stream 0）的二进制消息格式与硬件编解码能力协商。
// 纯逻辑：不碰 socket、不碰 QUIC 库，方便单元测试。
//
// 帧格式（多字节均为网络字节序 / 大端）：
//   偏移  长度  含义
//   0     1     ControlMessageType
//   1     1     flags（低 4 位为 payload_len 的高 4 位 bit[19:16]，高 4 位保留填 0；len <= 65535 时为 0 保持兼容）
//   2     2     payload_len 低 16 位（总长 20-bit，最大 kMaxControlPayload）
//   4     len   负载
#pragma once

#include "playfast/core.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace pf::net {

constexpr uint16_t kControlProtocolVersion = 2;
constexpr size_t kControlFrameHeaderSize = 4;
constexpr size_t kMaxControlPayload = 266240; // 260 KiB（完整容纳 256x256 未压缩 RGBA32 光标或 256 KiB 剪贴板文本 + 协议头）
constexpr size_t kMaxClipboardBytes = 256 * 1024;
constexpr size_t kMaxClipboardPngBytes = 32u * 1024u * 1024u; // 32 MiB
constexpr size_t kMaxFileManifestEntries = 512;
constexpr size_t kMaxFileRelPathBytes = 512;
constexpr size_t kMaxDisplayCount = 32;
constexpr size_t kMaxDisplayModeCount = 64;

// 硬件编解码能力位掩码（两端各自按本机硬编 / 硬解能力填写，绝不含软编软解）。
// 低 3 位为默认 YUV 4:2:0 能力，bit[5:3] 为硬件 YUV 4:4:4 能力。
constexpr uint32_t kCodecBitH264 = 1u << 0;
constexpr uint32_t kCodecBitHevc = 1u << 1;
constexpr uint32_t kCodecBitAv1 = 1u << 2;
constexpr uint32_t kCodecBitH264_444 = 1u << 3;
constexpr uint32_t kCodecBitHevc_444 = 1u << 4;
constexpr uint32_t kCodecBitAv1_444 = 1u << 5;
constexpr uint32_t kCodecMask420 = kCodecBitH264 | kCodecBitHevc | kCodecBitAv1;
constexpr uint32_t kCodecMask444 = kCodecBitH264_444 | kCodecBitHevc_444 | kCodecBitAv1_444;
constexpr uint32_t kCodecMaskAll = kCodecMask420 | kCodecMask444;

static_assert(kCodecBitH264 == PF_FORMAT_BIT_H264 && kCodecBitHevc == PF_FORMAT_BIT_HEVC
                  && kCodecBitAv1 == PF_FORMAT_BIT_AV1 && kCodecBitH264_444 == PF_FORMAT_BIT_H264_444
                  && kCodecBitHevc_444 == PF_FORMAT_BIT_HEVC_444 && kCodecBitAv1_444 == PF_FORMAT_BIT_AV1_444,
              "control protocol codec bits must match core.h PF_FORMAT_BIT_*");

uint32_t codec_to_bit(pf_codec codec);
uint32_t codec_to_bit_444(pf_codec codec);
uint32_t effective_host_codec_mask(uint32_t host_codec_mask, pf_codec host_pinned, pf_chroma host_chroma);
const char *codec_name(pf_codec codec);
const char *chroma_name(pf_chroma chroma);
std::string format_name(pf_codec codec, bool chroma_444);
std::string codec_mask_to_string(uint32_t mask);

struct NegotiatedStreamFormat {
    pf_codec codec = static_cast<pf_codec>(0);
    bool chroma_444 = false;
};

// 两端硬件能力协商（仅 4:2:0 位）：
//   - 默认按 AV1 > HEVC > H.264 取交集；
//   - host_pinned 非 0 表示被控端强制锁定某一 codec；
//   - client_preferred 非 0 表示控制端显式指定某一 codec；
//   - 交集为空或显式指定不被双方共同支持时返回 (pf_codec)0（绝不退回软编软解）。
pf_codec negotiate_codec(uint32_t host_mask, uint32_t client_mask, pf_codec host_pinned, pf_codec client_preferred);

// 两端硬件编解码 + 色度抽样联合协商：
//   - 默认（两端均为 PF_CHROMA_420）走硬件 4:2:0（AV1 > HEVC > H.264）；
//   - 任一端请求 PF_CHROMA_444 时，优先在双方硬件 4:4:4 掩码交集中按 AV1 > HEVC > H.264 选取，
//     若无共同硬件 4:4:4 能力则自动回退到硬件 4:2:0（绝不退回软编软解）；
//   - 任一端请求 PF_CHROMA_444_STRICT 时，强制要求双方共同支持硬件 4:4:4，否则返回 codec=0。
NegotiatedStreamFormat negotiate_stream_format(uint32_t host_mask, uint32_t client_mask, pf_codec host_pinned,
                                               pf_chroma host_chroma, pf_codec client_preferred,
                                               pf_chroma client_chroma);

struct EncodeDimensions {
    uint32_t width = 0;
    uint32_t height = 0;
};

// 根据被控端采集屏幕的物理分辨率 (capture_w, capture_h) 与控制端显示视口物理像素大小 (view_w, view_h)，
// 计算保持原屏幕宽高比的目标编码分辨率：
//   - view_w == 0 或 view_h == 0 时不限制，返回 (capture_w, capture_h)；
//   - 控制端显示区域大于或等于被控端物理分辨率（或处于 0.5% DPI 取整误差以内）时，封顶于 (capture_w, capture_h)；
//   - 控制端显示区域小于被控端物理分辨率时，按等比适应尺寸缩小并对齐偶数像素，且保证短边不低于硬件安全下限 min_dim。
EncodeDimensions compute_target_encode_size(uint32_t capture_w, uint32_t capture_h, uint32_t view_w, uint32_t view_h,
                                            uint32_t min_dim = 256);

// 按编码分辨率相对物理采集分辨率的像素面积比（指数 0.75，兼顾小窗锐利边缘与动态带宽节省）缩放目标码率上限。
uint32_t scale_bitrate_for_resolution(uint32_t base_bitrate_kbps, uint32_t capture_w, uint32_t capture_h,
                                      uint32_t encode_w, uint32_t encode_h, uint32_t min_bitrate_kbps = 1500);

enum class ControlMessageType : uint8_t {
    auth_init = 1,
    auth_challenge = 2,
    auth_verify = 3,
    auth_result = 4,
    keepalive = 5,
    host_error = 6,
    cursor_shape = 7,
    input_state = 8,
    clipboard = 9,
    display_list = 10,
    select_display = 11,
    select_format = 12,
    stream_capabilities = 13,
    set_view_size = 14,
    agent_session = 15,
    set_bitrate = 16,
    display_modes = 17,
    set_display_mode = 18,
    lock_state = 19,
    unlock_request = 20,
    unlock_result = 21,
    set_privacy_screen = 22,
    privacy_state = 23,
    file_clipboard_manifest = 24,
    file_pull_request = 25,
};

enum class ClipboardFormat : uint8_t {
    utf8_text = 1,
};

enum class InputBlockReason : uint8_t {
    none = 0,
    local_user_active = 1,    // 被控端本地物理键鼠正在操作（默认 5 秒本地优先）
    view_only = 2,            // 被控端处于仅观看模式（未允许键鼠注入）
    uipi_elevated = 3,        // 被控端前台为管理员窗口或安全桌面，普通用户态进程受 UIPI 限制无法注入
    desktop_inaccessible = 4, // 被控端处于锁屏、屏保或 UAC 安全桌面，普通权限无法采集画面（需启用系统服务）
};

enum class AuthStatus : uint8_t {
    ok = 0,
    bad_version = 1,
    busy = 2,
    device_id_mismatch = 3,
    rate_limited = 4,
    no_common_codec = 5,
    invalid_message = 6,
    auth_failed = 7,
    device_error = 8,
};

pf_result auth_status_to_pf_result(AuthStatus status);
const char *auth_status_string(AuthStatus status);

struct AuthInitMsg {
    uint16_t control_version = kControlProtocolVersion;
    uint32_t client_codec_mask = 0;
    pf_codec preferred_codec = static_cast<pf_codec>(0);
    pf_chroma preferred_chroma = PF_CHROMA_420;
    bool use_owner_secret = false; // true = 同账号免配对直连（使用持久 owner_secret 执行 SPAKE2）
    uint32_t preferred_bitrate_kbps = 0;
    uint32_t media_client_id = 0;
    std::string expected_device_id; // 可空（局域网直连未指定 ID 时）
    std::array<uint8_t, 33> spake_pa{};
};

struct AuthChallengeMsg {
    AuthStatus status = AuthStatus::ok;
    uint32_t host_codec_mask = 0;
    pf_codec negotiated_codec = static_cast<pf_codec>(0);
    bool negotiated_chroma_444 = false;
    uint32_t negotiated_bitrate_kbps = 0;
    uint8_t reference_window = 1;
    bool can_recover = false;
    uint32_t stream_id = 0;
    std::string host_device_id;
    std::array<uint8_t, 33> spake_pb{};
    std::array<uint8_t, 32> confirm_host{};
    std::string reason; // status != ok 时的可读原因
};

struct AuthVerifyMsg {
    std::array<uint8_t, 32> confirm_client{};
};

struct AuthResultMsg {
    AuthStatus status = AuthStatus::ok;
    uint32_t stream_id = 0;
    pf_codec negotiated_codec = static_cast<pf_codec>(0);
    bool negotiated_chroma_444 = false;
    std::string reason;
    std::string host_name;     // status == ok 时的被控端主机名（UTF-8，可选，向下兼容）
    std::string host_platform; // status == ok 时的被控端系统平台（windows/macos/android/ios，可选，向下兼容）
};

struct HostErrorMsg {
    int32_t error_code = PF_ERR_DEVICE;
    std::string reason;
};

struct CursorShapeMsg {
    bool visible = true;
    bool relative_mode = false;
    bool has_image = false;
    bool rle_compressed = false;
    uint64_t shape_hash = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t hotspot_x = 0;
    uint16_t hotspot_y = 0;
    std::vector<uint8_t> pixel_data; // has_image 为 true 时：RLE 压缩字节或原始 RGBA32 字节
};

struct InputStateMsg {
    bool remote_blocked = false;
    InputBlockReason reason = InputBlockReason::none;
    uint32_t remaining_ms = 0; // local_user_active 时为剩余屏蔽毫秒数；其余为 0
};

struct ClipboardMsg {
    ClipboardFormat format = ClipboardFormat::utf8_text;
    std::string text; // UTF-8 文本，最大 kMaxClipboardBytes 字节
};

struct DisplayItem {
    uint32_t index = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool primary = false;
    std::string name;
};

struct DisplayListMsg {
    uint32_t active_index = 0;
    std::vector<DisplayItem> displays;
};

struct SelectDisplayMsg {
    uint32_t display_index = 0;
};

struct SelectFormatMsg {
    pf_codec codec = static_cast<pf_codec>(0);
    bool chroma_444 = false;
};

struct StreamCapabilitiesMsg {
    uint32_t host_codec_mask = 0;
    pf_codec active_codec = static_cast<pf_codec>(0);
    bool active_chroma_444 = false;
};

struct SetViewSizeMsg {
    uint32_t width = 0;  // 控制端显示视口物理像素宽；0 表示不限制（使用被控端物理分辨率）
    uint32_t height = 0; // 控制端显示视口物理像素高；0 表示不限制
};

struct SetBitrateMsg {
    uint32_t bitrate_kbps = 0; // 0 表示恢复默认；非 0 为目标/上限码率（kbps）
    bool disable_abr = false;  // false = ABR 自适应上限，true = 固定码率
};

struct DisplayModeItem {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refresh_hz = 0;
};

struct DisplayModesMsg {
    uint32_t display_index = 0;
    uint32_t current_width = 0;
    uint32_t current_height = 0;
    uint32_t current_refresh_hz = 0;
    uint32_t original_width = 0;
    uint32_t original_height = 0;
    bool modified = false;
    std::vector<DisplayModeItem> modes;
};

struct SetDisplayModeMsg {
    uint32_t width = 0;      // width == 0 && height == 0 表示恢复连接前原始物理分辨率
    uint32_t height = 0;
    uint32_t refresh_hz = 0; // 0 表示由被控端挑选该分辨率下最高刷新率
};

struct LockStateMsg {
    bool locked = false;
    bool can_unlock = false;
};

struct UnlockRequestMsg {
    pf_unlock_kind kind = PF_UNLOCK_PASSWORD;
    bool send_sas = false;
    std::string secret_utf8; // 使用后由调用方立刻 OPENSSL_cleanse 擦除
    uint32_t request_id = 0; // 可选 trailing u32（旧对端忽略）
};

struct UnlockResultMsg {
    pf_unlock_status status = PF_UNLOCK_STATUS_FAILED;
    std::string detail;
    uint32_t request_id = 0; // 可选 trailing u32，用于过滤过期回包
};

struct SetPrivacyScreenMsg {
    bool enabled = false;
};

struct PrivacyStateMsg {
    bool supported = false;
    bool enabled = false;
};

struct FileManifestEntry {
    bool is_dir = false;
    uint64_t size_bytes = 0;
    uint64_t mtime_unix_sec = 0;
    std::string rel_path_utf8; // 统一使用 '/' 分隔的相对路径，不含 '..' 与盘符
};

struct FileClipboardManifestMsg {
    uint64_t manifest_id = 0;
    std::vector<FileManifestEntry> entries;
};

struct FilePullRequestMsg {
    uint64_t request_id = 0;
    uint64_t manifest_id = 0;
    uint32_t entry_index = 0;
};

// QUIC 独立单向数据流（Bulk Unidirectional Stream）首部定义（不占用 Stream 0 控制流，零队头阻塞）。
enum class BulkStreamKind : uint8_t {
    clipboard_png = 1,
    dropped_file = 2,
    pulled_file = 3,
};

struct BulkStreamHeader {
    BulkStreamKind kind = BulkStreamKind::clipboard_png;
    // clipboard_png / dropped_file / pulled_file 通用净荷字节数
    uint64_t payload_bytes = 0;
    // dropped_file 专用字段
    uint64_t batch_id = 0;
    uint32_t file_index = 0;
    uint32_t batch_total_files = 0;
    uint64_t total_batch_bytes = 0;
    uint64_t mtime_unix_sec = 0;
    bool is_dir = false;
    std::string rel_path_utf8;
    // pulled_file 专用字段
    uint64_t request_id = 0;
    uint64_t manifest_id = 0;
    uint32_t entry_index = 0;
    uint8_t status = 0; // 0 = ok, 1 = error / not found / denied
};

enum class BulkHeaderParseResult : uint8_t {
    need_more = 0,
    ok = 1,
    invalid = 2,
};

std::vector<uint8_t> encode_auth_init(const AuthInitMsg &msg);
bool decode_auth_init(const uint8_t *payload, size_t len, AuthInitMsg &out);

std::vector<uint8_t> encode_auth_challenge(const AuthChallengeMsg &msg);
bool decode_auth_challenge(const uint8_t *payload, size_t len, AuthChallengeMsg &out);

std::vector<uint8_t> encode_auth_verify(const AuthVerifyMsg &msg);
bool decode_auth_verify(const uint8_t *payload, size_t len, AuthVerifyMsg &out);

std::vector<uint8_t> encode_auth_result(const AuthResultMsg &msg);
bool decode_auth_result(const uint8_t *payload, size_t len, AuthResultMsg &out);

std::vector<uint8_t> encode_keepalive(uint64_t seq);
bool decode_keepalive(const uint8_t *payload, size_t len, uint64_t &seq);

std::vector<uint8_t> encode_host_error(const HostErrorMsg &msg);
bool decode_host_error(const uint8_t *payload, size_t len, HostErrorMsg &out);

std::vector<uint8_t> encode_cursor_shape(const CursorShapeMsg &msg);
bool decode_cursor_shape(const uint8_t *payload, size_t len, CursorShapeMsg &out);

std::vector<uint8_t> encode_input_state(const InputStateMsg &msg);
bool decode_input_state(const uint8_t *payload, size_t len, InputStateMsg &out);

std::vector<uint8_t> encode_clipboard(const ClipboardMsg &msg);
bool decode_clipboard(const uint8_t *payload, size_t len, ClipboardMsg &out);

std::vector<uint8_t> encode_display_list(const DisplayListMsg &msg);
bool decode_display_list(const uint8_t *payload, size_t len, DisplayListMsg &out);

std::vector<uint8_t> encode_select_display(const SelectDisplayMsg &msg);
bool decode_select_display(const uint8_t *payload, size_t len, SelectDisplayMsg &out);

std::vector<uint8_t> encode_select_format(const SelectFormatMsg &msg);
bool decode_select_format(const uint8_t *payload, size_t len, SelectFormatMsg &out);

std::vector<uint8_t> encode_stream_capabilities(const StreamCapabilitiesMsg &msg);
bool decode_stream_capabilities(const uint8_t *payload, size_t len, StreamCapabilitiesMsg &out);

std::vector<uint8_t> encode_set_view_size(const SetViewSizeMsg &msg);
bool decode_set_view_size(const uint8_t *payload, size_t len, SetViewSizeMsg &out);
std::vector<uint8_t> encode_set_bitrate(const SetBitrateMsg &msg);
bool decode_set_bitrate(const uint8_t *payload, size_t len, SetBitrateMsg &out);
std::vector<uint8_t> encode_display_modes(const DisplayModesMsg &msg);
bool decode_display_modes(const uint8_t *payload, size_t len, DisplayModesMsg &out);
std::vector<uint8_t> encode_set_display_mode(const SetDisplayModeMsg &msg);
bool decode_set_display_mode(const uint8_t *payload, size_t len, SetDisplayModeMsg &out);
std::vector<uint8_t> encode_lock_state(const LockStateMsg &msg);
bool decode_lock_state(const uint8_t *payload, size_t len, LockStateMsg &out);
std::vector<uint8_t> encode_unlock_request(const UnlockRequestMsg &msg);
bool decode_unlock_request(const uint8_t *payload, size_t len, UnlockRequestMsg &out);
std::vector<uint8_t> encode_unlock_result(const UnlockResultMsg &msg);
bool decode_unlock_result(const uint8_t *payload, size_t len, UnlockResultMsg &out);
std::vector<uint8_t> encode_agent_session(const uint8_t *payload, size_t len);
std::vector<uint8_t> encode_set_privacy_screen(const SetPrivacyScreenMsg &msg);
bool decode_set_privacy_screen(const uint8_t *payload, size_t len, SetPrivacyScreenMsg &out);
std::vector<uint8_t> encode_privacy_state(const PrivacyStateMsg &msg);
bool decode_privacy_state(const uint8_t *payload, size_t len, PrivacyStateMsg &out);
std::vector<uint8_t> encode_file_clipboard_manifest(const FileClipboardManifestMsg &msg);
bool decode_file_clipboard_manifest(const uint8_t *payload, size_t len, FileClipboardManifestMsg &out);
std::vector<uint8_t> encode_file_pull_request(const FilePullRequestMsg &msg);
bool decode_file_pull_request(const uint8_t *payload, size_t len, FilePullRequestMsg &out);

bool is_safe_relative_transfer_path(const std::string &rel_path_utf8);
std::vector<uint8_t> encode_bulk_clipboard_png_header(uint64_t png_bytes);
std::vector<uint8_t> encode_bulk_dropped_file_header(const BulkStreamHeader &hdr);
std::vector<uint8_t> encode_bulk_pulled_file_header(const BulkStreamHeader &hdr);
BulkHeaderParseResult decode_bulk_stream_header(const uint8_t *data, size_t len, BulkStreamHeader &out,
                                                size_t &consumed_bytes);

// 多路 QUIC 单向大容量数据流（Bulk Unidirectional Stream）接收解复用器：
// 自动处理任意分片拆包下的首部解析、最大首部长度保护与流异常中止清理。
class InboundBulkStreamDemux {
public:
    using HeaderCallback = std::function<bool(int64_t stream_id, const BulkStreamHeader &hdr)>;
    using PayloadCallback =
        std::function<void(int64_t stream_id, const BulkStreamHeader &hdr, const uint8_t *data, size_t len, bool fin)>;
    using AbortedCallback = std::function<void(int64_t stream_id)>;

    void on_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin, const HeaderCallback &on_header,
                 const PayloadCallback &on_payload);
    void on_closed(int64_t stream_id, bool aborted, const AbortedCallback &on_aborted);
    void clear();

private:
    static constexpr size_t kMaxHeaderBufferBytes = 2048;
    struct StreamSlot {
        bool header_parsed = false;
        bool discard = false;
        BulkStreamHeader header{};
        std::vector<uint8_t> header_buf;
    };
    std::map<int64_t, StreamSlot> streams_;
};

// 流式帧解码器：应对 QUIC stream 任意拆包/粘包。
struct DecodedControlFrame {
    ControlMessageType type = ControlMessageType::keepalive;
    uint8_t flags = 0;
    std::vector<uint8_t> payload;
};

class ControlFrameDecoder {
public:
    // 喂入从 QUIC 流读出的字节。超过上限时返回 false。
    bool feed(const uint8_t *data, size_t len);
    // 取下一条完整消息。返回 true 表示读到一条；格式非法时设置 protocol_error = true 并返回 false。
    bool next(DecodedControlFrame &out, bool &protocol_error);
    void clear() { buffer_.clear(); }

private:
    static constexpr size_t kMaxBufferedBytes = 512 * 1024;
    std::vector<uint8_t> buffer_;
};

} // namespace pf::net
