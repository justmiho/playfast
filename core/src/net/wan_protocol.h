// M5 公网穿透、4 字节零拷贝裸 UDP 中继与防探测信令协议（跨平台纯逻辑 + OpenSSL::Crypto，不依赖 OS socket / GUI / D3D11）。
//
// RFC 9443 单 UDP 端口首字节分流约定（与 QUIC 64..127/192..255 及媒体 AEAD 0xA0 零重叠）：
//   0x08  RelayData C2H（4 字节头：[0x08][gen6:6b | slot_idx:18b] + 内层原包）
//   0x09  RelayData H2C（4 字节头：[0x09][gen6:6b | slot_idx:18b] + 内层原包）
//   0x0A  RelayBind    （28 字节：中继槽位端点鉴权绑定 / NAT 端口漂移更新）
//   0x0B  RelayBindAck （12 字节：绑定确认 + 服务端单会话限速通告）
//   0x0C  PunchProbe   （28 字节：端到端 P2P 候选打洞探测）
//   0x0D  PunchAck     （28 字节：端到端 P2P 打洞可达确认与提名）
//   0x0E  SignalFrame  （1B 标记 + 12B Nonce + AES-256-GCM 密文[15B 内层头 + 载荷] + 16B Tag 黑洞门禁）
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct x509_st;

#ifndef PF_DEFAULT_SERVER_PORT
#  define PF_DEFAULT_SERVER_PORT 36881
#endif

namespace pf::net {

constexpr uint16_t kDefaultServerPort = static_cast<uint16_t>(PF_DEFAULT_SERVER_PORT);

// ---- 首字节标记 ----
constexpr uint8_t kWireRelayC2H = 0x08;
constexpr uint8_t kWireRelayH2C = 0x09;
constexpr uint8_t kWireRelayBind = 0x0A;
constexpr uint8_t kWireRelayBindAck = 0x0B;
constexpr uint8_t kWirePunchProbe = 0x0C;
constexpr uint8_t kWirePunchAck = 0x0D;
constexpr uint8_t kWireSignalFrame = 0x0E;

constexpr size_t kRelayHeaderSize = 4;
constexpr size_t kRelayBindSize = 28;
constexpr size_t kRelayBindAckSize = 12;
constexpr size_t kPunchPacketSize = 28;
constexpr size_t kSignalNonceSize = 12;                       // 96-bit CSPRNG AEAD nonce
constexpr size_t kSignalCredIdSize = 8;                       // SignalFrame v3 64-bit credential ID
constexpr size_t kSignalOuterAadSize = 1 + kSignalNonceSize;  // 1B marker (0x0E) + 12B nonce
constexpr size_t kSignalV3OuterAadSize = 1 + kSignalCredIdSize + kSignalNonceSize; // 21B AAD
constexpr size_t kSignalInnerHeaderSize = 15;                 // 密文内层头：ver(1) + op(1) + status(1) + req_id(4) + ts_ms(8)
constexpr size_t kSignalTagSize = 16;                         // 128-bit AES-256-GCM tag
constexpr size_t kSignalFrameOverhead = kSignalOuterAadSize + kSignalInnerHeaderSize + kSignalTagSize; // 44B
constexpr size_t kSignalV3FrameOverhead = kSignalV3OuterAadSize + kSignalInnerHeaderSize + kSignalTagSize; // 52B
constexpr size_t kMaxWanCandidates = 8;
constexpr size_t kP256UncompressedPubKeySize = 65;

constexpr uint32_t kSlotIndexBits = 18;
constexpr uint32_t kMaxSlotIndex = (1u << kSlotIndexBits) - 1u; // 262,143
constexpr uint8_t kMaxSlotGeneration = 63;                      // 1..63（0 保留表示无效）

inline constexpr bool is_relay_data_byte(uint8_t first)
{
    return first == kWireRelayC2H || first == kWireRelayH2C;
}

inline constexpr bool is_wan_control_byte(uint8_t first)
{
    return first >= kWireRelayBind && first <= kWireSignalFrame;
}

inline constexpr bool is_wan_packet_byte(uint8_t first)
{
    return first >= kWireRelayC2H && first <= kWireSignalFrame;
}

// 24-bit 槽位路由标识：高 6 bit 为代数（1..63），低 18 bit 为 Worker 定长数组下标。
inline constexpr uint32_t make_slot_token24(uint8_t gen6, uint32_t index18)
{
    return ((static_cast<uint32_t>(gen6) & 0x3Fu) << kSlotIndexBits) | (index18 & kMaxSlotIndex);
}

inline constexpr uint8_t slot_token_gen(uint32_t token24)
{
    return static_cast<uint8_t>((token24 >> kSlotIndexBits) & 0x3Fu);
}

inline constexpr uint32_t slot_token_index(uint32_t token24)
{
    return token24 & kMaxSlotIndex;
}

// 跨平台纯数值 IPv4 端点（网络字节序 / 大端），不依赖 Winsock / POSIX 头文件。
struct WireEndpoint {
    uint32_t addr_be = 0; // 网络字节序 IPv4
    uint16_t port_be = 0; // 网络字节序端口

    constexpr uint64_t key() const
    {
        return (static_cast<uint64_t>(addr_be) << 16) | static_cast<uint64_t>(port_be);
    }
    constexpr bool valid() const { return addr_be != 0 && port_be != 0; }
    constexpr bool operator==(const WireEndpoint &o) const
    {
        return addr_be == o.addr_be && port_be == o.port_be;
    }
    constexpr bool operator!=(const WireEndpoint &o) const { return !(*this == o); }
};

// 判断大端主机序 IPv4 数值（如 192.168.1.1 = 0xC0A80101）是否为可公网路由单播地址
// （排除 0/8、10/8、100.64/10 CGNAT、127/8、169.254/16、172.16/12、192.168/16、198.18/15 及组播/保留段）。
inline constexpr bool is_public_ipv4(uint32_t addr_be)
{
    const uint32_t a = (addr_be >> 24) & 0xFFu;
    const uint32_t b = (addr_be >> 16) & 0xFFu;
    if (a == 0u || a == 10u || a == 127u || a >= 224u) {
        return false;
    }
    if (a == 100u && (b & 0xC0u) == 64u) {
        return false;
    }
    if (a == 169u && b == 254u) {
        return false;
    }
    if (a == 172u && b >= 16u && b <= 31u) {
        return false;
    }
    if (a == 192u && b == 168u) {
        return false;
    }
    if (a == 198u && (b == 18u || b == 19u)) {
        return false;
    }
    return true;
}

std::string format_wire_endpoint(const WireEndpoint &ep);
bool parse_wire_ipv4_literal(std::string_view text, uint16_t default_port_host_order, WireEndpoint &out);

// 解析服务器配置字符串：支持独立 server_address + server_key，也支持 "<server_key>@<host[:port]>" 快捷格式。
bool parse_server_locator(std::string_view raw_server, std::string_view raw_key, uint16_t default_port,
                          std::string &out_host, uint16_t &out_port, std::string &out_key, std::string &error);

// 日志仅展示密钥的公开标识（如 "****(id=a1b2c3d4)"）。
std::string mask_server_key(std::string_view server_key);

// 从 server_key 派生客户端->服务端与服务端->客户端的信令门禁密钥（各 32 字节）。
struct ServerAuthKeys {
    uint64_t cred_id = 0; // 0 = v2 全局 server.key；非 0 = v3 按账号/设备签发的 pfc_ 信令凭据
    std::array<uint8_t, 32> client_to_server{};
    std::array<uint8_t, 32> server_to_client{};
    std::string key_id_hex; // 8 位十六进制公开摘要，仅用于启动日志核对密钥是否一致
};

bool parse_signal_credential_token(std::string_view token, uint64_t &out_cred_id, std::string &out_secret32);
std::string format_signal_credential_token(uint64_t cred_id, std::string_view secret32);
bool generate_signal_credential_secret(std::string &out_secret32);
bool derive_server_auth_keys(std::string_view server_key, ServerAuthKeys &out);

// 常量时间计算/校验 128-bit 截断 HMAC-SHA256。
void compute_hmac_sha256_128(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                             uint8_t out_mac[16]);
bool verify_hmac_sha256_128(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                            const uint8_t expected_mac[16]);
bool random_bytes_csprng(uint8_t *out, size_t len);

// ---- 1. 4 字节裸 UDP 中继头（0x08 / 0x09）----
inline void write_relay_header(uint8_t dir_byte, uint32_t slot_token24, uint8_t out[kRelayHeaderSize])
{
    out[0] = dir_byte;
    out[1] = static_cast<uint8_t>((slot_token24 >> 16) & 0xFFu);
    out[2] = static_cast<uint8_t>((slot_token24 >> 8) & 0xFFu);
    out[3] = static_cast<uint8_t>(slot_token24 & 0xFFu);
}

inline bool read_relay_header(const uint8_t *data, size_t size, uint8_t &dir_byte, uint32_t &slot_token24)
{
    if (data == nullptr || size <= kRelayHeaderSize || !is_relay_data_byte(data[0])) {
        return false;
    }
    dir_byte = data[0];
    slot_token24 = (static_cast<uint32_t>(data[1]) << 16) | (static_cast<uint32_t>(data[2]) << 8)
        | static_cast<uint32_t>(data[3]);
    return slot_token_gen(slot_token24) != 0;
}

// ---- 2. 中继槽位鉴权绑定（0x0A / 0x0B）----
enum class RelayRole : uint8_t {
    client = 0,
    host = 1,
};

enum class RelayBindStatus : uint8_t {
    ok = 0,
    expired_or_invalid = 1,
    auth_failed = 2,
};

struct RelayBindMsg {
    RelayRole role = RelayRole::client;
    uint16_t bind_seq = 1;
    uint32_t slot_token24 = 0;
    uint32_t timestamp_ms = 0;
};

struct RelayBindAckMsg {
    RelayBindStatus status = RelayBindStatus::ok;
    uint16_t bind_seq = 0;
    uint32_t slot_token24 = 0;
    bool peer_bound = false;
    uint32_t max_relay_kbps = 0;
};

void write_relay_bind(const RelayBindMsg &msg, const std::array<uint8_t, 16> &bind_key, uint8_t out[kRelayBindSize]);
bool parse_and_verify_relay_bind(const uint8_t *data, size_t size, const std::array<uint8_t, 16> &bind_key,
                                 RelayBindMsg &out);
// 仅提取槽位与角色（供 Relay Worker 先定位槽位取出 bind_key 再验签）。
bool peek_relay_bind_slot(const uint8_t *data, size_t size, RelayRole &out_role, uint32_t &out_slot_token24);

void write_relay_bind_ack(const RelayBindAckMsg &msg, uint8_t out[kRelayBindAckSize]);
bool parse_relay_bind_ack(const uint8_t *data, size_t size, RelayBindAckMsg &out);

// ---- 3. P2P 打洞探测包（0x0C / 0x0D）----
constexpr uint8_t kPunchFlagNominate = 0x01;
constexpr uint8_t kPunchFlagLan = 0x02;

struct PunchPacket {
    bool is_ack = false; // false = 0x0C PunchProbe, true = 0x0D PunchAck
    uint8_t flags = 0;
    uint16_t sequence = 0;
    int64_t sent_time_us = 0;
};

void write_punch_packet(const PunchPacket &pkt, const std::array<uint8_t, 16> &session_nonce,
                        uint8_t out[kPunchPacketSize]);
bool parse_and_verify_punch_packet(const uint8_t *data, size_t size, const std::array<uint8_t, 16> &session_nonce,
                                   PunchPacket &out);

// ---- 4. 信令协议帧（0x0E）----
constexpr uint8_t kSignalProtocolVersion = 2;
constexpr uint8_t kSignalProtocolVersionV3 = 3;

enum class SignalOp : uint8_t {
    host_hello = 1,
    server_challenge = 2,
    host_register = 3,
    host_register_ack = 4,
    host_heartbeat = 5,
    host_heartbeat_ack = 6,
    client_connect_req = 7,
    session_offer = 8,
    session_offer_ack = 9,
    connect_grant = 10,
};

enum class SignalStatus : uint8_t {
    ok = 0,
    id_reassigned = 1,
    offline = 2,
    busy = 3,
    invalid_argument = 4,
    rate_limited = 5,
    auth_failed = 6,
    internal_error = 7,
};

const char *signal_status_string(SignalStatus st);

struct SignalHeader {
    uint8_t version = kSignalProtocolVersion;
    SignalOp op = SignalOp::host_hello;
    SignalStatus status = SignalStatus::ok;
    uint32_t request_id = 0;
    uint64_t timestamp_ms = 0;
};

// 使用 server_key 方向密钥 + 每包 12B 随机 Nonce 派生子密钥做 AES-256-GCM 全帧认证加密（内层信令头与业务载荷均加密，外层仅露 0x0E + Nonce12 作 AAD）；
// open_* 在解析任何字段前先验签解密，失败立刻清零缓冲并返回 false（调用方 0 字节静默黑洞丢弃）。
std::vector<uint8_t> seal_signal_frame(const SignalHeader &hdr, const uint8_t *payload, size_t payload_len,
                                       const std::array<uint8_t, 32> &auth_key);
bool open_signal_frame(const uint8_t *datagram, size_t size, const std::array<uint8_t, 32> &auth_key,
                       SignalHeader &out_hdr, std::vector<uint8_t> &out_payload,
                       std::array<uint8_t, kSignalNonceSize> *out_nonce = nullptr);

// SignalFrame v3（按账号/设备签发的 pfc_ 独立凭据）：外层 [0x0E][cred_id:8B][nonce:12B] 作 21B AAD，失败 0 字节静默黑洞丢弃。
bool peek_signal_v3_cred_id(const uint8_t *datagram, size_t size, uint64_t &out_cred_id);
std::vector<uint8_t> seal_signal_frame_v3(uint64_t cred_id, const SignalHeader &hdr, const uint8_t *payload,
                                          size_t payload_len, const std::array<uint8_t, 32> &auth_key);
bool open_signal_frame_v3(const uint8_t *datagram, size_t size, uint64_t expected_cred_id,
                          const std::array<uint8_t, 32> &auth_key, SignalHeader &out_hdr,
                          std::vector<uint8_t> &out_payload,
                          std::array<uint8_t, kSignalNonceSize> *out_nonce = nullptr);

// 根据 ServerAuthKeys.cred_id 自动选择 v3（cred_id != 0）或 v2（cred_id == 0）封装/解封。
std::vector<uint8_t> seal_signal_frame_for_keys(const SignalHeader &hdr, const uint8_t *payload, size_t payload_len,
                                                const ServerAuthKeys &keys, bool client_to_server);
bool open_signal_frame_for_keys(const uint8_t *datagram, size_t size, const ServerAuthKeys &keys,
                                bool client_to_server, SignalHeader &out_hdr, std::vector<uint8_t> &out_payload,
                                std::array<uint8_t, kSignalNonceSize> *out_nonce = nullptr);

// 各信令消息业务结构。
struct SignalHostHello {
    std::string device_id;
    std::array<uint8_t, 32> cert_fingerprint{};
    std::array<uint8_t, kP256UncompressedPubKeySize> pubkey_p256{};
    std::vector<WireEndpoint> lan_candidates;
};

struct SignalServerChallenge {
    WireEndpoint observed_srflx{};
    std::array<uint8_t, 32> cookie{};
};

struct SignalHostRegister {
    std::string device_id;
    std::array<uint8_t, 32> cert_fingerprint{};
    std::array<uint8_t, kP256UncompressedPubKeySize> pubkey_p256{};
    std::vector<WireEndpoint> lan_candidates;
    std::array<uint8_t, 32> cookie{};
    bool allow_reassign = true;
    std::vector<uint8_t> ecdsa_signature; // P-256 DER 签名（<= 72B）
};

struct SignalHostRegisterAck {
    std::string assigned_device_id;
    WireEndpoint observed_srflx{};
    uint16_t heartbeat_interval_ms = 15000;
    std::array<uint8_t, 16> host_token{};
};

struct SignalHostHeartbeat {
    std::string device_id;
    std::vector<WireEndpoint> lan_candidates;
    std::array<uint8_t, 16> host_mac{};
};

struct SignalHostHeartbeatAck {
    WireEndpoint observed_srflx{};
    bool need_reregister = false;
};

struct SignalClientConnectReq {
    std::string target_device_id;
    bool force_relay = false;
    std::vector<WireEndpoint> client_lan_candidates;
    bool notify_busy = false; // flags bit 1; older v2 servers inspect only bit 0
};

struct SignalSessionOffer {
    uint64_t offer_id = 0;
    std::array<uint8_t, 16> session_nonce{};
    WireEndpoint relay_endpoint{};
    uint32_t slot_token24 = 0;
    bool force_relay = false;
    std::array<uint8_t, 16> host_bind_key{};
    std::vector<WireEndpoint> client_candidates;
    std::array<uint8_t, 16> host_mac{};
};

struct SignalSessionOfferAck {
    uint64_t offer_id = 0;
    bool accepted = true; // false = busy
    std::string device_id;
    std::array<uint8_t, 16> host_mac{};
};

struct SignalConnectGrant {
    uint64_t offer_id = 0;
    std::string host_device_id;
    std::array<uint8_t, 32> host_cert_fingerprint{};
    std::array<uint8_t, 16> session_nonce{};
    WireEndpoint relay_endpoint{};
    uint32_t slot_token24 = 0;
    bool force_relay = false;
    std::array<uint8_t, 16> client_bind_key{};
    std::vector<WireEndpoint> host_candidates;
};

std::vector<uint8_t> encode_host_hello(const SignalHostHello &msg);
bool decode_host_hello(const uint8_t *data, size_t len, SignalHostHello &out);

std::vector<uint8_t> encode_server_challenge(const SignalServerChallenge &msg);
bool decode_server_challenge(const uint8_t *data, size_t len, SignalServerChallenge &out);

std::vector<uint8_t> encode_host_register(const SignalHostRegister &msg);
bool decode_host_register(const uint8_t *data, size_t len, SignalHostRegister &out);

std::vector<uint8_t> encode_host_register_ack(const SignalHostRegisterAck &msg);
bool decode_host_register_ack(const uint8_t *data, size_t len, SignalHostRegisterAck &out);

std::vector<uint8_t> encode_host_heartbeat(const SignalHostHeartbeat &msg, const std::array<uint8_t, 16> &host_token);
bool decode_and_verify_host_heartbeat(const uint8_t *data, size_t len, SignalHostHeartbeat &out,
                                      const std::array<uint8_t, 16> *host_token_to_verify);

std::vector<uint8_t> encode_host_heartbeat_ack(const SignalHostHeartbeatAck &msg);
bool decode_host_heartbeat_ack(const uint8_t *data, size_t len, SignalHostHeartbeatAck &out);

std::vector<uint8_t> encode_client_connect_req(const SignalClientConnectReq &msg);
bool decode_client_connect_req(const uint8_t *data, size_t len, SignalClientConnectReq &out);
// Optional CONNECT_GRANT/busy follow-up. No endpoint or relay credentials.
std::vector<uint8_t> encode_busy_offer(uint64_t offer_id);
bool decode_busy_offer(const uint8_t *data, size_t len, uint64_t &offer_id);

std::vector<uint8_t> encode_session_offer(const SignalSessionOffer &msg, const std::array<uint8_t, 16> &host_token);
bool decode_and_verify_session_offer(const uint8_t *data, size_t len, const std::array<uint8_t, 16> &host_token,
                                     SignalSessionOffer &out);

std::vector<uint8_t> encode_session_offer_ack(const SignalSessionOfferAck &msg,
                                              const std::array<uint8_t, 16> &host_token);
bool decode_and_verify_session_offer_ack(const uint8_t *data, size_t len, SignalSessionOfferAck &out,
                                         const std::array<uint8_t, 16> *host_token_to_verify);

std::vector<uint8_t> encode_connect_grant(const SignalConnectGrant &msg);
bool decode_connect_grant(const uint8_t *data, size_t len, SignalConnectGrant &out);

// ---- 5. ECDSA P-256 注册身份签名与无状态 Cookie ----
bool extract_p256_pubkey_and_fingerprint(std::string_view cert_pem,
                                         std::array<uint8_t, kP256UncompressedPubKeySize> &out_pubkey,
                                         std::array<uint8_t, 32> &out_cert_fp_bin, std::string &error);

bool hex_to_bytes32(std::string_view hex64, std::array<uint8_t, 32> &out);
std::string bytes32_to_hex(const std::array<uint8_t, 32> &bytes);

bool sign_host_registration(std::string_view key_pem, std::string_view device_id,
                            const std::array<uint8_t, 32> &cert_fp, const std::array<uint8_t, 32> &cookie,
                            uint64_t timestamp_ms, std::vector<uint8_t> &out_sig, std::string &error);

bool verify_host_registration(const std::array<uint8_t, kP256UncompressedPubKeySize> &pubkey_p256,
                              std::string_view device_id, const std::array<uint8_t, 32> &cert_fp,
                              const std::array<uint8_t, 32> &cookie, uint64_t timestamp_ms,
                              const uint8_t *sig, size_t sig_len);

void make_stateless_cookie(const std::array<uint8_t, 32> &cookie_secret, const WireEndpoint &src,
                           std::string_view device_id, uint64_t now_sec_bucket, std::array<uint8_t, 32> &out_cookie);
bool verify_stateless_cookie(const std::array<uint8_t, 32> &cookie_secret, const WireEndpoint &src,
                             std::string_view device_id, uint64_t now_sec_bucket,
                             const std::array<uint8_t, 32> &cookie);

// ---- 6. 邮箱账密零知识密钥拆分与同账号免配对 E2EE 封装 ----
bool is_valid_account_email(std::string_view raw, std::string &out_canonical);
bool normalize_account_username(std::string_view raw, std::string &out_canonical);
bool is_valid_account_password(std::string_view raw);

// 客户端本地 PBKDF2-HMAC-SHA256 (100,000 次) + 正交域分离 HMAC：
//   - out_login_verifier_hex（64 位小写 hex）：仅用于向服务器证明登录身份，服务器再经 scrypt 二次加盐哈希落盘；
//   - out_account_e2ee_key（32 字节）：严禁离开客户端，专用于在同账号设备间端到端加密封装 owner_secret。
bool derive_account_client_keys(std::string_view username, std::string_view password,
                                std::string &out_login_verifier_hex,
                                std::array<uint8_t, 32> &out_account_e2ee_key);

// 使用 out_account_e2ee_key 对被控端 owner_secret 做绑定 (device_id + cert_fp_hex) AAD 的 AES-256-GCM 密封/解封。
bool seal_owner_device_secret(const std::array<uint8_t, 32> &account_e2ee_key, std::string_view device_id,
                              std::string_view cert_fp_hex, std::string_view owner_secret,
                              std::string &out_seal_hex);
bool unseal_owner_device_secret(const std::array<uint8_t, 32> &account_e2ee_key, std::string_view device_id,
                                std::string_view cert_fp_hex, std::string_view seal_hex,
                                std::string &out_owner_secret);

// 服务端校验设备绑定至账号时的 ECDSA P-256 持有证明签名。
bool verify_host_enrollment_proof(std::string_view canonical_username, std::string_view device_id,
                                  std::string_view cert_fp_hex, uint64_t timestamp_ms,
                                  std::string_view pubkey_hex, std::string_view sig_hex);

// 解析服务器地址（支持 "pf.example.com"、"https://pf.example.com#inv=<code>"、"http://127.0.0.1:36882"）。
bool parse_server_endpoint(std::string_view raw_input, bool &out_use_tls, std::string &out_host, uint16_t &out_port,
                           std::string &out_normalized_origin, std::string &out_invite_code, std::string &error);

} // namespace pf::net
