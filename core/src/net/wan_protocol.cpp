#include "wan_protocol.h"
#include "playfast/server_key.h"

#include <openssl/bio.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace pf::net {

namespace {

struct BioDeleter {
    void operator()(BIO *p) const { BIO_free(p); }
};
struct PkeyDeleter {
    void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); }
};
struct PkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX *p) const { EVP_PKEY_CTX_free(p); }
};
struct MdCtxDeleter {
    void operator()(EVP_MD_CTX *p) const { EVP_MD_CTX_free(p); }
};
struct CipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX *p) const { EVP_CIPHER_CTX_free(p); }
};
struct X509Deleter {
    void operator()(X509 *p) const { X509_free(p); }
};
struct ParamBldDeleter {
    void operator()(OSSL_PARAM_BLD *p) const { OSSL_PARAM_BLD_free(p); }
};
struct ParamDeleter {
    void operator()(OSSL_PARAM *p) const { OSSL_PARAM_free(p); }
};

using UniqueBio = std::unique_ptr<BIO, BioDeleter>;
using UniquePkey = std::unique_ptr<EVP_PKEY, PkeyDeleter>;
using UniquePkeyCtx = std::unique_ptr<EVP_PKEY_CTX, PkeyCtxDeleter>;
using UniqueMdCtx = std::unique_ptr<EVP_MD_CTX, MdCtxDeleter>;
using UniqueCipherCtx = std::unique_ptr<EVP_CIPHER_CTX, CipherCtxDeleter>;
using UniqueX509 = std::unique_ptr<X509, X509Deleter>;
using UniqueParamBld = std::unique_ptr<OSSL_PARAM_BLD, ParamBldDeleter>;
using UniqueParams = std::unique_ptr<OSSL_PARAM, ParamDeleter>;

void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

uint16_t get_u16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

void put_u24(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>(v & 0xFFu);
}

uint32_t get_u24(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | static_cast<uint32_t>(p[2]);
}

void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

uint32_t get_u32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void put_u64(uint8_t *p, uint64_t v)
{
    p[0] = static_cast<uint8_t>(v >> 56);
    p[1] = static_cast<uint8_t>(v >> 48);
    p[2] = static_cast<uint8_t>(v >> 40);
    p[3] = static_cast<uint8_t>(v >> 32);
    p[4] = static_cast<uint8_t>(v >> 24);
    p[5] = static_cast<uint8_t>(v >> 16);
    p[6] = static_cast<uint8_t>(v >> 8);
    p[7] = static_cast<uint8_t>(v);
}

uint64_t get_u64(const uint8_t *p)
{
    return (static_cast<uint64_t>(p[0]) << 56) | (static_cast<uint64_t>(p[1]) << 48)
        | (static_cast<uint64_t>(p[2]) << 40) | (static_cast<uint64_t>(p[3]) << 32)
        | (static_cast<uint64_t>(p[4]) << 24) | (static_cast<uint64_t>(p[5]) << 16)
        | (static_cast<uint64_t>(p[6]) << 8) | static_cast<uint64_t>(p[7]);
}

void append_u8(std::vector<uint8_t> &buf, uint8_t v)
{
    buf.push_back(v);
}

void append_u16(std::vector<uint8_t> &buf, uint16_t v)
{
    uint8_t b[2];
    put_u16(b, v);
    buf.insert(buf.end(), b, b + 2);
}

void append_u24(std::vector<uint8_t> &buf, uint32_t v)
{
    uint8_t b[3];
    put_u24(b, v);
    buf.insert(buf.end(), b, b + 3);
}

void append_u64(std::vector<uint8_t> &buf, uint64_t v)
{
    uint8_t b[8];
    put_u64(b, v);
    buf.insert(buf.end(), b, b + 8);
}

void append_bytes(std::vector<uint8_t> &buf, const void *data, size_t len)
{
    const auto *p = static_cast<const uint8_t *>(data);
    buf.insert(buf.end(), p, p + len);
}

void append_endpoint(std::vector<uint8_t> &buf, const WireEndpoint &ep)
{
    uint8_t b[6];
    put_u32(b, ep.addr_be);
    put_u16(b + 4, ep.port_be);
    buf.insert(buf.end(), b, b + 6);
}

bool read_endpoint(const uint8_t *&p, size_t &rem, WireEndpoint &out)
{
    if (rem < 6) {
        return false;
    }
    out.addr_be = get_u32(p);
    out.port_be = get_u16(p + 4);
    p += 6;
    rem -= 6;
    return true;
}

void append_candidates(std::vector<uint8_t> &buf, const std::vector<WireEndpoint> &list)
{
    const size_t n = std::min(list.size(), kMaxWanCandidates);
    append_u8(buf, static_cast<uint8_t>(n));
    for (size_t i = 0; i < n; ++i) {
        append_endpoint(buf, list[i]);
    }
}

bool read_candidates(const uint8_t *&p, size_t &rem, std::vector<WireEndpoint> &out)
{
    if (rem < 1) {
        return false;
    }
    const size_t n = p[0];
    ++p;
    --rem;
    if (n > kMaxWanCandidates || rem < n * 6) {
        return false;
    }
    out.clear();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        WireEndpoint ep{};
        if (!read_endpoint(p, rem, ep)) {
            return false;
        }
        out.push_back(ep);
    }
    return true;
}

bool is_valid_id_bytes(std::string_view id)
{
    if (id.size() < 9 || id.size() > 32) {
        return false;
    }
    bool non_zero = false;
    for (char c : id) {
        if (c < '0' || c > '9') {
            return false;
        }
        if (c != '0') {
            non_zero = true;
        }
    }
    return non_zero;
}

void append_device_id(std::vector<uint8_t> &buf, std::string_view id)
{
    const uint8_t n = static_cast<uint8_t>(std::min<size_t>(id.size(), 32));
    append_u8(buf, n);
    append_bytes(buf, id.data(), n);
}

bool read_device_id(const uint8_t *&p, size_t &rem, std::string &out)
{
    if (rem < 1) {
        return false;
    }
    const size_t n = p[0];
    ++p;
    --rem;
    if (n < 9 || n > 32 || rem < n) {
        return false;
    }
    out.assign(reinterpret_cast<const char *>(p), n);
    p += n;
    rem -= n;
    return is_valid_id_bytes(out);
}

std::string_view trim_ws(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

std::vector<uint8_t> build_registration_tbs(std::string_view device_id, const std::array<uint8_t, 32> &cert_fp,
                                            const std::array<uint8_t, 32> &cookie, uint64_t timestamp_ms)
{
    static constexpr char kDomain[] = "PF-SIG-REG-v1";
    std::vector<uint8_t> tbs;
    tbs.reserve(sizeof(kDomain) + device_id.size() + 32 + 32 + 8);
    append_bytes(tbs, kDomain, sizeof(kDomain) - 1);
    append_u8(tbs, static_cast<uint8_t>(device_id.size()));
    append_bytes(tbs, device_id.data(), device_id.size());
    append_bytes(tbs, cert_fp.data(), cert_fp.size());
    append_bytes(tbs, cookie.data(), cookie.size());
    append_u64(tbs, timestamp_ms);
    return tbs;
}

} // namespace

std::string format_wire_endpoint(const WireEndpoint &ep)
{
    char buf[32];
    const unsigned a = (ep.addr_be >> 24) & 0xFFu;
    const unsigned b = (ep.addr_be >> 16) & 0xFFu;
    const unsigned c = (ep.addr_be >> 8) & 0xFFu;
    const unsigned d = ep.addr_be & 0xFFu;
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u", a, b, c, d, static_cast<unsigned>(ep.port_be));
    return buf;
}

bool parse_wire_ipv4_literal(std::string_view text, uint16_t default_port_host_order, WireEndpoint &out)
{
    text = trim_ws(text);
    if (text.empty()) {
        return false;
    }
    uint16_t port = default_port_host_order;
    const size_t colon = text.rfind(':');
    if (colon != std::string_view::npos) {
        const std::string_view port_sv = text.substr(colon + 1);
        if (port_sv.empty() || port_sv.size() > 5) {
            return false;
        }
        uint32_t pv = 0;
        for (char ch : port_sv) {
            if (ch < '0' || ch > '9') {
                return false;
            }
            pv = pv * 10u + static_cast<uint32_t>(ch - '0');
        }
        if (pv == 0 || pv > 65535u) {
            return false;
        }
        port = static_cast<uint16_t>(pv);
        text = text.substr(0, colon);
    }

    uint32_t octets[4] = {};
    size_t idx = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        if (idx >= 4) {
            return false;
        }
        const size_t dot = text.find('.', pos);
        const std::string_view part = (dot == std::string_view::npos) ? text.substr(pos) : text.substr(pos, dot - pos);
        if (part.empty() || part.size() > 3) {
            return false;
        }
        uint32_t val = 0;
        for (char ch : part) {
            if (ch < '0' || ch > '9') {
                return false;
            }
            val = val * 10u + static_cast<uint32_t>(ch - '0');
        }
        if (val > 255u) {
            return false;
        }
        octets[idx++] = val;
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }
    if (idx != 4 || port == 0) {
        return false;
    }
    out.addr_be = (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) | octets[3];
    out.port_be = port;
    return true;
}

bool parse_server_locator(std::string_view raw_server, std::string_view raw_key, uint16_t default_port,
                          std::string &out_host, uint16_t &out_port, std::string &out_key, std::string &error)
{
    raw_server = trim_ws(raw_server);
    raw_key = trim_ws(raw_key);
    if (raw_server.empty()) {
        error = "server address is empty";
        return false;
    }

    std::string_view host_part = raw_server;
    std::string_view inline_key;
    const size_t at_pos = raw_server.rfind('@');
    if (at_pos != std::string_view::npos) {
        inline_key = trim_ws(raw_server.substr(0, at_pos));
        host_part = trim_ws(raw_server.substr(at_pos + 1));
    }
    if (host_part.empty()) {
        error = "server host is empty";
        return false;
    }

    uint16_t port = default_port != 0 ? default_port : kDefaultServerPort;
    const size_t colon = host_part.rfind(':');
    if (colon != std::string_view::npos) {
        const std::string_view port_sv = host_part.substr(colon + 1);
        if (port_sv.empty() || port_sv.size() > 5) {
            error = "invalid server port";
            return false;
        }
        uint32_t pv = 0;
        for (char ch : port_sv) {
            if (ch < '0' || ch > '9') {
                error = "invalid server port";
                return false;
            }
            pv = pv * 10u + static_cast<uint32_t>(ch - '0');
        }
        if (pv == 0 || pv > 65535u) {
            error = "server port out of range (1..65535)";
            return false;
        }
        port = static_cast<uint16_t>(pv);
        host_part = host_part.substr(0, colon);
    }
    if (host_part.empty()) {
        error = "server host is empty";
        return false;
    }

    const std::string_view chosen_key = !raw_key.empty() ? raw_key : inline_key;
    if (!valid_server_key(chosen_key)) {
        error = "missing or invalid server key (expected pfk_ followed by 32 letters or digits, or a legacy key)";
        return false;
    }

    out_host.assign(host_part.data(), host_part.size());
    out_port = port;
    out_key.assign(chosen_key.data(), chosen_key.size());
    return true;
}

std::string mask_server_key(std::string_view server_key)
{
    server_key = trim_ws(server_key);
    if (server_key.empty()) {
        return "<empty>";
    }
    ServerAuthKeys keys{};
    derive_server_auth_keys(server_key, keys);
    return "****(id=" + keys.key_id_hex + ")";
}

bool derive_server_auth_keys(std::string_view server_key, ServerAuthKeys &out)
{
    server_key = trim_ws(server_key);
    if (server_key.empty()) {
        return false;
    }
    static constexpr uint8_t kSalt[] = "playfast-server-key-salt-v1";
    uint8_t prk[32] = {};
    unsigned int prk_len = 0;
    if (HMAC(EVP_sha256(), kSalt, sizeof(kSalt) - 1, reinterpret_cast<const uint8_t *>(server_key.data()),
             server_key.size(), prk, &prk_len)
            == nullptr
        || prk_len != 32) {
        return false;
    }

    static constexpr uint8_t kC2SInfo[] = "pf-srv-aead-c2s-v2\x01";
    static constexpr uint8_t kS2CInfo[] = "pf-srv-aead-s2c-v2\x01";
    static constexpr uint8_t kIdInfo[] = "pf-srv-key-public-id-v1\x01";

    unsigned int len1 = 0;
    unsigned int len2 = 0;
    uint8_t id_digest[32] = {};
    unsigned int len3 = 0;
    const bool ok = HMAC(EVP_sha256(), prk, 32, kC2SInfo, sizeof(kC2SInfo) - 1, out.client_to_server.data(), &len1)
            != nullptr
        && len1 == 32
        && HMAC(EVP_sha256(), prk, 32, kS2CInfo, sizeof(kS2CInfo) - 1, out.server_to_client.data(), &len2) != nullptr
        && len2 == 32 && HMAC(EVP_sha256(), prk, 32, kIdInfo, sizeof(kIdInfo) - 1, id_digest, &len3) != nullptr
        && len3 == 32;
    OPENSSL_cleanse(prk, sizeof(prk));
    if (!ok) {
        return false;
    }

    char hex[9];
    std::snprintf(hex, sizeof(hex), "%02x%02x%02x%02x", id_digest[0], id_digest[1], id_digest[2], id_digest[3]);
    out.key_id_hex = hex;
    return true;
}

void compute_hmac_sha256_128(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                             uint8_t out_mac[16])
{
    uint8_t full[32] = {};
    unsigned int full_len = 0;
    if (HMAC(EVP_sha256(), key, static_cast<int>(key_len), data, data_len, full, &full_len) != nullptr
        && full_len >= 16) {
        std::memcpy(out_mac, full, 16);
    } else {
        std::memset(out_mac, 0, 16);
    }
    OPENSSL_cleanse(full, sizeof(full));
}

bool verify_hmac_sha256_128(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                            const uint8_t expected_mac[16])
{
    uint8_t calc[16];
    compute_hmac_sha256_128(key, key_len, data, data_len, calc);
    const bool eq = CRYPTO_memcmp(calc, expected_mac, 16) == 0;
    OPENSSL_cleanse(calc, sizeof(calc));
    return eq;
}

bool random_bytes_csprng(uint8_t *out, size_t len)
{
    return RAND_bytes(out, static_cast<int>(len)) == 1;
}

// ---- RelayBind / RelayBindAck ----

void write_relay_bind(const RelayBindMsg &msg, const std::array<uint8_t, 16> &bind_key, uint8_t out[kRelayBindSize])
{
    out[0] = kWireRelayBind;
    out[1] = static_cast<uint8_t>(msg.role);
    put_u16(out + 2, msg.bind_seq);
    put_u24(out + 4, msg.slot_token24);
    out[7] = 0;
    put_u32(out + 8, msg.timestamp_ms);
    compute_hmac_sha256_128(bind_key.data(), bind_key.size(), out, 12, out + 12);
}

bool peek_relay_bind_slot(const uint8_t *data, size_t size, RelayRole &out_role, uint32_t &out_slot_token24)
{
    if (data == nullptr || size != kRelayBindSize || data[0] != kWireRelayBind || data[1] > 1) {
        return false;
    }
    out_role = data[1] == 0 ? RelayRole::client : RelayRole::host;
    out_slot_token24 = get_u24(data + 4);
    return slot_token_gen(out_slot_token24) != 0;
}

bool parse_and_verify_relay_bind(const uint8_t *data, size_t size, const std::array<uint8_t, 16> &bind_key,
                                 RelayBindMsg &out)
{
    RelayRole role{};
    uint32_t slot24 = 0;
    if (!peek_relay_bind_slot(data, size, role, slot24)) {
        return false;
    }
    if (!verify_hmac_sha256_128(bind_key.data(), bind_key.size(), data, 12, data + 12)) {
        return false;
    }
    out.role = role;
    out.bind_seq = get_u16(data + 2);
    out.slot_token24 = slot24;
    out.timestamp_ms = get_u32(data + 8);
    return true;
}

void write_relay_bind_ack(const RelayBindAckMsg &msg, uint8_t out[kRelayBindAckSize])
{
    out[0] = kWireRelayBindAck;
    out[1] = static_cast<uint8_t>(msg.status);
    put_u16(out + 2, msg.bind_seq);
    put_u24(out + 4, msg.slot_token24);
    out[7] = msg.peer_bound ? 1u : 0u;
    put_u32(out + 8, msg.max_relay_kbps);
}

bool parse_relay_bind_ack(const uint8_t *data, size_t size, RelayBindAckMsg &out)
{
    if (data == nullptr || size != kRelayBindAckSize || data[0] != kWireRelayBindAck || data[1] > 2) {
        return false;
    }
    out.status = static_cast<RelayBindStatus>(data[1]);
    out.bind_seq = get_u16(data + 2);
    out.slot_token24 = get_u24(data + 4);
    out.peer_bound = (data[7] & 1u) != 0;
    out.max_relay_kbps = get_u32(data + 8);
    return true;
}

// ---- PunchProbe / PunchAck ----

void write_punch_packet(const PunchPacket &pkt, const std::array<uint8_t, 16> &session_nonce,
                        uint8_t out[kPunchPacketSize])
{
    out[0] = pkt.is_ack ? kWirePunchAck : kWirePunchProbe;
    out[1] = pkt.flags;
    put_u16(out + 2, pkt.sequence);
    put_u64(out + 4, static_cast<uint64_t>(pkt.sent_time_us));
    compute_hmac_sha256_128(session_nonce.data(), session_nonce.size(), out, 12, out + 12);
}

bool parse_and_verify_punch_packet(const uint8_t *data, size_t size, const std::array<uint8_t, 16> &session_nonce,
                                   PunchPacket &out)
{
    if (data == nullptr || size != kPunchPacketSize || (data[0] != kWirePunchProbe && data[0] != kWirePunchAck)) {
        return false;
    }
    if (!verify_hmac_sha256_128(session_nonce.data(), session_nonce.size(), data, 12, data + 12)) {
        return false;
    }
    out.is_ack = (data[0] == kWirePunchAck);
    out.flags = data[1];
    out.sequence = get_u16(data + 2);
    out.sent_time_us = static_cast<int64_t>(get_u64(data + 4));
    return true;
}

// ---- SignalFrame (0x0E) ----

const char *signal_status_string(SignalStatus st)
{
    switch (st) {
    case SignalStatus::ok:
        return "ok";
    case SignalStatus::id_reassigned:
        return "device ID reassigned due to collision";
    case SignalStatus::offline:
        return "target device is offline";
    case SignalStatus::busy:
        return "target host is busy";
    case SignalStatus::invalid_argument:
        return "invalid signaling request";
    case SignalStatus::rate_limited:
        return "too many signaling requests (rate limited)";
    case SignalStatus::auth_failed:
        return "device public key authentication failed";
    case SignalStatus::internal_error:
        return "signaling server internal error";
    }
    return "unknown signaling status";
}

std::vector<uint8_t> seal_signal_frame(const SignalHeader &hdr, const uint8_t *payload, size_t payload_len,
                                       const std::array<uint8_t, 32> &auth_key)
{
    if ((payload_len > 0 && payload == nullptr) || payload_len > 1200 - kSignalFrameOverhead) {
        return {};
    }

    std::vector<uint8_t> out(kSignalFrameOverhead + payload_len, 0);
    out[0] = kWireSignalFrame;
    uint8_t *nonce_ptr = out.data() + 1;
    if (!random_bytes_csprng(nonce_ptr, kSignalNonceSize)) {
        return {};
    }

    static constexpr uint8_t kPktKeyDomain[] = "pf-sig-pkt-v2\x01";
    uint8_t kdf_info[sizeof(kPktKeyDomain) - 1 + kSignalNonceSize];
    std::memcpy(kdf_info, kPktKeyDomain, sizeof(kPktKeyDomain) - 1);
    std::memcpy(kdf_info + sizeof(kPktKeyDomain) - 1, nonce_ptr, kSignalNonceSize);
    uint8_t pkt_key[32] = {};
    unsigned int pkt_key_len = 0;
    const bool key_ok = HMAC(EVP_sha256(), auth_key.data(), static_cast<int>(auth_key.size()), kdf_info,
                             sizeof(kdf_info), pkt_key, &pkt_key_len)
            != nullptr
        && pkt_key_len == sizeof(pkt_key);
    OPENSSL_cleanse(kdf_info, sizeof(kdf_info));
    if (!key_ok) {
        OPENSSL_cleanse(pkt_key, sizeof(pkt_key));
        return {};
    }

    const size_t pt_len = kSignalInnerHeaderSize + payload_len;
    std::vector<uint8_t> pt(pt_len, 0);
    pt[0] = hdr.version;
    pt[1] = static_cast<uint8_t>(hdr.op);
    pt[2] = static_cast<uint8_t>(hdr.status);
    put_u32(pt.data() + 3, hdr.request_id);
    put_u64(pt.data() + 7, hdr.timestamp_ms);
    if (payload_len > 0) {
        std::memcpy(pt.data() + kSignalInnerHeaderSize, payload, payload_len);
    }

    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    int aad_len = 0;
    int ct_len = 0;
    int final_len = 0;
    uint8_t *ct_ptr = out.data() + kSignalOuterAadSize;
    uint8_t *tag_ptr = ct_ptr + pt_len;
    const bool enc_ok = ctx != nullptr
        && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kSignalNonceSize), nullptr) == 1
        && EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, pkt_key, nonce_ptr) == 1
        && EVP_EncryptUpdate(ctx.get(), nullptr, &aad_len, out.data(), static_cast<int>(kSignalOuterAadSize)) == 1
        && EVP_EncryptUpdate(ctx.get(), ct_ptr, &ct_len, pt.data(), static_cast<int>(pt_len)) == 1
        && EVP_EncryptFinal_ex(ctx.get(), ct_ptr + ct_len, &final_len) == 1
        && static_cast<size_t>(ct_len + final_len) == pt_len
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(kSignalTagSize), tag_ptr) == 1;

    OPENSSL_cleanse(pkt_key, sizeof(pkt_key));
    OPENSSL_cleanse(pt.data(), pt.size());
    if (!enc_ok) {
        return {};
    }
    return out;
}

bool open_signal_frame(const uint8_t *datagram, size_t size, const std::array<uint8_t, 32> &auth_key,
                       SignalHeader &out_hdr, std::vector<uint8_t> &out_payload,
                       std::array<uint8_t, kSignalNonceSize> *out_nonce)
{
    if (datagram == nullptr || size < kSignalFrameOverhead || size > 1200 || datagram[0] != kWireSignalFrame) {
        return false;
    }

    const uint8_t *nonce_ptr = datagram + 1;
    static constexpr uint8_t kPktKeyDomain[] = "pf-sig-pkt-v2\x01";
    uint8_t kdf_info[sizeof(kPktKeyDomain) - 1 + kSignalNonceSize];
    std::memcpy(kdf_info, kPktKeyDomain, sizeof(kPktKeyDomain) - 1);
    std::memcpy(kdf_info + sizeof(kPktKeyDomain) - 1, nonce_ptr, kSignalNonceSize);
    uint8_t pkt_key[32] = {};
    unsigned int pkt_key_len = 0;
    const bool key_ok = HMAC(EVP_sha256(), auth_key.data(), static_cast<int>(auth_key.size()), kdf_info,
                             sizeof(kdf_info), pkt_key, &pkt_key_len)
            != nullptr
        && pkt_key_len == sizeof(pkt_key);
    OPENSSL_cleanse(kdf_info, sizeof(kdf_info));
    if (!key_ok) {
        OPENSSL_cleanse(pkt_key, sizeof(pkt_key));
        return false;
    }

    const size_t ct_len = size - kSignalOuterAadSize - kSignalTagSize;
    const uint8_t *ct_ptr = datagram + kSignalOuterAadSize;
    uint8_t tag[kSignalTagSize];
    std::memcpy(tag, ct_ptr + ct_len, kSignalTagSize);

    std::vector<uint8_t> pt(ct_len, 0);
    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    int aad_len = 0;
    int pt_out1 = 0;
    int pt_out2 = 0;
    const bool dec_ok = ctx != nullptr
        && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kSignalNonceSize), nullptr) == 1
        && EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, pkt_key, nonce_ptr) == 1
        && EVP_DecryptUpdate(ctx.get(), nullptr, &aad_len, datagram, static_cast<int>(kSignalOuterAadSize)) == 1
        && EVP_DecryptUpdate(ctx.get(), pt.data(), &pt_out1, ct_ptr, static_cast<int>(ct_len)) == 1
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(kSignalTagSize), tag) == 1
        && EVP_DecryptFinal_ex(ctx.get(), pt.data() + pt_out1, &pt_out2) == 1
        && static_cast<size_t>(pt_out1 + pt_out2) == ct_len;

    OPENSSL_cleanse(pkt_key, sizeof(pkt_key));
    OPENSSL_cleanse(tag, sizeof(tag));
    if (!dec_ok) {
        OPENSSL_cleanse(pt.data(), pt.size());
        return false;
    }

    if (pt[0] != kSignalProtocolVersion || pt[1] < 1 || pt[1] > 10 || pt[2] > 7) {
        OPENSSL_cleanse(pt.data(), pt.size());
        return false;
    }

    out_hdr.version = pt[0];
    out_hdr.op = static_cast<SignalOp>(pt[1]);
    out_hdr.status = static_cast<SignalStatus>(pt[2]);
    out_hdr.request_id = get_u32(pt.data() + 3);
    out_hdr.timestamp_ms = get_u64(pt.data() + 7);

    out_payload.assign(pt.data() + kSignalInnerHeaderSize, pt.data() + ct_len);
    OPENSSL_cleanse(pt.data(), pt.size());

    if (out_nonce != nullptr) {
        std::memcpy(out_nonce->data(), nonce_ptr, kSignalNonceSize);
    }
    return true;
}

std::vector<uint8_t> encode_host_hello(const SignalHostHello &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(160);
    append_device_id(buf, msg.device_id);
    append_bytes(buf, msg.cert_fingerprint.data(), 32);
    append_bytes(buf, msg.pubkey_p256.data(), kP256UncompressedPubKeySize);
    append_candidates(buf, msg.lan_candidates);
    return buf;
}

bool decode_host_hello(const uint8_t *data, size_t len, SignalHostHello &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_device_id(p, rem, out.device_id) || rem < 32 + kP256UncompressedPubKeySize + 1) {
        return false;
    }
    std::memcpy(out.cert_fingerprint.data(), p, 32);
    p += 32;
    rem -= 32;
    if (p[0] != 0x04) { // 未压缩 P-256 点首字节固定为 0x04
        return false;
    }
    std::memcpy(out.pubkey_p256.data(), p, kP256UncompressedPubKeySize);
    p += kP256UncompressedPubKeySize;
    rem -= kP256UncompressedPubKeySize;
    return read_candidates(p, rem, out.lan_candidates) && rem == 0;
}

std::vector<uint8_t> encode_server_challenge(const SignalServerChallenge &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(38);
    append_endpoint(buf, msg.observed_srflx);
    append_bytes(buf, msg.cookie.data(), 32);
    return buf;
}

bool decode_server_challenge(const uint8_t *data, size_t len, SignalServerChallenge &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_endpoint(p, rem, out.observed_srflx) || rem != 32) {
        return false;
    }
    std::memcpy(out.cookie.data(), p, 32);
    return true;
}

std::vector<uint8_t> encode_host_register(const SignalHostRegister &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(280);
    append_device_id(buf, msg.device_id);
    append_bytes(buf, msg.cert_fingerprint.data(), 32);
    append_bytes(buf, msg.pubkey_p256.data(), kP256UncompressedPubKeySize);
    append_candidates(buf, msg.lan_candidates);
    append_bytes(buf, msg.cookie.data(), 32);
    append_u8(buf, msg.allow_reassign ? 1u : 0u);
    const uint8_t sig_len = static_cast<uint8_t>(std::min<size_t>(msg.ecdsa_signature.size(), 96));
    append_u8(buf, sig_len);
    append_bytes(buf, msg.ecdsa_signature.data(), sig_len);
    return buf;
}

bool decode_host_register(const uint8_t *data, size_t len, SignalHostRegister &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_device_id(p, rem, out.device_id) || rem < 32 + kP256UncompressedPubKeySize + 1) {
        return false;
    }
    std::memcpy(out.cert_fingerprint.data(), p, 32);
    p += 32;
    rem -= 32;
    if (p[0] != 0x04) {
        return false;
    }
    std::memcpy(out.pubkey_p256.data(), p, kP256UncompressedPubKeySize);
    p += kP256UncompressedPubKeySize;
    rem -= kP256UncompressedPubKeySize;
    if (!read_candidates(p, rem, out.lan_candidates) || rem < 34) {
        return false;
    }
    std::memcpy(out.cookie.data(), p, 32);
    p += 32;
    rem -= 32;
    out.allow_reassign = (p[0] & 1u) != 0;
    const size_t sig_len = p[1];
    p += 2;
    rem -= 2;
    if (sig_len < 64 || sig_len > 96 || rem != sig_len) {
        return false;
    }
    out.ecdsa_signature.assign(p, p + sig_len);
    return true;
}

std::vector<uint8_t> encode_host_register_ack(const SignalHostRegisterAck &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(64);
    append_device_id(buf, msg.assigned_device_id);
    append_endpoint(buf, msg.observed_srflx);
    append_u16(buf, msg.heartbeat_interval_ms);
    append_bytes(buf, msg.host_token.data(), 16);
    return buf;
}

bool decode_host_register_ack(const uint8_t *data, size_t len, SignalHostRegisterAck &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_device_id(p, rem, out.assigned_device_id) || !read_endpoint(p, rem, out.observed_srflx) || rem != 18) {
        return false;
    }
    out.heartbeat_interval_ms = get_u16(p);
    std::memcpy(out.host_token.data(), p + 2, 16);
    return true;
}

std::vector<uint8_t> encode_host_heartbeat(const SignalHostHeartbeat &msg, const std::array<uint8_t, 16> &host_token)
{
    std::vector<uint8_t> buf;
    buf.reserve(96);
    append_device_id(buf, msg.device_id);
    append_candidates(buf, msg.lan_candidates);
    const size_t mac_offset = buf.size();
    buf.resize(mac_offset + 16, 0);
    compute_hmac_sha256_128(host_token.data(), host_token.size(), buf.data(), mac_offset, buf.data() + mac_offset);
    return buf;
}

bool decode_and_verify_host_heartbeat(const uint8_t *data, size_t len, SignalHostHeartbeat &out,
                                      const std::array<uint8_t, 16> *host_token_to_verify)
{
    if (len < 1 + 6 + 1 + 16) {
        return false;
    }
    const size_t body_len = len - 16;
    const uint8_t *p = data;
    size_t rem = body_len;
    if (!read_device_id(p, rem, out.device_id) || !read_candidates(p, rem, out.lan_candidates) || rem != 0) {
        return false;
    }
    std::memcpy(out.host_mac.data(), data + body_len, 16);
    if (host_token_to_verify != nullptr) {
        return verify_hmac_sha256_128(host_token_to_verify->data(), host_token_to_verify->size(), data, body_len,
                                      out.host_mac.data());
    }
    return true;
}

std::vector<uint8_t> encode_host_heartbeat_ack(const SignalHostHeartbeatAck &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(8);
    append_endpoint(buf, msg.observed_srflx);
    append_u8(buf, msg.need_reregister ? 1u : 0u);
    return buf;
}

bool decode_host_heartbeat_ack(const uint8_t *data, size_t len, SignalHostHeartbeatAck &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_endpoint(p, rem, out.observed_srflx) || rem != 1) {
        return false;
    }
    out.need_reregister = (p[0] & 1u) != 0;
    return true;
}

std::vector<uint8_t> encode_client_connect_req(const SignalClientConnectReq &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(96);
    append_device_id(buf, msg.target_device_id);
    append_u8(buf, (msg.force_relay ? 1u : 0u) | (msg.notify_busy ? 2u : 0u));
    append_candidates(buf, msg.client_lan_candidates);
    return buf;
}

bool decode_client_connect_req(const uint8_t *data, size_t len, SignalClientConnectReq &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (!read_device_id(p, rem, out.target_device_id) || rem < 2) {
        return false;
    }
    out.force_relay = (p[0] & 1u) != 0;
    out.notify_busy = (p[0] & 2u) != 0;
    ++p;
    --rem;
    return read_candidates(p, rem, out.client_lan_candidates) && rem == 0;
}

std::vector<uint8_t> encode_busy_offer(uint64_t offer_id)
{
    std::vector<uint8_t> body;
    append_u64(body, offer_id);
    return body;
}

bool decode_busy_offer(const uint8_t *data, size_t len, uint64_t &offer_id)
{
    if (!data || len != 8) return false;
    offer_id = get_u64(data);
    return offer_id != 0;
}

std::vector<uint8_t> encode_session_offer(const SignalSessionOffer &msg, const std::array<uint8_t, 16> &host_token)
{
    std::vector<uint8_t> buf;
    buf.reserve(140);
    append_u64(buf, msg.offer_id);
    append_bytes(buf, msg.session_nonce.data(), 16);
    append_endpoint(buf, msg.relay_endpoint);
    append_u24(buf, msg.slot_token24);
    append_u8(buf, msg.force_relay ? 1u : 0u);
    append_bytes(buf, msg.host_bind_key.data(), 16);
    append_candidates(buf, msg.client_candidates);
    const size_t mac_offset = buf.size();
    buf.resize(mac_offset + 16, 0);
    compute_hmac_sha256_128(host_token.data(), host_token.size(), buf.data(), mac_offset, buf.data() + mac_offset);
    return buf;
}

bool decode_and_verify_session_offer(const uint8_t *data, size_t len, const std::array<uint8_t, 16> &host_token,
                                     SignalSessionOffer &out)
{
    if (len < 8 + 16 + 6 + 3 + 1 + 16 + 1 + 16) {
        return false;
    }
    const size_t body_len = len - 16;
    if (!verify_hmac_sha256_128(host_token.data(), host_token.size(), data, body_len, data + body_len)) {
        return false;
    }
    const uint8_t *p = data;
    size_t rem = body_len;
    out.offer_id = get_u64(p);
    p += 8;
    rem -= 8;
    std::memcpy(out.session_nonce.data(), p, 16);
    p += 16;
    rem -= 16;
    if (!read_endpoint(p, rem, out.relay_endpoint) || rem < 20) {
        return false;
    }
    out.slot_token24 = get_u24(p);
    out.force_relay = (p[3] & 1u) != 0;
    std::memcpy(out.host_bind_key.data(), p + 4, 16);
    p += 20;
    rem -= 20;
    std::memcpy(out.host_mac.data(), data + body_len, 16);
    return read_candidates(p, rem, out.client_candidates) && rem == 0;
}

std::vector<uint8_t> encode_session_offer_ack(const SignalSessionOfferAck &msg,
                                              const std::array<uint8_t, 16> &host_token)
{
    std::vector<uint8_t> buf;
    buf.reserve(64);
    append_u64(buf, msg.offer_id);
    append_u8(buf, msg.accepted ? 1u : 0u);
    append_device_id(buf, msg.device_id);
    const size_t mac_offset = buf.size();
    buf.resize(mac_offset + 16, 0);
    compute_hmac_sha256_128(host_token.data(), host_token.size(), buf.data(), mac_offset, buf.data() + mac_offset);
    return buf;
}

bool decode_and_verify_session_offer_ack(const uint8_t *data, size_t len, SignalSessionOfferAck &out,
                                         const std::array<uint8_t, 16> *host_token_to_verify)
{
    if (len < 8 + 1 + 1 + 6 + 16) {
        return false;
    }
    const size_t body_len = len - 16;
    const uint8_t *p = data;
    size_t rem = body_len;
    out.offer_id = get_u64(p);
    out.accepted = (p[8] & 1u) != 0;
    p += 9;
    rem -= 9;
    if (!read_device_id(p, rem, out.device_id) || rem != 0) {
        return false;
    }
    std::memcpy(out.host_mac.data(), data + body_len, 16);
    if (host_token_to_verify != nullptr) {
        return verify_hmac_sha256_128(host_token_to_verify->data(), host_token_to_verify->size(), data, body_len,
                                      out.host_mac.data());
    }
    return true;
}

std::vector<uint8_t> encode_connect_grant(const SignalConnectGrant &msg)
{
    std::vector<uint8_t> buf;
    buf.reserve(180);
    append_u64(buf, msg.offer_id);
    append_device_id(buf, msg.host_device_id);
    append_bytes(buf, msg.host_cert_fingerprint.data(), 32);
    append_bytes(buf, msg.session_nonce.data(), 16);
    append_endpoint(buf, msg.relay_endpoint);
    append_u24(buf, msg.slot_token24);
    append_u8(buf, msg.force_relay ? 1u : 0u);
    append_bytes(buf, msg.client_bind_key.data(), 16);
    append_candidates(buf, msg.host_candidates);
    return buf;
}

bool decode_connect_grant(const uint8_t *data, size_t len, SignalConnectGrant &out)
{
    const uint8_t *p = data;
    size_t rem = len;
    if (rem < 8) {
        return false;
    }
    out.offer_id = get_u64(p);
    p += 8;
    rem -= 8;
    if (!read_device_id(p, rem, out.host_device_id) || rem < 32 + 16 + 6 + 3 + 1 + 16 + 1) {
        return false;
    }
    std::memcpy(out.host_cert_fingerprint.data(), p, 32);
    p += 32;
    std::memcpy(out.session_nonce.data(), p, 16);
    p += 16;
    rem -= 48;
    if (!read_endpoint(p, rem, out.relay_endpoint) || rem < 20) {
        return false;
    }
    out.slot_token24 = get_u24(p);
    out.force_relay = (p[3] & 1u) != 0;
    std::memcpy(out.client_bind_key.data(), p + 4, 16);
    p += 20;
    rem -= 20;
    return read_candidates(p, rem, out.host_candidates) && rem == 0;
}

// ---- ECDSA P-256 & Stateless Cookie ----

bool hex_to_bytes32(std::string_view hex64, std::array<uint8_t, 32> &out)
{
    hex64 = trim_ws(hex64);
    if (hex64.size() != 64) {
        return false;
    }
    auto nibble = [](char c, uint8_t &v) -> bool {
        if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0');
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            v = static_cast<uint8_t>(c - 'a' + 10);
            return true;
        }
        if (c >= 'A' && c <= 'F') {
            v = static_cast<uint8_t>(c - 'A' + 10);
            return true;
        }
        return false;
    };
    for (size_t i = 0; i < 32; ++i) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        if (!nibble(hex64[i * 2], hi) || !nibble(hex64[i * 2 + 1], lo)) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string bytes32_to_hex(const std::array<uint8_t, 32> &bytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '\0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[bytes[i] >> 4];
        out[i * 2 + 1] = kHex[bytes[i] & 0x0Fu];
    }
    return out;
}

bool extract_p256_pubkey_and_fingerprint(std::string_view cert_pem,
                                         std::array<uint8_t, kP256UncompressedPubKeySize> &out_pubkey,
                                         std::array<uint8_t, 32> &out_cert_fp_bin, std::string &error)
{
    UniqueBio bio(BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size())));
    if (!bio) {
        error = "BIO_new_mem_buf failed";
        return false;
    }
    UniqueX509 cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
    if (!cert) {
        error = "failed to parse X.509 certificate PEM";
        return false;
    }

    unsigned int fp_len = 0;
    if (X509_digest(cert.get(), EVP_sha256(), out_cert_fp_bin.data(), &fp_len) != 1 || fp_len != 32) {
        error = "X509_digest(SHA-256) failed";
        return false;
    }

    UniquePkey pkey(X509_get_pubkey(cert.get()));
    if (!pkey) {
        error = "X509_get_pubkey failed";
        return false;
    }
    size_t pub_len = 0;
    if (EVP_PKEY_get_octet_string_param(pkey.get(), OSSL_PKEY_PARAM_PUB_KEY, out_pubkey.data(), out_pubkey.size(),
                                        &pub_len)
            != 1
        || pub_len != kP256UncompressedPubKeySize || out_pubkey[0] != 0x04) {
        error = "certificate public key is not an uncompressed P-256 point";
        return false;
    }
    return true;
}

bool sign_host_registration(std::string_view key_pem, std::string_view device_id,
                            const std::array<uint8_t, 32> &cert_fp, const std::array<uint8_t, 32> &cookie,
                            uint64_t timestamp_ms, std::vector<uint8_t> &out_sig, std::string &error)
{
    UniqueBio bio(BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size())));
    if (!bio) {
        error = "BIO_new_mem_buf failed";
        return false;
    }
    UniquePkey pkey(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr));
    if (!pkey) {
        error = "failed to parse private key PEM";
        return false;
    }

    const std::vector<uint8_t> tbs = build_registration_tbs(device_id, cert_fp, cookie, timestamp_ms);
    UniqueMdCtx md_ctx(EVP_MD_CTX_new());
    if (!md_ctx || EVP_DigestSignInit(md_ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1) {
        error = "EVP_DigestSignInit failed";
        return false;
    }
    size_t sig_len = 0;
    if (EVP_DigestSign(md_ctx.get(), nullptr, &sig_len, tbs.data(), tbs.size()) != 1 || sig_len == 0 || sig_len > 96) {
        error = "EVP_DigestSign(size) failed";
        return false;
    }
    out_sig.resize(sig_len);
    if (EVP_DigestSign(md_ctx.get(), out_sig.data(), &sig_len, tbs.data(), tbs.size()) != 1) {
        error = "EVP_DigestSign failed";
        return false;
    }
    out_sig.resize(sig_len);
    return true;
}

bool verify_host_registration(const std::array<uint8_t, kP256UncompressedPubKeySize> &pubkey_p256,
                              std::string_view device_id, const std::array<uint8_t, 32> &cert_fp,
                              const std::array<uint8_t, 32> &cookie, uint64_t timestamp_ms,
                              const uint8_t *sig, size_t sig_len)
{
    if (pubkey_p256[0] != 0x04 || sig == nullptr || sig_len < 64 || sig_len > 96) {
        return false;
    }
    UniqueParamBld bld(OSSL_PARAM_BLD_new());
    if (!bld) {
        return false;
    }
    if (OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) != 1
        || OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, pubkey_p256.data(), pubkey_p256.size())
            != 1) {
        return false;
    }
    UniqueParams params(OSSL_PARAM_BLD_to_param(bld.get()));
    UniquePkeyCtx pctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
    if (!params || !pctx || EVP_PKEY_fromdata_init(pctx.get()) != 1) {
        return false;
    }
    EVP_PKEY *raw_pkey = nullptr;
    if (EVP_PKEY_fromdata(pctx.get(), &raw_pkey, EVP_PKEY_PUBLIC_KEY, params.get()) != 1 || raw_pkey == nullptr) {
        return false;
    }
    UniquePkey pkey(raw_pkey);

    const std::vector<uint8_t> tbs = build_registration_tbs(device_id, cert_fp, cookie, timestamp_ms);
    UniqueMdCtx md_ctx(EVP_MD_CTX_new());
    if (!md_ctx || EVP_DigestVerifyInit(md_ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1) {
        return false;
    }
    return EVP_DigestVerify(md_ctx.get(), sig, sig_len, tbs.data(), tbs.size()) == 1;
}

void make_stateless_cookie(const std::array<uint8_t, 32> &cookie_secret, const WireEndpoint &src,
                           std::string_view device_id, uint64_t now_sec_bucket, std::array<uint8_t, 32> &out_cookie)
{
    std::vector<uint8_t> input;
    input.reserve(6 + 8 + 1 + device_id.size());
    append_endpoint(input, src);
    append_u64(input, now_sec_bucket);
    append_u8(input, static_cast<uint8_t>(device_id.size()));
    append_bytes(input, device_id.data(), device_id.size());

    unsigned int out_len = 0;
    if (HMAC(EVP_sha256(), cookie_secret.data(), static_cast<int>(cookie_secret.size()), input.data(), input.size(),
             out_cookie.data(), &out_len)
            == nullptr
        || out_len != 32) {
        out_cookie.fill(0);
    }
}

bool verify_stateless_cookie(const std::array<uint8_t, 32> &cookie_secret, const WireEndpoint &src,
                             std::string_view device_id, uint64_t now_sec_bucket,
                             const std::array<uint8_t, 32> &cookie)
{
    std::array<uint8_t, 32> expected{};
    make_stateless_cookie(cookie_secret, src, device_id, now_sec_bucket, expected);
    if (CRYPTO_memcmp(expected.data(), cookie.data(), 32) == 0) {
        return true;
    }
    if (now_sec_bucket > 0) {
        make_stateless_cookie(cookie_secret, src, device_id, now_sec_bucket - 1, expected);
        if (CRYPTO_memcmp(expected.data(), cookie.data(), 32) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace pf::net
