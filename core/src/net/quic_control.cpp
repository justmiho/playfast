#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#endif

#include "quic_control.h"

#include "../log.h"
#include "spake2.h"

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <vector>

namespace pf::net {

namespace {

constexpr uint8_t kAlpnWire[] = {10, 'p', 'l', 'a', 'y', 'f', 'a', 's', 't', '/', '1'};
constexpr char kAuthExporterLabel[] = "EXPORTER-playfast-auth-v1";
constexpr char kMediaExporterLabel[] = "EXPORTER-playfast-media-v1";

constexpr uint64_t kNsPerMs = 1000000ull;
constexpr uint64_t kNsPerSec = 1000000000ull;
constexpr uint64_t kIdleTimeoutNs = 10ull * kNsPerSec;
constexpr uint64_t kKeepaliveIntervalNs = 2ull * kNsPerSec;
constexpr uint64_t kRejectGraceNs = 2ull * kNsPerSec;
constexpr uint64_t kRateLimitWindowNs = 30ull * kNsPerSec;
constexpr size_t kMaxFailuresPerIp = 5;
constexpr size_t kMaxFailuresGlobal = 15;
constexpr size_t kMaxPendingHandshakes = 4;
constexpr size_t kCidLen = 12;
constexpr size_t kMaxConcurrentOutgoingBulkStreams = 4;

constexpr uint64_t kAppErrNormal = 0;
constexpr uint64_t kAppErrAuthFailed = 1;
constexpr uint64_t kAppErrProtocol = 2;
constexpr uint64_t kAppErrHostError = 3;
constexpr uint64_t kAppErrBusy = 4;
constexpr uint64_t kAppErrBulkCancelled = 5;

void ensure_ossl_crypto_init()
{
    static std::once_flag once;
    std::call_once(once, [] { ngtcp2_crypto_ossl_init(); });
}

struct SslCtxDeleter {
    void operator()(SSL_CTX *ctx) const { SSL_CTX_free(ctx); }
};
using UniqueSslCtx = std::unique_ptr<SSL_CTX, SslCtxDeleter>;

struct X509Deleter {
    void operator()(X509 *c) const { X509_free(c); }
};
using UniqueX509 = std::unique_ptr<X509, X509Deleter>;

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY *k) const { EVP_PKEY_free(k); }
};
using UniquePkey = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;

struct BioDeleter {
    void operator()(BIO *b) const { BIO_free(b); }
};
using UniqueBio = std::unique_ptr<BIO, BioDeleter>;

sockaddr_in endpoint_to_sockaddr(const Endpoint &ep)
{
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = ep.addr;
    sa.sin_port = ep.port;
    return sa;
}

bool random_bytes(uint8_t *out, size_t len)
{
    return RAND_bytes(out, static_cast<int>(len)) == 1;
}

uint32_t random_u32_nonzero()
{
    uint32_t v = 0;
    while (v == 0) {
        if (!random_bytes(reinterpret_cast<uint8_t *>(&v), sizeof(v))) {
            v = 1;
        }
    }
    return v;
}

void ngtcp2_rand_cb(uint8_t *dest, size_t destlen, const ngtcp2_rand_ctx *)
{
    if (!random_bytes(dest, destlen)) {
        std::memset(dest, 0x5a, destlen);
    }
}

int select_alpn_cb(SSL *, const unsigned char **out, unsigned char *outlen, const unsigned char *in, unsigned int inlen,
                   void *)
{
    if (SSL_select_next_proto(const_cast<unsigned char **>(out), outlen, kAlpnWire, sizeof(kAlpnWire), in, inlen)
        == OPENSSL_NPN_NEGOTIATED) {
        return SSL_TLSEXT_ERR_OK;
    }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}

UniqueSslCtx create_client_ssl_ctx(std::string &error)
{
    UniqueSslCtx ctx(SSL_CTX_new(TLS_client_method()));
    if (!ctx) {
        error = "SSL_CTX_new(TLS_client_method) failed";
        return nullptr;
    }
    if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1
        || SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1) {
        error = "failed to require TLS 1.3 on client SSL_CTX";
        return nullptr;
    }
    // 自签证书无 CA 链；对端真伪在握手完成后立即由可选证书指纹钉扎 + 通道绑定 SPAKE2 验证。
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_NONE, nullptr);
    if (SSL_CTX_set_alpn_protos(ctx.get(), kAlpnWire, sizeof(kAlpnWire)) != 0) {
        error = "SSL_CTX_set_alpn_protos failed";
        return nullptr;
    }
    return ctx;
}

UniqueSslCtx create_server_ssl_ctx(const HostIdentity &identity, std::string &error)
{
    UniqueSslCtx ctx(SSL_CTX_new(TLS_server_method()));
    if (!ctx) {
        error = "SSL_CTX_new(TLS_server_method) failed";
        return nullptr;
    }
    if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1
        || SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1) {
        error = "failed to require TLS 1.3 on server SSL_CTX";
        return nullptr;
    }
    UniqueBio cert_bio(BIO_new_mem_buf(identity.cert_pem.data(), static_cast<int>(identity.cert_pem.size())));
    UniqueBio key_bio(BIO_new_mem_buf(identity.key_pem.data(), static_cast<int>(identity.key_pem.size())));
    if (!cert_bio || !key_bio) {
        error = "BIO_new_mem_buf failed";
        return nullptr;
    }
    UniqueX509 cert(PEM_read_bio_X509(cert_bio.get(), nullptr, nullptr, nullptr));
    UniquePkey key(PEM_read_bio_PrivateKey(key_bio.get(), nullptr, nullptr, nullptr));
    if (!cert || !key) {
        error = "failed to parse host certificate or private key PEM";
        return nullptr;
    }
    if (SSL_CTX_use_certificate(ctx.get(), cert.get()) != 1 || SSL_CTX_use_PrivateKey(ctx.get(), key.get()) != 1
        || SSL_CTX_check_private_key(ctx.get()) != 1) {
        error = "failed to attach certificate/private key to server SSL_CTX";
        return nullptr;
    }
    SSL_CTX_set_alpn_select_cb(ctx.get(), select_alpn_cb, nullptr);
    return ctx;
}

void init_common_transport_params(ngtcp2_transport_params &params)
{
    ngtcp2_transport_params_default(&params);
    // RFC 9443 强制要求：与自研媒体面共用 UDP 端口时绝不开启 QUIC Bit Greasing。
    params.grease_quic_bit = 0;
    // 媒体走自研 UDP 协议，绝不启用 QUIC DATAGRAM。
    params.max_datagram_frame_size = 0;
    params.max_idle_timeout = kIdleTimeoutNs;
    params.initial_max_streams_bidi = 8;
    params.initial_max_streams_uni = 16;
    params.initial_max_data = 16 * 1024 * 1024;
    params.initial_max_stream_data_bidi_local = 1024 * 1024;
    params.initial_max_stream_data_bidi_remote = 1024 * 1024;
    params.initial_max_stream_data_uni = 2 * 1024 * 1024;
    params.active_connection_id_limit = 4;
}

bool export_tls_secret(SSL *ssl, const char *label, uint8_t out[32])
{
    return SSL_export_keying_material(ssl, out, 32, label, std::strlen(label), nullptr, 0, 0) == 1;
}

bool derive_media_session_keys(const uint8_t media_exporter[32], const uint8_t spake_secret[32], MediaSessionKeys &out)
{
    auto derive_dir = [&](const char *tag, std::array<uint8_t, 32> &dst) -> bool {
        uint8_t input[3 + 32];
        std::memcpy(input, tag, 3);
        std::memcpy(input + 3, spake_secret, 32);
        unsigned int len = 0;
        const bool ok = HMAC(EVP_sha256(), media_exporter, 32, input, sizeof(input), dst.data(), &len) != nullptr
            && len == 32;
        OPENSSL_cleanse(input, sizeof(input));
        return ok;
    };
    return derive_dir("h2c", out.host_to_client) && derive_dir("c2h", out.client_to_host);
}

// 指针稳定的 QUIC Stream 发送队列：
// ngtcp2 要求在 acked_stream_data_offset 确认之前，已交出去的 stream 字节缓冲区地址和内容都不得变动。
class StreamTxQueue {
public:
    static constexpr size_t kMaxQueuedBytes = 4u << 20;

    bool enqueue(std::vector<uint8_t> bytes, bool enforce_cap = false)
    {
        if (bytes.empty()) {
            return true;
        }
        if (enforce_cap && queued_bytes_ + bytes.size() > kMaxQueuedBytes) {
            return false;
        }
        Chunk c;
        c.stream_offset = total_enqueued_;
        c.bytes = std::move(bytes);
        total_enqueued_ += c.bytes.size();
        queued_bytes_ += c.bytes.size();
        chunks_.push_back(std::move(c));
        return true;
    }

    size_t queued_bytes() const { return queued_bytes_; }

    bool has_unsent() const { return send_cursor_ < chunks_.size(); }
    bool is_last_unsent_chunk() const { return send_cursor_ + 1 == chunks_.size(); }

    void peek_unsent(const uint8_t *&ptr, size_t &len) const
    {
        const Chunk &c = chunks_[send_cursor_];
        ptr = c.bytes.data() + c.sent;
        len = c.bytes.size() - c.sent;
    }

    void advance_sent(size_t n)
    {
        Chunk &c = chunks_[send_cursor_];
        c.sent += n;
        if (c.sent >= c.bytes.size()) {
            ++send_cursor_;
        }
    }

    void on_acked(uint64_t offset, uint64_t datalen)
    {
        const uint64_t end = offset + datalen;
        if (end > acked_end_) {
            acked_end_ = end;
        }
        while (!chunks_.empty() && chunks_.front().stream_offset + chunks_.front().bytes.size() <= acked_end_) {
            const size_t sz = chunks_.front().bytes.size();
            queued_bytes_ = queued_bytes_ >= sz ? queued_bytes_ - sz : 0;
            chunks_.pop_front();
            if (send_cursor_ > 0) {
                --send_cursor_;
            }
        }
    }

    bool all_acked() const { return chunks_.empty(); }

    void clear()
    {
        chunks_.clear();
        send_cursor_ = 0;
        total_enqueued_ = 0;
        acked_end_ = 0;
        queued_bytes_ = 0;
    }

private:
    struct Chunk {
        uint64_t stream_offset = 0;
        size_t sent = 0;
        std::vector<uint8_t> bytes;
    };

    std::deque<Chunk> chunks_;
    size_t send_cursor_ = 0;
    uint64_t total_enqueued_ = 0;
    uint64_t acked_end_ = 0;
    size_t queued_bytes_ = 0;
};

struct CidKey {
    std::array<uint8_t, NGTCP2_MAX_CIDLEN> data{};
    size_t len = 0;

    static CidKey from_raw(const uint8_t *p, size_t n)
    {
        CidKey k;
        k.len = std::min<size_t>(n, NGTCP2_MAX_CIDLEN);
        if (k.len > 0) {
            std::memcpy(k.data.data(), p, k.len);
        }
        return k;
    }

    static CidKey from_cid(const ngtcp2_cid &c) { return from_raw(c.data, c.datalen); }

    bool operator<(const CidKey &other) const
    {
        if (len != other.len) {
            return len < other.len;
        }
        return std::memcmp(data.data(), other.data.data(), len) < 0;
    }

    bool operator==(const CidKey &other) const
    {
        return len == other.len && std::memcmp(data.data(), other.data.data(), len) == 0;
    }
};

void emit_connection_close(ngtcp2_conn *conn, const Endpoint &remote, uint64_t app_error, const char *reason,
                           uint64_t now_ns, const SendDatagramFn &send)
{
    if (conn == nullptr || ngtcp2_conn_in_closing_period(conn) || ngtcp2_conn_in_draining_period(conn)) {
        return;
    }
    ngtcp2_ccerr ccerr{};
    ngtcp2_ccerr_set_application_error(&ccerr, app_error, reinterpret_cast<const uint8_t *>(reason),
                                       reason != nullptr ? std::strlen(reason) : 0);
    ngtcp2_pkt_info pi{};
    uint8_t buf[NGTCP2_MAX_UDP_PAYLOAD_SIZE];
    const ngtcp2_ssize n =
        ngtcp2_conn_write_connection_close(conn, nullptr, &pi, buf, sizeof(buf), &ccerr, now_ns);
    if (n > 0) {
        send(remote, buf, static_cast<size_t>(n));
    }
}

struct OutgoingBulkStream {
    int64_t stream_id = -1;
    BulkChunkPullFn pull_fn;
    StreamTxQueue tx;
    bool eof_pulled = false;
    bool fin_sent = false;
    bool aborted = false;
};

void flush_conn(ngtcp2_conn *conn, int64_t stream_id, StreamTxQueue &tx, const Endpoint &remote, uint64_t now_ns,
                const SendDatagramFn &send, std::map<int64_t, OutgoingBulkStream> *bulk_streams = nullptr,
                bool *out_bulk_progress = nullptr)
{
    if (out_bulk_progress != nullptr) {
        *out_bulk_progress = false;
    }
    if (conn == nullptr || ngtcp2_conn_in_closing_period(conn) || ngtcp2_conn_in_draining_period(conn)) {
        return;
    }
    uint8_t buf[NGTCP2_MAX_UDP_PAYLOAD_SIZE];
    ngtcp2_pkt_info pi{};
    constexpr int kMaxBurstPackets = 32;
    int sent_packets = 0;
    bool write_more_pending = false;
    for (int guard = 0; guard < kMaxBurstPackets * 8 && (sent_packets < kMaxBurstPackets || write_more_pending);
         ++guard) {
        ngtcp2_ssize nwrite = 0;
        if (stream_id >= 0 && tx.has_unsent()) {
            const uint8_t *ptr = nullptr;
            size_t len = 0;
            tx.peek_unsent(ptr, len);
            ngtcp2_vec vec{const_cast<uint8_t *>(ptr), len};
            ngtcp2_ssize wdatalen = 0;
            nwrite = ngtcp2_conn_writev_stream(conn, nullptr, &pi, buf, sizeof(buf), &wdatalen, 0, stream_id, &vec, 1,
                                               now_ns);
            if (nwrite < 0) {
                if (nwrite == NGTCP2_ERR_WRITE_MORE) {
                    if (wdatalen > 0) {
                        tx.advance_sent(static_cast<size_t>(wdatalen));
                    }
                    write_more_pending = true;
                    continue;
                }
                break;
            }
            if (wdatalen > 0) {
                tx.advance_sent(static_cast<size_t>(wdatalen));
            }
        } else {
            bool attempted_bulk = false;
            if (bulk_streams != nullptr && !bulk_streams->empty()) {
                constexpr size_t kBulkBufferWatermark = 256 * 1024;
                for (auto &kv : *bulk_streams) {
                    OutgoingBulkStream &bs = kv.second;
                    if (bs.aborted || bs.fin_sent) {
                        continue;
                    }
                    while (!bs.eof_pulled && bs.tx.queued_bytes() < kBulkBufferWatermark) {
                        std::vector<uint8_t> chunk;
                        bool eof = false;
                        if (!bs.pull_fn || !bs.pull_fn(chunk, eof)) {
                            bs.aborted = true;
                            ngtcp2_conn_shutdown_stream_write(conn, 0, bs.stream_id, kAppErrBulkCancelled);
                            break;
                        }
                        if (!chunk.empty()) {
                            bs.tx.enqueue(std::move(chunk));
                        }
                        if (eof) {
                            bs.eof_pulled = true;
                            break;
                        }
                        if (chunk.empty()) {
                            break;
                        }
                    }
                    if (bs.aborted || bs.fin_sent) {
                        continue;
                    }
                    if (bs.tx.has_unsent()) {
                        const uint8_t *ptr = nullptr;
                        size_t len = 0;
                        bs.tx.peek_unsent(ptr, len);
                        const bool attach_fin = bs.eof_pulled && bs.tx.is_last_unsent_chunk();
                        const uint32_t wflags = attach_fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : 0u;
                        ngtcp2_vec vec{const_cast<uint8_t *>(ptr), len};
                        ngtcp2_ssize wdatalen = 0;
                        nwrite = ngtcp2_conn_writev_stream(conn, nullptr, &pi, buf, sizeof(buf), &wdatalen, wflags,
                                                           bs.stream_id, &vec, 1, now_ns);
                        if (nwrite == NGTCP2_ERR_WRITE_MORE) {
                            if (wdatalen > 0) {
                                bs.tx.advance_sent(static_cast<size_t>(wdatalen));
                                if (attach_fin && static_cast<size_t>(wdatalen) == len) {
                                    bs.fin_sent = true;
                                }
                            }
                            attempted_bulk = true;
                            nwrite = -1;
                            break;
                        }
                        if (nwrite > 0) {
                            if (wdatalen > 0) {
                                bs.tx.advance_sent(static_cast<size_t>(wdatalen));
                                if (attach_fin && static_cast<size_t>(wdatalen) == len) {
                                    bs.fin_sent = true;
                                }
                            }
                            attempted_bulk = true;
                            break;
                        }
                        nwrite = 0;
                    } else if (bs.eof_pulled && !bs.fin_sent) {
                        ngtcp2_ssize wdatalen = 0;
                        nwrite = ngtcp2_conn_writev_stream(conn, nullptr, &pi, buf, sizeof(buf), &wdatalen,
                                                           NGTCP2_WRITE_STREAM_FLAG_FIN, bs.stream_id, nullptr, 0,
                                                           now_ns);
                        if (nwrite == NGTCP2_ERR_WRITE_MORE) {
                            if (wdatalen >= 0) {
                                bs.fin_sent = true;
                            }
                            attempted_bulk = true;
                            nwrite = -1;
                            break;
                        }
                        if (nwrite > 0) {
                            if (wdatalen >= 0) {
                                bs.fin_sent = true;
                            }
                            attempted_bulk = true;
                            break;
                        }
                        nwrite = 0;
                    }
                }
            }
            if (attempted_bulk && nwrite == -1) {
                write_more_pending = true;
                continue;
            }
            if (!attempted_bulk) {
                nwrite = ngtcp2_conn_write_pkt(conn, nullptr, &pi, buf, sizeof(buf), now_ns);
                if (nwrite < 0) {
                    if (nwrite == NGTCP2_ERR_WRITE_MORE) {
                        write_more_pending = true;
                        continue;
                    }
                    break;
                }
            }
        }
        write_more_pending = false;
        if (nwrite == 0) {
            break;
        }
        send(remote, buf, static_cast<size_t>(nwrite));
        ++sent_packets;
    }
    if (out_bulk_progress != nullptr && sent_packets >= kMaxBurstPackets && bulk_streams != nullptr) {
        for (const auto &kv : *bulk_streams) {
            const OutgoingBulkStream &bs = kv.second;
            if (!bs.aborted && !bs.fin_sent && (bs.tx.has_unsent() || !bs.eof_pulled)) {
                *out_bulk_progress = true;
                break;
            }
        }
    }
    ngtcp2_conn_update_pkt_tx_time(conn, now_ns);
}

} // namespace

// ============================================================================
// QuicControlClient
// ============================================================================

struct QuicControlClient::Impl {
    QuicClientConfig config;
    UniqueSslCtx ssl_ctx;
    SSL *ssl = nullptr;
    ngtcp2_crypto_ossl_ctx *ossl_ctx = nullptr;
    ngtcp2_conn *conn = nullptr;
    ngtcp2_crypto_conn_ref conn_ref{};

    State state = State::idle;
    pf_result error_result = PF_OK;
    std::string error_message;
    bool auth_rejected = false;

    int64_t control_stream_id = -1;
    StreamTxQueue tx;
    std::map<int64_t, OutgoingBulkStream> bulk_tx_streams;
    bool bulk_more_to_flush = false;
    ControlFrameDecoder rx_decoder;
    Spake2Session spake;
    std::array<uint8_t, 32> auth_exporter{};
    std::array<uint8_t, 32> media_exporter{};
    std::array<uint8_t, 32> pending_session_secret{};
    QuicClientSessionInfo session_info;
    uint64_t last_keepalive_ns = 0;
    uint64_t keepalive_seq = 0;
    bool need_close_send = false;
    uint64_t pending_close_err = kAppErrNormal;
    std::string pending_close_reason;

    ~Impl() { destroy_conn(); }

    void destroy_conn()
    {
        if (ssl != nullptr) {
            SSL_set_app_data(ssl, nullptr);
        }
        if (conn != nullptr) {
            ngtcp2_conn_del(conn);
            conn = nullptr;
        }
        if (ossl_ctx != nullptr) {
            ngtcp2_crypto_ossl_ctx_del(ossl_ctx);
            ossl_ctx = nullptr;
        }
        if (ssl != nullptr) {
            SSL_free(ssl);
            ssl = nullptr;
        }
        spake.reset();
        OPENSSL_cleanse(auth_exporter.data(), auth_exporter.size());
        OPENSSL_cleanse(media_exporter.data(), media_exporter.size());
        OPENSSL_cleanse(pending_session_secret.data(), pending_session_secret.size());
        tx.clear();
        bulk_tx_streams.clear();
        bulk_more_to_flush = false;
        rx_decoder.clear();
        control_stream_id = -1;
    }

    void fail(pf_result code, const std::string &msg, bool rejected, uint64_t app_err)
    {
        if (state == State::failed || state == State::closed) {
            return;
        }
        state = State::failed;
        error_result = code;
        error_message = msg;
        auth_rejected = rejected;
        need_close_send = true;
        pending_close_err = app_err;
        pending_close_reason = msg;
    }

    static ngtcp2_conn *get_conn_cb(ngtcp2_crypto_conn_ref *ref)
    {
        return static_cast<Impl *>(ref->user_data)->conn;
    }

    static int get_new_cid_cb(ngtcp2_conn *, ngtcp2_cid *cid, uint8_t *token, size_t cidlen, void *)
    {
        if (!random_bytes(cid->data, cidlen) || !random_bytes(token, NGTCP2_STATELESS_RESET_TOKENLEN)) {
            return NGTCP2_ERR_CALLBACK_FAILURE;
        }
        cid->datalen = cidlen;
        return 0;
    }

    static int handshake_completed_cb(ngtcp2_conn *, void *user_data)
    {
        return static_cast<Impl *>(user_data)->on_handshake_completed();
    }

    static int recv_stream_data_cb(ngtcp2_conn *conn, uint32_t flags, int64_t stream_id, uint64_t, const uint8_t *data,
                                   size_t datalen, void *user_data, void *)
    {
        ngtcp2_conn_extend_max_stream_offset(conn, stream_id, datalen);
        ngtcp2_conn_extend_max_offset(conn, datalen);
        const bool fin = (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0;
        return static_cast<Impl *>(user_data)->on_stream_data(stream_id, data, datalen, fin);
    }

    static int acked_stream_data_cb(ngtcp2_conn *, int64_t stream_id, uint64_t offset, uint64_t datalen,
                                    void *user_data, void *)
    {
        auto *self = static_cast<Impl *>(user_data);
        if (stream_id == self->control_stream_id) {
            self->tx.on_acked(offset, datalen);
        } else if (auto it = self->bulk_tx_streams.find(stream_id); it != self->bulk_tx_streams.end()) {
            it->second.tx.on_acked(offset, datalen);
        }
        return 0;
    }

    static int stream_close_cb(ngtcp2_conn *conn, uint32_t flags, int64_t stream_id, uint64_t, void *user_data, void *)
    {
        auto *self = static_cast<Impl *>(user_data);
        self->bulk_tx_streams.erase(stream_id);
        // 服务端发起的单向流：bit 1 == 1 (uni), bit 0 == 1 (server-initiated)。
        if ((stream_id & 0x03) == 0x03) {
            ngtcp2_conn_extend_max_streams_uni(conn, 1);
            const bool aborted = (flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) != 0;
            if (self->state == State::authenticated && self->config.on_bulk_stream_closed) {
                self->config.on_bulk_stream_closed(stream_id, aborted);
            }
        }
        return 0;
    }

    int on_handshake_completed()
    {
        if (state != State::connecting) {
            return 0;
        }
        // 1. 取对端叶子证书并计算 SHA-256 指纹；如有预期指纹则立刻强校验。
        UniqueX509 peer_cert(SSL_get1_peer_certificate(ssl));
        if (!peer_cert) {
            fail(PF_ERR_AUTH, "host did not present a TLS certificate", true, kAppErrAuthFailed);
            return 0;
        }
        session_info.peer_cert_fingerprint = compute_x509_fingerprint_hex(peer_cert.get());
        if (session_info.peer_cert_fingerprint.size() != kCertFingerprintHexLen) {
            fail(PF_ERR_AUTH, "failed to compute host certificate fingerprint", true, kAppErrAuthFailed);
            return 0;
        }
        if (!config.expected_cert_fingerprint.empty()) {
            const std::string expected = normalize_fingerprint(config.expected_cert_fingerprint);
            if (CRYPTO_memcmp(expected.data(), session_info.peer_cert_fingerprint.data(), kCertFingerprintHexLen) != 0) {
                fail(PF_ERR_AUTH, "host certificate fingerprint mismatch", true, kAppErrAuthFailed);
                return 0;
            }
        }

        // 2. 从 TLS 1.3 导出通道绑定密钥（认证用）与媒体基础密钥（M2 第 6 步用）。
        if (!export_tls_secret(ssl, kAuthExporterLabel, auth_exporter.data())
            || !export_tls_secret(ssl, kMediaExporterLabel, media_exporter.data())) {
            fail(PF_ERR_INTERNAL, "SSL_export_keying_material failed", false, kAppErrProtocol);
            return 0;
        }

        // 3. 打开双向控制流（Stream 0）并发出 AuthInit（含 SPAKE2 pA）。
        if (ngtcp2_conn_open_bidi_stream(conn, &control_stream_id, nullptr) != 0) {
            fail(PF_ERR_CONNECTION, "failed to open QUIC control stream", false, kAppErrProtocol);
            return 0;
        }

        AuthInitMsg init;
        init.control_version = kControlProtocolVersion;
        init.client_codec_mask = config.client_codec_mask;
        init.preferred_codec = config.preferred_codec;
        init.preferred_chroma = config.preferred_chroma;
        init.use_owner_secret = is_valid_owner_secret(config.access_code);
        init.preferred_bitrate_kbps = config.preferred_bitrate_kbps;
        init.media_client_id = config.media_client_id;
        init.expected_device_id = config.expected_device_id;
        std::string err;
        if (!spake.start(Spake2Session::Role::client, config.access_code, init.spake_pa.data(), err)) {
            fail(PF_ERR_INTERNAL, "SPAKE2 start failed: " + err, false, kAppErrProtocol);
            return 0;
        }

        tx.enqueue(encode_auth_init(init));
        state = State::authenticating;
        return 0;
    }

    int on_stream_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
    {
        if (stream_id != control_stream_id) {
            if ((stream_id & 0x03) == 0x03 && state == State::authenticated && config.on_bulk_stream_data) {
                config.on_bulk_stream_data(stream_id, data, len, fin);
            }
            return 0;
        }
        if (!rx_decoder.feed(data, len)) {
            fail(PF_ERR_CONNECTION, "control stream buffer overflow", false, kAppErrProtocol);
            return 0;
        }
        DecodedControlFrame frame;
        bool proto_err = false;
        while (rx_decoder.next(frame, proto_err)) {
            handle_control_frame(frame);
            if (state == State::failed || state == State::closed) {
                break;
            }
        }
        if (proto_err) {
            fail(PF_ERR_CONNECTION, "malformed control frame from host", false, kAppErrProtocol);
        }
        return 0;
    }

    void handle_control_frame(const DecodedControlFrame &frame)
    {
        switch (frame.type) {
        case ControlMessageType::auth_challenge: {
            if (state != State::authenticating) {
                return;
            }
            AuthChallengeMsg msg;
            if (!decode_auth_challenge(frame.payload.data(), frame.payload.size(), msg)) {
                fail(PF_ERR_CONNECTION, "malformed AuthChallenge from host", false, kAppErrProtocol);
                return;
            }
            if (msg.status != AuthStatus::ok) {
                const std::string reason =
                    msg.reason.empty() ? std::string(auth_status_string(msg.status)) : msg.reason;
                fail(auth_status_to_pf_result(msg.status), reason, true, kAppErrAuthFailed);
                return;
            }
            if (!is_valid_device_id(msg.host_device_id)) {
                fail(PF_ERR_AUTH, "host returned invalid device ID", true, kAppErrAuthFailed);
                return;
            }
            if (!config.expected_device_id.empty() && msg.host_device_id != config.expected_device_id) {
                fail(PF_ERR_AUTH,
                     "device ID mismatch (expected " + config.expected_device_id + ", got " + msg.host_device_id + ")",
                     true, kAppErrAuthFailed);
                return;
            }
            const uint32_t required_bit = msg.negotiated_chroma_444
                ? codec_to_bit_444(msg.negotiated_codec)
                : codec_to_bit(msg.negotiated_codec);
            if (msg.negotiated_codec == 0 || (required_bit & config.client_codec_mask) == 0
                || (config.preferred_chroma == PF_CHROMA_444_STRICT && !msg.negotiated_chroma_444)) {
                fail(PF_ERR_UNSUPPORTED, "host selected unsupported codec or chroma mode", true, kAppErrAuthFailed);
                return;
            }

            uint8_t local_confirm[Spake2Session::kConfirmSize] = {};
            uint8_t expected_host_confirm[Spake2Session::kConfirmSize] = {};
            std::string err;
            if (!spake.finish(msg.spake_pb.data(), auth_exporter.data(), msg.host_device_id, local_confirm,
                              expected_host_confirm, pending_session_secret.data(), err)) {
                fail(PF_ERR_AUTH, "SPAKE2 verification failed: " + err, true, kAppErrAuthFailed);
                return;
            }
            const bool host_ok = Spake2Session::verify_confirm(expected_host_confirm, msg.confirm_host.data());
            OPENSSL_cleanse(expected_host_confirm, sizeof(expected_host_confirm));
            if (!host_ok) {
                OPENSSL_cleanse(local_confirm, sizeof(local_confirm));
                fail(PF_ERR_AUTH, "invalid access code or channel authentication mismatch", true, kAppErrAuthFailed);
                return;
            }

            session_info.host_device_id = msg.host_device_id;
            session_info.host_codec_mask = msg.host_codec_mask & kCodecMaskAll;
            session_info.negotiated_codec = msg.negotiated_codec;
            session_info.negotiated_chroma_444 = msg.negotiated_chroma_444;
            session_info.negotiated_bitrate_kbps = msg.negotiated_bitrate_kbps;
            session_info.reference_window = msg.reference_window;
            session_info.can_recover = msg.can_recover;
            session_info.stream_id = msg.stream_id;

            AuthVerifyMsg verify;
            std::memcpy(verify.confirm_client.data(), local_confirm, sizeof(local_confirm));
            OPENSSL_cleanse(local_confirm, sizeof(local_confirm));
            tx.enqueue(encode_auth_verify(verify));
            if (config.initial_view_width != 0 && config.initial_view_height != 0) {
                tx.enqueue(encode_set_view_size(SetViewSizeMsg{config.initial_view_width, config.initial_view_height}));
            }
            break;
        }
        case ControlMessageType::auth_result: {
            if (state != State::authenticating) {
                return;
            }
            AuthResultMsg msg;
            if (!decode_auth_result(frame.payload.data(), frame.payload.size(), msg)) {
                fail(PF_ERR_CONNECTION, "malformed AuthResult from host", false, kAppErrProtocol);
                return;
            }
            if (msg.status != AuthStatus::ok) {
                const std::string reason =
                    msg.reason.empty() ? std::string(auth_status_string(msg.status)) : msg.reason;
                fail(auth_status_to_pf_result(msg.status), reason, true, kAppErrAuthFailed);
                return;
            }
            if (!derive_media_session_keys(media_exporter.data(), pending_session_secret.data(),
                                           session_info.media_keys)) {
                fail(PF_ERR_INTERNAL, "failed to derive media session keys", false, kAppErrProtocol);
                return;
            }
            OPENSSL_cleanse(pending_session_secret.data(), pending_session_secret.size());
            session_info.stream_id = msg.stream_id;
            session_info.negotiated_codec = msg.negotiated_codec;
            session_info.negotiated_chroma_444 = msg.negotiated_chroma_444;
            session_info.host_name = msg.host_name;
            session_info.host_platform = msg.host_platform;
            state = State::authenticated;
            break;
        }
        case ControlMessageType::keepalive: {
            // 收到对端保活即可，无需额外处理。
            break;
        }
        case ControlMessageType::host_error: {
            HostErrorMsg msg;
            if (decode_host_error(frame.payload.data(), frame.payload.size(), msg)) {
                const pf_result code = msg.error_code < 0 ? static_cast<pf_result>(msg.error_code) : PF_ERR_DEVICE;
                fail(code, msg.reason.empty() ? "host reported a fatal error" : msg.reason, true, kAppErrHostError);
            }
            break;
        }
        case ControlMessageType::cursor_shape: {
            if (state == State::authenticated && config.on_cursor_shape) {
                CursorShapeMsg msg;
                if (decode_cursor_shape(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_cursor_shape(msg);
                }
            }
            break;
        }
        case ControlMessageType::input_state: {
            if (state == State::authenticated && config.on_input_state) {
                InputStateMsg msg;
                if (decode_input_state(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_input_state(msg);
                }
            }
            break;
        }
        case ControlMessageType::clipboard: {
            if (state == State::authenticated && config.on_clipboard) {
                ClipboardMsg msg;
                if (decode_clipboard(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_clipboard(msg);
                }
            }
            break;
        }
        case ControlMessageType::display_list: {
            if (state == State::authenticated && config.on_display_list) {
                DisplayListMsg msg;
                if (decode_display_list(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_display_list(msg);
                }
            }
            break;
        }
        case ControlMessageType::stream_capabilities: {
            if (state == State::authenticated && config.on_stream_capabilities) {
                StreamCapabilitiesMsg msg;
                if (decode_stream_capabilities(frame.payload.data(), frame.payload.size(), msg)) {
                    session_info.host_codec_mask = msg.host_codec_mask;
                    if (msg.active_codec != 0) {
                        session_info.negotiated_codec = msg.active_codec;
                        session_info.negotiated_chroma_444 = msg.active_chroma_444;
                    }
                    config.on_stream_capabilities(msg);
                }
            }
            break;
        }
        case ControlMessageType::display_modes: {
            if (state == State::authenticated && config.on_display_modes) {
                DisplayModesMsg msg;
                if (decode_display_modes(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_display_modes(msg);
                }
            }
            break;
        }
        case ControlMessageType::lock_state: {
            if (state == State::authenticated && config.on_lock_state) {
                LockStateMsg msg;
                if (decode_lock_state(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_lock_state(msg);
                }
            }
            break;
        }
        case ControlMessageType::unlock_result: {
            if (state == State::authenticated && config.on_unlock_result) {
                UnlockResultMsg msg;
                if (decode_unlock_result(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_unlock_result(msg);
                }
            }
            break;
        }
        case ControlMessageType::privacy_state: {
            if (state == State::authenticated && config.on_privacy_state) {
                PrivacyStateMsg msg;
                if (decode_privacy_state(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_privacy_state(msg);
                }
            }
            break;
        }
        case ControlMessageType::file_clipboard_manifest: {
            if (state == State::authenticated && config.on_file_clipboard_manifest) {
                FileClipboardManifestMsg msg;
                if (decode_file_clipboard_manifest(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_file_clipboard_manifest(msg);
                }
            }
            break;
        }
        case ControlMessageType::file_pull_request: {
            if (state == State::authenticated && config.on_file_pull_request) {
                FilePullRequestMsg msg;
                if (decode_file_pull_request(frame.payload.data(), frame.payload.size(), msg)) {
                    config.on_file_pull_request(msg);
                }
            }
            break;
        }
        case ControlMessageType::agent_session: {
            if (state == State::authenticated && config.on_agent_message) {
                config.on_agent_message(std::move(frame.payload));
            }
            break;
        }
        default:
            break;
        }
    }

    void maybe_send_pending_close(uint64_t now_ns, const SendDatagramFn &send)
    {
        if (need_close_send && conn != nullptr) {
            need_close_send = false;
            emit_connection_close(conn, config.remote, pending_close_err, pending_close_reason.c_str(), now_ns, send);
        }
    }
};

QuicControlClient::QuicControlClient() : impl_(std::make_unique<Impl>()) {}
QuicControlClient::~QuicControlClient() = default;

bool QuicControlClient::start(const QuicClientConfig &config, uint64_t now_ns, const SendDatagramFn &send,
                              std::string &error)
{
    ensure_ossl_crypto_init();
    impl_->destroy_conn();
    impl_->config = config;
    impl_->state = State::idle;
    impl_->error_result = PF_OK;
    impl_->error_message.clear();
    impl_->auth_rejected = false;
    impl_->session_info = {};
    impl_->last_keepalive_ns = now_ns;
    impl_->keepalive_seq = 0;
    impl_->need_close_send = false;

    if (!is_valid_pairing_or_owner_secret(config.access_code)) {
        error = "access_code must be 8 ASCII alphanumeric characters or a valid owner_secret";
        return false;
    }
    if (!config.expected_device_id.empty() && !is_valid_device_id(config.expected_device_id)) {
        error = "expected device_id must be 9..32 ASCII digits";
        return false;
    }
    if (!config.expected_cert_fingerprint.empty() && !is_valid_cert_fingerprint(config.expected_cert_fingerprint)) {
        error = "expected cert_fingerprint must be 64 hex characters";
        return false;
    }
    if (config.client_codec_mask == 0) {
        error = "client has no usable hardware video decoder";
        return false;
    }

    impl_->ssl_ctx = create_client_ssl_ctx(error);
    if (!impl_->ssl_ctx) {
        return false;
    }
    impl_->ssl = SSL_new(impl_->ssl_ctx.get());
    if (!impl_->ssl) {
        error = "SSL_new failed";
        return false;
    }
    SSL_set_connect_state(impl_->ssl);
    if (ngtcp2_crypto_ossl_configure_client_session(impl_->ssl) != 0) {
        error = "ngtcp2_crypto_ossl_configure_client_session failed";
        impl_->destroy_conn();
        return false;
    }
    impl_->conn_ref.get_conn = &Impl::get_conn_cb;
    impl_->conn_ref.user_data = impl_.get();
    SSL_set_app_data(impl_->ssl, &impl_->conn_ref);

    if (ngtcp2_crypto_ossl_ctx_new(&impl_->ossl_ctx, impl_->ssl) != 0) {
        error = "ngtcp2_crypto_ossl_ctx_new failed";
        impl_->destroy_conn();
        return false;
    }

    ngtcp2_cid dcid{};
    ngtcp2_cid scid{};
    dcid.datalen = kCidLen;
    scid.datalen = kCidLen;
    if (!random_bytes(dcid.data, dcid.datalen) || !random_bytes(scid.data, scid.datalen)) {
        error = "RAND_bytes failed for QUIC CID";
        impl_->destroy_conn();
        return false;
    }

    sockaddr_in local_sa = endpoint_to_sockaddr(config.local);
    sockaddr_in remote_sa = endpoint_to_sockaddr(config.remote);
    ngtcp2_path path{};
    path.local.addr = reinterpret_cast<ngtcp2_sockaddr *>(&local_sa);
    path.local.addrlen = sizeof(local_sa);
    path.remote.addr = reinterpret_cast<ngtcp2_sockaddr *>(&remote_sa);
    path.remote.addrlen = sizeof(remote_sa);

    ngtcp2_callbacks cbs{};
    cbs.client_initial = ngtcp2_crypto_client_initial_cb;
    cbs.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
    cbs.handshake_completed = &Impl::handshake_completed_cb;
    cbs.encrypt = ngtcp2_crypto_encrypt_cb;
    cbs.decrypt = ngtcp2_crypto_decrypt_cb;
    cbs.hp_mask = ngtcp2_crypto_hp_mask_cb;
    cbs.recv_stream_data = &Impl::recv_stream_data_cb;
    cbs.acked_stream_data_offset = &Impl::acked_stream_data_cb;
    cbs.stream_close = &Impl::stream_close_cb;
    cbs.recv_retry = ngtcp2_crypto_recv_retry_cb;
    cbs.rand = &ngtcp2_rand_cb;
    cbs.get_new_connection_id = &Impl::get_new_cid_cb;
    cbs.update_key = ngtcp2_crypto_update_key_cb;
    cbs.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
    cbs.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
    cbs.get_path_challenge_data = ngtcp2_crypto_get_path_challenge_data_cb;
    cbs.version_negotiation = ngtcp2_crypto_version_negotiation_cb;

    ngtcp2_settings settings{};
    ngtcp2_settings_default(&settings);
    settings.initial_ts = now_ns;
    settings.initial_rtt = 100ull * kNsPerMs;
    settings.handshake_timeout = config.handshake_timeout_ms * kNsPerMs;

    ngtcp2_transport_params params{};
    init_common_transport_params(params);

    const int rv = ngtcp2_conn_client_new(&impl_->conn, &dcid, &scid, &path, NGTCP2_PROTO_VER_V1, &cbs, &settings,
                                          &params, nullptr, impl_.get());
    if (rv != 0) {
        error = std::string("ngtcp2_conn_client_new failed: ") + ngtcp2_strerror(rv);
        impl_->destroy_conn();
        return false;
    }
    ngtcp2_conn_set_tls_native_handle(impl_->conn, impl_->ossl_ctx);

    impl_->state = State::connecting;
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

void QuicControlClient::on_packet(const Endpoint &from, const uint8_t *data, size_t size, uint64_t now_ns,
                                  const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state == State::closed || impl_->state == State::failed) {
        return;
    }
    if (from != impl_->config.remote) {
        return;
    }

    sockaddr_in local_sa = endpoint_to_sockaddr(impl_->config.local);
    sockaddr_in remote_sa = endpoint_to_sockaddr(from);
    ngtcp2_path path{};
    path.local.addr = reinterpret_cast<ngtcp2_sockaddr *>(&local_sa);
    path.local.addrlen = sizeof(local_sa);
    path.remote.addr = reinterpret_cast<ngtcp2_sockaddr *>(&remote_sa);
    path.remote.addrlen = sizeof(remote_sa);
    ngtcp2_pkt_info pi{};

    const int rv = ngtcp2_conn_read_pkt(impl_->conn, &path, &pi, data, size, now_ns);
    if (rv != 0) {
        if (rv == NGTCP2_ERR_DRAINING || rv == NGTCP2_ERR_CLOSING) {
            if (impl_->state != State::failed) {
                const ngtcp2_ccerr *ccerr = ngtcp2_conn_get_ccerr(impl_->conn);
                std::string reason = "host closed control connection";
                if (ccerr != nullptr && ccerr->reason != nullptr && ccerr->reasonlen > 0) {
                    reason.assign(reinterpret_cast<const char *>(ccerr->reason), ccerr->reasonlen);
                }
                const bool application = ccerr != nullptr && ccerr->type == NGTCP2_CCERR_TYPE_APPLICATION;
                const bool busy = application && ccerr->error_code == kAppErrBusy;
                const bool rejected = busy || (application && ccerr->error_code == kAppErrAuthFailed);
                impl_->state = State::closed;
                impl_->error_result = busy ? PF_ERR_BUSY : (rejected ? PF_ERR_AUTH : PF_ERR_CONNECTION);
                impl_->error_message = reason;
                impl_->auth_rejected = rejected;
            }
            return;
        }
        if (rv == NGTCP2_ERR_DROP_CONN) {
            impl_->fail(PF_ERR_CONNECTION, "QUIC connection dropped by peer", false, kAppErrProtocol);
            return;
        }
        // 非关键解包错（例如延迟重放或坏包）直接忽略，只有致命错误才关连接。
        if (ngtcp2_err_is_fatal(rv)) {
            impl_->fail(PF_ERR_CONNECTION, std::string("QUIC read error: ") + ngtcp2_strerror(rv), false,
                        kAppErrProtocol);
        }
    }

    impl_->maybe_send_pending_close(now_ns, send);
    if (impl_->state != State::failed && impl_->state != State::closed) {
        flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
                   &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    }
}

void QuicControlClient::tick(uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state == State::closed || impl_->state == State::failed) {
        return;
    }

    const ngtcp2_tstamp expiry = ngtcp2_conn_get_expiry(impl_->conn);
    if (expiry != UINT64_MAX && now_ns >= expiry) {
        const int rv = ngtcp2_conn_handle_expiry(impl_->conn, now_ns);
        if (rv != 0) {
            if (rv == NGTCP2_ERR_IDLE_CLOSE) {
                impl_->state = State::closed;
                impl_->error_result = PF_ERR_CONNECTION;
                impl_->error_message = "QUIC control connection timed out";
                return;
            }
            if (rv == NGTCP2_ERR_HANDSHAKE_TIMEOUT) {
                impl_->fail(PF_ERR_CONNECTION, "QUIC handshake timed out", false, kAppErrNormal);
                impl_->maybe_send_pending_close(now_ns, send);
                return;
            }
            impl_->fail(PF_ERR_CONNECTION, std::string("QUIC timer error: ") + ngtcp2_strerror(rv), false,
                        kAppErrProtocol);
            impl_->maybe_send_pending_close(now_ns, send);
            return;
        }
    }

    // 已认证期间每 2 秒发一条极小保活帧，避免画面静止无控制消息时触发 QUIC 10 秒空闲超时。
    if (impl_->state == State::authenticated && now_ns - impl_->last_keepalive_ns >= kKeepaliveIntervalNs) {
        impl_->last_keepalive_ns = now_ns;
        impl_->tx.enqueue(encode_keepalive(++impl_->keepalive_seq));
    }

    impl_->maybe_send_pending_close(now_ns, send);
    if (impl_->state != State::failed && impl_->state != State::closed) {
        flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
                   &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    }
}

uint64_t QuicControlClient::next_expiry_ns() const
{
    if (impl_->conn == nullptr || impl_->state == State::closed || impl_->state == State::failed) {
        return std::numeric_limits<uint64_t>::max();
    }
    uint64_t next = ngtcp2_conn_get_expiry(impl_->conn);
    if (impl_->state == State::authenticated) {
        const uint64_t ka = impl_->last_keepalive_ns + kKeepaliveIntervalNs;
        if (ka < next) {
            next = ka;
        }
    }
    return next;
}

void QuicControlClient::close(uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn != nullptr && impl_->state != State::closed) {
        emit_connection_close(impl_->conn, impl_->config.remote, kAppErrNormal, "client closing", now_ns, send);
    }
    impl_->state = State::closed;
}

bool QuicControlClient::send_clipboard(const ClipboardMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_clipboard(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_select_display(const SelectDisplayMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_select_display(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_select_format(const SelectFormatMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_select_format(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_set_view_size(const SetViewSizeMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_set_view_size(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_set_bitrate(const SetBitrateMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_set_bitrate(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_set_display_mode(const SetDisplayModeMsg &msg, uint64_t now_ns,
                                              const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_set_display_mode(msg);
    if (encoded.empty()) {
        return false;
    }
    impl_->tx.enqueue(std::move(encoded));
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_unlock_request(const UnlockRequestMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_unlock_request(msg);
    if (encoded.empty()) {
        return false;
    }
    const bool ok = impl_->tx.enqueue(std::move(encoded));
    if (!ok && !encoded.empty()) {
        OPENSSL_cleanse(encoded.data(), encoded.size());
        return false;
    }
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_agent_message(const uint8_t *payload, size_t len, uint64_t now_ns,
                                           const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_agent_session(payload, len);
    if (encoded.empty()) {
        return false;
    }
    if (!impl_->tx.enqueue(std::move(encoded))) {
        return false;
    }
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_set_privacy_screen(const SetPrivacyScreenMsg &msg, uint64_t now_ns,
                                                const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_set_privacy_screen(msg);
    if (encoded.empty() || !impl_->tx.enqueue(std::move(encoded))) {
        return false;
    }
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_file_clipboard_manifest(const FileClipboardManifestMsg &msg, uint64_t now_ns,
                                                     const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_file_clipboard_manifest(msg);
    if (encoded.empty() || !impl_->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::send_file_pull_request(const FilePullRequestMsg &msg, uint64_t now_ns,
                                               const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || impl_->state != State::authenticated || impl_->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_file_pull_request(msg);
    if (encoded.empty() || !impl_->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return true;
}

bool QuicControlClient::can_open_bulk_uni_stream() const
{
    return impl_->conn != nullptr && impl_->state == State::authenticated
        && impl_->bulk_tx_streams.size() < kMaxConcurrentOutgoingBulkStreams
        && ngtcp2_conn_get_streams_uni_left(impl_->conn) > 0;
}

int64_t QuicControlClient::open_bulk_uni_stream(BulkChunkPullFn pull_fn, uint64_t now_ns, const SendDatagramFn &send)
{
    if (!can_open_bulk_uni_stream() || !pull_fn) {
        return -1;
    }
    int64_t sid = -1;
    if (ngtcp2_conn_open_uni_stream(impl_->conn, &sid, nullptr) != 0 || sid < 0) {
        return -1;
    }
    OutgoingBulkStream bs;
    bs.stream_id = sid;
    bs.pull_fn = std::move(pull_fn);
    impl_->bulk_tx_streams[sid] = std::move(bs);
    flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
               &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    return sid;
}

void QuicControlClient::cancel_bulk_uni_stream(int64_t stream_id, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->conn == nullptr || stream_id < 0) {
        return;
    }
    if (auto it = impl_->bulk_tx_streams.find(stream_id); it != impl_->bulk_tx_streams.end()) {
        it->second.aborted = true;
        ngtcp2_conn_shutdown_stream_write(impl_->conn, 0, stream_id, kAppErrBulkCancelled);
        impl_->bulk_tx_streams.erase(it);
        flush_conn(impl_->conn, impl_->control_stream_id, impl_->tx, impl_->config.remote, now_ns, send,
                   &impl_->bulk_tx_streams, &impl_->bulk_more_to_flush);
    }
}

bool QuicControlClient::has_pending_tx() const
{
    return impl_->conn != nullptr && impl_->state == State::authenticated
        && (impl_->tx.has_unsent() || impl_->bulk_more_to_flush);
}

QuicControlClient::State QuicControlClient::state() const
{
    return impl_->state;
}

pf_result QuicControlClient::error_result() const
{
    return impl_->error_result;
}

const std::string &QuicControlClient::error_message() const
{
    return impl_->error_message;
}

bool QuicControlClient::auth_rejected() const
{
    return impl_->auth_rejected;
}

const QuicClientSessionInfo &QuicControlClient::session_info() const
{
    return impl_->session_info;
}

// ============================================================================
// QuicControlHost
// ============================================================================

struct QuicControlHost::Impl {
    struct ServerConn {
        Impl *host = nullptr;
        Endpoint remote{};
        SSL *ssl = nullptr;
        ngtcp2_crypto_ossl_ctx *ossl_ctx = nullptr;
        ngtcp2_conn *conn = nullptr;
        ngtcp2_crypto_conn_ref conn_ref{};
        std::vector<CidKey> registered_cids;

        enum class Phase {
            handshaking,
            awaiting_init,
            awaiting_verify,
            authenticated,
            closing,
        } phase = Phase::handshaking;

        int64_t control_stream_id = -1;
        StreamTxQueue tx;
        std::map<int64_t, OutgoingBulkStream> bulk_tx_streams;
        bool bulk_more_to_flush = false;
        ControlFrameDecoder rx_decoder;
        Spake2Session spake;
        std::array<uint8_t, 32> auth_exporter{};
        std::array<uint8_t, 32> media_exporter{};
        std::array<uint8_t, 32> expected_client_confirm{};
        std::array<uint8_t, 32> pending_session_secret{};

        AuthenticatedPeer pending_peer{};
        uint64_t closing_deadline_ns = 0;
        uint64_t close_app_err = kAppErrNormal;
        std::string close_reason;
        bool dead = false;
        bool is_active = false;
        bool counted_auth_failure = false;

        ~ServerConn() { destroy(); }

        void destroy()
        {
            if (host != nullptr) {
                for (const auto &cid : registered_cids) {
                    auto it = host->cid_map.find(cid);
                    if (it != host->cid_map.end() && it->second == this) {
                        host->cid_map.erase(it);
                    }
                }
                registered_cids.clear();
            }
            if (ssl != nullptr) {
                SSL_set_app_data(ssl, nullptr);
            }
            if (conn != nullptr) {
                ngtcp2_conn_del(conn);
                conn = nullptr;
            }
            if (ossl_ctx != nullptr) {
                ngtcp2_crypto_ossl_ctx_del(ossl_ctx);
                ossl_ctx = nullptr;
            }
            if (ssl != nullptr) {
                SSL_free(ssl);
                ssl = nullptr;
            }
            spake.reset();
            OPENSSL_cleanse(auth_exporter.data(), auth_exporter.size());
            OPENSSL_cleanse(media_exporter.data(), media_exporter.size());
            OPENSSL_cleanse(expected_client_confirm.data(), expected_client_confirm.size());
            OPENSSL_cleanse(pending_session_secret.data(), pending_session_secret.size());
            tx.clear();
            bulk_tx_streams.clear();
            bulk_more_to_flush = false;
            rx_decoder.clear();
        }

        void register_cid(const ngtcp2_cid &cid)
        {
            const CidKey key = CidKey::from_cid(cid);
            host->cid_map[key] = this;
            registered_cids.push_back(key);
        }

        void unregister_cid(const ngtcp2_cid &cid)
        {
            const CidKey key = CidKey::from_cid(cid);
            auto it = host->cid_map.find(key);
            if (it != host->cid_map.end() && it->second == this) {
                host->cid_map.erase(it);
            }
            registered_cids.erase(std::remove(registered_cids.begin(), registered_cids.end(), key),
                                  registered_cids.end());
        }

        static ngtcp2_conn *get_conn_cb(ngtcp2_crypto_conn_ref *ref)
        {
            return static_cast<ServerConn *>(ref->user_data)->conn;
        }

        static int get_new_cid_cb(ngtcp2_conn *, ngtcp2_cid *cid, uint8_t *token, size_t cidlen, void *user_data)
        {
            auto *self = static_cast<ServerConn *>(user_data);
            if (!random_bytes(cid->data, cidlen) || !random_bytes(token, NGTCP2_STATELESS_RESET_TOKENLEN)) {
                return NGTCP2_ERR_CALLBACK_FAILURE;
            }
            cid->datalen = cidlen;
            self->register_cid(*cid);
            return 0;
        }

        static int remove_cid_cb(ngtcp2_conn *, const ngtcp2_cid *cid, void *user_data)
        {
            static_cast<ServerConn *>(user_data)->unregister_cid(*cid);
            return 0;
        }

        static int handshake_completed_cb(ngtcp2_conn *, void *user_data)
        {
            auto *self = static_cast<ServerConn *>(user_data);
            if (self->phase == Phase::handshaking) {
                if (!export_tls_secret(self->ssl, kAuthExporterLabel, self->auth_exporter.data())
                    || !export_tls_secret(self->ssl, kMediaExporterLabel, self->media_exporter.data())) {
                    self->dead = true;
                    return NGTCP2_ERR_CALLBACK_FAILURE;
                }
                self->phase = Phase::awaiting_init;
            }
            return 0;
        }

        static int recv_stream_data_cb(ngtcp2_conn *conn, uint32_t flags, int64_t stream_id, uint64_t,
                                       const uint8_t *data, size_t datalen, void *user_data, void *)
        {
            ngtcp2_conn_extend_max_stream_offset(conn, stream_id, datalen);
            ngtcp2_conn_extend_max_offset(conn, datalen);
            auto *self = static_cast<ServerConn *>(user_data);
            const bool fin = (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0;
            self->on_stream_data(stream_id, data, datalen, fin);
            return 0;
        }

        static int acked_stream_data_cb(ngtcp2_conn *, int64_t stream_id, uint64_t offset, uint64_t datalen,
                                        void *user_data, void *)
        {
            auto *self = static_cast<ServerConn *>(user_data);
            if (stream_id == self->control_stream_id) {
                self->tx.on_acked(offset, datalen);
            } else if (auto it = self->bulk_tx_streams.find(stream_id); it != self->bulk_tx_streams.end()) {
                it->second.tx.on_acked(offset, datalen);
            }
            return 0;
        }

        static int stream_close_cb(ngtcp2_conn *conn, uint32_t flags, int64_t stream_id, uint64_t, void *user_data,
                                   void *)
        {
            auto *self = static_cast<ServerConn *>(user_data);
            self->bulk_tx_streams.erase(stream_id);
            // 客户端发起的单向流：bit 1 == 1 (uni), bit 0 == 0 (client-initiated)。
            if ((stream_id & 0x03) == 0x02) {
                ngtcp2_conn_extend_max_streams_uni(conn, 1);
                const bool aborted = (flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) != 0;
                if (self->phase == Phase::authenticated && self->is_active && self->host != nullptr
                    && self->host->callbacks.on_bulk_stream_closed) {
                    self->host->callbacks.on_bulk_stream_closed(stream_id, aborted);
                }
            }
            return 0;
        }

        void reject_with_challenge(AuthStatus status, const std::string &reason, uint64_t now_ns)
        {
            AuthChallengeMsg ch;
            ch.status = status;
            ch.host_codec_mask = effective_host_codec_mask(host->config.host_codec_mask, host->config.pinned_codec,
                                                           host->config.host_chroma);
            ch.host_device_id = host->config.identity.device_id;
            ch.reason = reason;
            tx.enqueue(encode_auth_challenge(ch));
            phase = Phase::closing;
            closing_deadline_ns = now_ns + kRejectGraceNs;
            close_app_err = status == AuthStatus::busy ? kAppErrBusy : kAppErrAuthFailed;
            close_reason = reason;
            if (host->callbacks.on_rejected) {
                host->callbacks.on_rejected(remote, reason);
            }
        }

        void reject_with_result(AuthStatus status, const std::string &reason, uint64_t now_ns)
        {
            AuthResultMsg res;
            res.status = status;
            res.reason = reason;
            tx.enqueue(encode_auth_result(res));
            phase = Phase::closing;
            closing_deadline_ns = now_ns + kRejectGraceNs;
            close_app_err = status == AuthStatus::busy ? kAppErrBusy : kAppErrAuthFailed;
            close_reason = reason;
            if (host->callbacks.on_rejected) {
                host->callbacks.on_rejected(remote, reason);
            }
        }

        void on_stream_data(int64_t stream_id, const uint8_t *data, size_t len, bool fin)
        {
            if (phase == Phase::closing || dead) {
                return;
            }
            if ((stream_id & 0x02) != 0) {
                if (phase == Phase::authenticated && is_active && (stream_id & 0x03) == 0x02
                    && host != nullptr && host->callbacks.on_bulk_stream_data) {
                    host->callbacks.on_bulk_stream_data(stream_id, data, len, fin);
                } else if (conn != nullptr) {
                    ngtcp2_conn_shutdown_stream_read(conn, 0, stream_id, kAppErrBulkCancelled);
                }
                return;
            }
            if (control_stream_id < 0) {
                control_stream_id = stream_id;
            } else if (stream_id != control_stream_id) {
                return;
            }
            if (!rx_decoder.feed(data, len)) {
                dead = true;
                return;
            }
            DecodedControlFrame frame;
            bool proto_err = false;
            while (rx_decoder.next(frame, proto_err)) {
                handle_frame(frame);
                if (phase == Phase::closing || dead) {
                    break;
                }
            }
            if (proto_err) {
                dead = true;
            }
        }

        void handle_frame(DecodedControlFrame &frame)
        {
            const uint64_t now_ns = host->current_now_ns;
            switch (frame.type) {
            case ControlMessageType::auth_init: {
                if (phase != Phase::awaiting_init) {
                    return;
                }
                AuthInitMsg init;
                if (!decode_auth_init(frame.payload.data(), frame.payload.size(), init)) {
                    reject_with_challenge(AuthStatus::invalid_message, "malformed AuthInit", now_ns);
                    return;
                }
                if (init.control_version != kControlProtocolVersion) {
                    reject_with_challenge(AuthStatus::bad_version,
                                          "control protocol version mismatch (expected "
                                              + std::to_string(kControlProtocolVersion) + ")",
                                          now_ns);
                    return;
                }
                if (host->is_rate_limited(remote.addr, now_ns)) {
                    reject_with_challenge(AuthStatus::rate_limited,
                                          "too many failed authentication attempts; try again later", now_ns);
                    return;
                }
                if (host->active_conn != nullptr) {
                    reject_with_challenge(AuthStatus::busy, "host is busy serving another client", now_ns);
                    return;
                }
                if (!init.expected_device_id.empty() && init.expected_device_id != host->config.identity.device_id) {
                    host->record_auth_failure(remote.addr, now_ns);
                    counted_auth_failure = true;
                    reject_with_challenge(AuthStatus::device_id_mismatch, "device ID mismatch", now_ns);
                    return;
                }
                if (init.media_client_id == 0) {
                    reject_with_challenge(AuthStatus::invalid_message, "media_client_id must be non-zero", now_ns);
                    return;
                }
                if (host->config.host_codec_mask == 0 && host->callbacks.on_prepare_capabilities) {
                    host->callbacks.on_prepare_capabilities();
                }

                const NegotiatedStreamFormat negotiated =
                    negotiate_stream_format(host->config.host_codec_mask, init.client_codec_mask,
                                            host->config.pinned_codec, host->config.host_chroma,
                                            init.preferred_codec, init.preferred_chroma);
                if (negotiated.codec == 0) {
                    const uint32_t shown_host_mask = host->config.pinned_codec != 0
                        ? (host->config.host_codec_mask
                           & (codec_to_bit(host->config.pinned_codec) | codec_to_bit_444(host->config.pinned_codec)))
                        : host->config.host_codec_mask;
                    std::string reason = "no common hardware codec (host: " + codec_mask_to_string(shown_host_mask)
                        + "; client: " + codec_mask_to_string(init.client_codec_mask);
                    if (init.preferred_codec != 0) {
                        reason += "; requested: ";
                        reason += codec_name(init.preferred_codec);
                    }
                    if (init.preferred_chroma != PF_CHROMA_420 || host->config.host_chroma != PF_CHROMA_420) {
                        reason += "; chroma: ";
                        reason += chroma_name(init.preferred_chroma != PF_CHROMA_420 ? init.preferred_chroma
                                                                                     : host->config.host_chroma);
                    }
                    reason += ")";
                    reject_with_challenge(AuthStatus::no_common_codec, reason, now_ns);
                    return;
                }

                // 执行 SPAKE2（Host 侧）：算出 pB 与 confirm_host。
                AuthChallengeMsg ch;
                std::string err;
                const std::string_view expected_secret = init.use_owner_secret
                    ? std::string_view(host->config.identity.owner_secret)
                    : std::string_view(host->config.identity.access_code);
                if (expected_secret.empty()) {
                    host->record_auth_failure(remote.addr, now_ns);
                    counted_auth_failure = true;
                    reject_with_challenge(AuthStatus::auth_failed, "owner secret not configured on host", now_ns);
                    return;
                }
                if (!spake.start(Spake2Session::Role::host, expected_secret, ch.spake_pb.data(),
                                 err)) {
                    reject_with_challenge(AuthStatus::auth_failed, "SPAKE2 start failed: " + err, now_ns);
                    return;
                }
                if (!spake.finish(init.spake_pa.data(), auth_exporter.data(), host->config.identity.device_id,
                                  ch.confirm_host.data(), expected_client_confirm.data(),
                                  pending_session_secret.data(), err)) {
                    host->record_auth_failure(remote.addr, now_ns);
                    counted_auth_failure = true;
                    reject_with_challenge(AuthStatus::auth_failed, "invalid SPAKE2 key exchange", now_ns);
                    return;
                }

                const uint32_t stream_id = random_u32_nonzero();
                const uint32_t bitrate = init.preferred_bitrate_kbps != 0
                    ? std::clamp<uint32_t>(init.preferred_bitrate_kbps, PF_MIN_BITRATE_KBPS, PF_MAX_BITRATE_KBPS)
                    : host->config.default_bitrate_kbps;

                pending_peer.endpoint = remote;
                pending_peer.media_client_id = init.media_client_id;
                pending_peer.stream_id = stream_id;
                pending_peer.client_codec_mask = init.client_codec_mask;
                pending_peer.preferred_codec = init.preferred_codec;
                pending_peer.preferred_chroma = init.preferred_chroma;
                pending_peer.negotiated_codec = negotiated.codec;
                pending_peer.negotiated_chroma_444 = negotiated.chroma_444;
                pending_peer.negotiated_bitrate_kbps = bitrate;

                ch.status = AuthStatus::ok;
                ch.host_codec_mask = effective_host_codec_mask(host->config.host_codec_mask, host->config.pinned_codec,
                                                               host->config.host_chroma);
                ch.negotiated_codec = negotiated.codec;
                ch.negotiated_chroma_444 = negotiated.chroma_444;
                ch.negotiated_bitrate_kbps = bitrate;
                ch.reference_window = host->config.reference_window;
                ch.can_recover = host->config.can_recover;
                ch.stream_id = stream_id;
                ch.host_device_id = host->config.identity.device_id;

                tx.enqueue(encode_auth_challenge(ch));
                phase = Phase::awaiting_verify;
                break;
            }
            case ControlMessageType::auth_verify: {
                if (phase != Phase::awaiting_verify) {
                    return;
                }
                AuthVerifyMsg verify;
                if (!decode_auth_verify(frame.payload.data(), frame.payload.size(), verify)) {
                    host->record_auth_failure(remote.addr, now_ns);
                    counted_auth_failure = true;
                    reject_with_result(AuthStatus::invalid_message, "malformed AuthVerify", now_ns);
                    return;
                }
                if (!Spake2Session::verify_confirm(expected_client_confirm.data(), verify.confirm_client.data())) {
                    host->record_auth_failure(remote.addr, now_ns);
                    counted_auth_failure = true;
                    reject_with_result(AuthStatus::auth_failed, "invalid access code", now_ns);
                    return;
                }
                if (host->active_conn != nullptr) {
                    reject_with_result(AuthStatus::busy, "host is busy serving another client", now_ns);
                    return;
                }
                if (!derive_media_session_keys(media_exporter.data(), pending_session_secret.data(),
                                               pending_peer.media_keys)) {
                    reject_with_result(AuthStatus::device_error, "failed to derive media session keys", now_ns);
                    return;
                }
                OPENSSL_cleanse(pending_session_secret.data(), pending_session_secret.size());
                OPENSSL_cleanse(expected_client_confirm.data(), expected_client_confirm.size());

                phase = Phase::authenticated;
                is_active = true;
                host->active_conn = this;

                AuthResultMsg ok;
                ok.status = AuthStatus::ok;
                ok.stream_id = pending_peer.stream_id;
                ok.negotiated_codec = pending_peer.negotiated_codec;
                ok.negotiated_chroma_444 = pending_peer.negotiated_chroma_444;
                ok.host_name = host->config.host_name;
                ok.host_platform = host->config.host_platform;
                tx.enqueue(encode_auth_result(ok));

                if (host->callbacks.on_authenticated) {
                    host->callbacks.on_authenticated(pending_peer);
                }
                break;
            }
            case ControlMessageType::keepalive: {
                if (phase == Phase::authenticated) {
                    uint64_t seq = 0;
                    if (decode_keepalive(frame.payload.data(), frame.payload.size(), seq)) {
                        tx.enqueue(encode_keepalive(seq));
                    }
                }
                break;
            }
            case ControlMessageType::clipboard: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_clipboard) {
                    ClipboardMsg msg;
                    if (decode_clipboard(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_clipboard(msg);
                    }
                }
                break;
            }
            case ControlMessageType::select_display: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_select_display) {
                    SelectDisplayMsg msg;
                    if (decode_select_display(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_select_display(msg);
                    }
                }
                break;
            }
            case ControlMessageType::select_format: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_select_format) {
                    SelectFormatMsg msg;
                    if (decode_select_format(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_select_format(msg);
                    }
                }
                break;
            }
            case ControlMessageType::set_view_size: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_set_view_size) {
                    SetViewSizeMsg msg;
                    if (decode_set_view_size(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_set_view_size(msg);
                    }
                }
                break;
            }
            case ControlMessageType::set_bitrate: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_set_bitrate) {
                    SetBitrateMsg msg;
                    if (decode_set_bitrate(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_set_bitrate(msg);
                    }
                }
                break;
            }
            case ControlMessageType::set_display_mode: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_set_display_mode) {
                    SetDisplayModeMsg msg;
                    if (decode_set_display_mode(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_set_display_mode(msg);
                    }
                }
                break;
            }
            case ControlMessageType::unlock_request: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_unlock_request) {
                    UnlockRequestMsg msg;
                    if (decode_unlock_request(frame.payload.data(), frame.payload.size(), msg)) {
                        if (!frame.payload.empty()) {
                            OPENSSL_cleanse(frame.payload.data(), frame.payload.size());
                        }
                        host->callbacks.on_unlock_request(std::move(msg));
                        if (!msg.secret_utf8.empty()) {
                            OPENSSL_cleanse(msg.secret_utf8.data(), msg.secret_utf8.size());
                        }
                    }
                }
                if (!frame.payload.empty()) {
                    OPENSSL_cleanse(frame.payload.data(), frame.payload.size());
                }
                break;
            }
            case ControlMessageType::set_privacy_screen: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_set_privacy_screen) {
                    SetPrivacyScreenMsg msg;
                    if (decode_set_privacy_screen(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_set_privacy_screen(msg);
                    }
                }
                break;
            }
            case ControlMessageType::file_clipboard_manifest: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_file_clipboard_manifest) {
                    FileClipboardManifestMsg msg;
                    if (decode_file_clipboard_manifest(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_file_clipboard_manifest(msg);
                    }
                }
                break;
            }
            case ControlMessageType::file_pull_request: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_file_pull_request) {
                    FilePullRequestMsg msg;
                    if (decode_file_pull_request(frame.payload.data(), frame.payload.size(), msg)) {
                        host->callbacks.on_file_pull_request(msg);
                    }
                }
                break;
            }
            case ControlMessageType::agent_session: {
                if (phase == Phase::authenticated && is_active && host->callbacks.on_agent_message) {
                    host->callbacks.on_agent_message(std::move(frame.payload));
                }
                break;
            }
            default:
                break;
            }
        }
    };

    QuicHostConfig config;
    QuicHostCallbacks callbacks;
    UniqueSslCtx ssl_ctx;
    std::map<CidKey, ServerConn *> cid_map;
    std::vector<std::unique_ptr<ServerConn>> conns;
    ServerConn *active_conn = nullptr;
    uint64_t current_now_ns = 0;

    ~Impl()
    {
        active_conn = nullptr;
        conns.clear();
        cid_map.clear();
    }

    // 失败认证限速记录（30 秒滑动窗口）。
    std::deque<std::pair<uint64_t, uint32_t>> failure_log;

    void prune_failures(uint64_t now_ns)
    {
        while (!failure_log.empty() && now_ns > failure_log.front().first
               && now_ns - failure_log.front().first > kRateLimitWindowNs) {
            failure_log.pop_front();
        }
    }

    bool is_rate_limited(uint32_t ipv4, uint64_t now_ns)
    {
        prune_failures(now_ns);
        if (failure_log.size() >= kMaxFailuresGlobal) {
            return true;
        }
        size_t per_ip = 0;
        for (const auto &entry : failure_log) {
            if (entry.second == ipv4) {
                ++per_ip;
            }
        }
        return per_ip >= kMaxFailuresPerIp;
    }

    void record_auth_failure(uint32_t ipv4, uint64_t now_ns)
    {
        prune_failures(now_ns);
        failure_log.emplace_back(now_ns, ipv4);
    }

    ServerConn *create_server_conn(const Endpoint &from, const ngtcp2_version_cid &vc, uint64_t now_ns)
    {
        // 限制并发未认证握手数量，防止内存耗尽。
        size_t pending = 0;
        for (const auto &c : conns) {
            if (!c->is_active) {
                ++pending;
            }
        }
        if (pending >= kMaxPendingHandshakes) {
            return nullptr;
        }

        auto sc = std::make_unique<ServerConn>();
        sc->host = this;
        sc->remote = from;
        sc->ssl = SSL_new(ssl_ctx.get());
        if (!sc->ssl) {
            return nullptr;
        }
        SSL_set_accept_state(sc->ssl);
        if (ngtcp2_crypto_ossl_configure_server_session(sc->ssl) != 0) {
            return nullptr;
        }
        sc->conn_ref.get_conn = &ServerConn::get_conn_cb;
        sc->conn_ref.user_data = sc.get();
        SSL_set_app_data(sc->ssl, &sc->conn_ref);

        if (ngtcp2_crypto_ossl_ctx_new(&sc->ossl_ctx, sc->ssl) != 0) {
            return nullptr;
        }

        ngtcp2_cid client_scid{};
        ngtcp2_cid_init(&client_scid, vc.scid, vc.scidlen);
        ngtcp2_cid original_dcid{};
        ngtcp2_cid_init(&original_dcid, vc.dcid, vc.dcidlen);
        ngtcp2_cid server_scid{};
        server_scid.datalen = kCidLen;
        if (!random_bytes(server_scid.data, server_scid.datalen)) {
            return nullptr;
        }

        sockaddr_in local_sa = endpoint_to_sockaddr(config.local);
        sockaddr_in remote_sa = endpoint_to_sockaddr(from);
        ngtcp2_path path{};
        path.local.addr = reinterpret_cast<ngtcp2_sockaddr *>(&local_sa);
        path.local.addrlen = sizeof(local_sa);
        path.remote.addr = reinterpret_cast<ngtcp2_sockaddr *>(&remote_sa);
        path.remote.addrlen = sizeof(remote_sa);

        ngtcp2_callbacks cbs{};
        cbs.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
        cbs.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
        cbs.handshake_completed = &ServerConn::handshake_completed_cb;
        cbs.encrypt = ngtcp2_crypto_encrypt_cb;
        cbs.decrypt = ngtcp2_crypto_decrypt_cb;
        cbs.hp_mask = ngtcp2_crypto_hp_mask_cb;
        cbs.recv_stream_data = &ServerConn::recv_stream_data_cb;
        cbs.acked_stream_data_offset = &ServerConn::acked_stream_data_cb;
        cbs.stream_close = &ServerConn::stream_close_cb;
        cbs.rand = &ngtcp2_rand_cb;
        cbs.get_new_connection_id = &ServerConn::get_new_cid_cb;
        cbs.remove_connection_id = &ServerConn::remove_cid_cb;
        cbs.update_key = ngtcp2_crypto_update_key_cb;
        cbs.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
        cbs.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
        cbs.get_path_challenge_data = ngtcp2_crypto_get_path_challenge_data_cb;
        cbs.version_negotiation = ngtcp2_crypto_version_negotiation_cb;

        ngtcp2_settings settings{};
        ngtcp2_settings_default(&settings);
        settings.initial_ts = now_ns;
        settings.initial_rtt = 100ull * kNsPerMs;
        settings.handshake_timeout = 5ull * kNsPerSec;

        ngtcp2_transport_params params{};
        init_common_transport_params(params);
        params.original_dcid = original_dcid;
        params.original_dcid_present = 1;
        if (random_bytes(params.stateless_reset_token, sizeof(params.stateless_reset_token))) {
            params.stateless_reset_token_present = 1;
        }

        const int rv = ngtcp2_conn_server_new(&sc->conn, &client_scid, &server_scid, &path, vc.version, &cbs, &settings,
                                              &params, nullptr, sc.get());
        if (rv != 0) {
            return nullptr;
        }
        ngtcp2_conn_set_tls_native_handle(sc->conn, sc->ossl_ctx);
        sc->register_cid(server_scid);
        sc->register_cid(original_dcid);

        ServerConn *raw = sc.get();
        conns.push_back(std::move(sc));
        return raw;
    }

    void reap_dead_conns(uint64_t now_ns, const SendDatagramFn &send)
    {
        for (auto it = conns.begin(); it != conns.end();) {
            ServerConn *sc = it->get();
            if (sc->phase == ServerConn::Phase::closing && now_ns >= sc->closing_deadline_ns) {
                emit_connection_close(sc->conn, sc->remote, sc->close_app_err, sc->close_reason.c_str(), now_ns, send);
                sc->dead = true;
            }
            if (sc->dead) {
                const bool was_active = sc->is_active && active_conn == sc;
                const std::string reason =
                    sc->close_reason.empty() ? "control connection closed" : sc->close_reason;
                if (was_active) {
                    active_conn = nullptr;
                }
                it = conns.erase(it);
                if (was_active && callbacks.on_disconnected) {
                    callbacks.on_disconnected(reason);
                }
            } else {
                ++it;
            }
        }
    }
};

QuicControlHost::QuicControlHost() : impl_(std::make_unique<Impl>()) {}
QuicControlHost::~QuicControlHost() = default;

bool QuicControlHost::start(const QuicHostConfig &config, QuicHostCallbacks callbacks, std::string &error)
{
    ensure_ossl_crypto_init();
    impl_->conns.clear();
    impl_->cid_map.clear();
    impl_->active_conn = nullptr;
    impl_->failure_log.clear();
    impl_->config = config;
    impl_->callbacks = std::move(callbacks);

    if (!is_valid_device_id(config.identity.device_id) || !is_valid_access_code(config.identity.access_code)) {
        error = "invalid host identity";
        return false;
    }
    impl_->ssl_ctx = create_server_ssl_ctx(config.identity, error);
    return impl_->ssl_ctx != nullptr;
}

void QuicControlHost::on_packet(const Endpoint &from, const uint8_t *data, size_t size, uint64_t now_ns,
                                const SendDatagramFn &send)
{
    if (!impl_->ssl_ctx || !is_quic_packet(data, size)) {
        return;
    }
    impl_->current_now_ns = now_ns;

    if (impl_->config.restrict_addr && from.addr != impl_->config.allow_addr) {
        return;
    }

    ngtcp2_version_cid vc{};
    const int decode_rv = ngtcp2_pkt_decode_version_cid(&vc, data, size, kCidLen);
    if (decode_rv != 0) {
        return;
    }

    const CidKey dcid_key = CidKey::from_raw(vc.dcid, vc.dcidlen);
    Impl::ServerConn *sc = nullptr;
    if (auto it = impl_->cid_map.find(dcid_key); it != impl_->cid_map.end()) {
        sc = it->second;
    } else if (vc.version != 0 && ngtcp2_is_supported_version(vc.version)) {
        // 仅由合法的 QUIC 长头 Initial 包建立新服务端连接（首字节高两位为 11，且 pkt_type == 0）。
        const bool is_long_header = (data[0] & 0x80u) != 0;
        const uint8_t long_type = static_cast<uint8_t>((data[0] >> 4) & 0x03u);
        if (!is_long_header || long_type != 0 || size < NGTCP2_MAX_UDP_PAYLOAD_SIZE) {
            return;
        }
        sc = impl_->create_server_conn(from, vc, now_ns);
        if (sc == nullptr) {
            return;
        }
    } else {
        return;
    }

    sockaddr_in local_sa = endpoint_to_sockaddr(impl_->config.local);
    sockaddr_in remote_sa = endpoint_to_sockaddr(from);
    ngtcp2_path path{};
    path.local.addr = reinterpret_cast<ngtcp2_sockaddr *>(&local_sa);
    path.local.addrlen = sizeof(local_sa);
    path.remote.addr = reinterpret_cast<ngtcp2_sockaddr *>(&remote_sa);
    path.remote.addrlen = sizeof(remote_sa);
    ngtcp2_pkt_info pi{};

    const int rv = ngtcp2_conn_read_pkt(sc->conn, &path, &pi, data, size, now_ns);
    if (rv != 0) {
        if (rv == NGTCP2_ERR_DRAINING || rv == NGTCP2_ERR_CLOSING || rv == NGTCP2_ERR_DROP_CONN) {
            // 客户端收到 AuthChallenge 后如果自行校验失败会立刻发 CONNECTION_CLOSE（不发 AuthVerify），
            // 这也要计入认证失败限速，挡住只测第一轮的在线爆破。
            if (sc->phase == Impl::ServerConn::Phase::awaiting_verify && !sc->counted_auth_failure) {
                impl_->record_auth_failure(from.addr, now_ns);
                sc->counted_auth_failure = true;
                if (impl_->callbacks.on_rejected) {
                    impl_->callbacks.on_rejected(from, "client aborted authentication (wrong access code or mismatch)");
                }
            }
            sc->close_reason = "client closed control connection";
            sc->dead = true;
        } else if (ngtcp2_err_is_fatal(rv)) {
            emit_connection_close(sc->conn, sc->remote, kAppErrProtocol, ngtcp2_strerror(rv), now_ns, send);
            sc->close_reason = ngtcp2_strerror(rv);
            sc->dead = true;
        }
    }

    if (!sc->dead) {
        if (impl_->callbacks.peer_current && sc == impl_->active_conn && !impl_->callbacks.peer_current(sc->remote)) {
            sc->close_reason = "peer route retired";
            sc->dead = true;
        } else {
            flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
                       &sc->bulk_more_to_flush);
        }
    }
    impl_->reap_dead_conns(now_ns, send);
}

void QuicControlHost::tick(uint64_t now_ns, const SendDatagramFn &send)
{
    impl_->current_now_ns = now_ns;
    for (auto &sc : impl_->conns) {
        if (sc->dead) {
            continue;
        }
        const ngtcp2_tstamp expiry = ngtcp2_conn_get_expiry(sc->conn);
        if (expiry != UINT64_MAX && now_ns >= expiry) {
            const int rv = ngtcp2_conn_handle_expiry(sc->conn, now_ns);
            if (rv != 0) {
                sc->close_reason = (rv == NGTCP2_ERR_IDLE_CLOSE) ? "control connection idle timeout"
                                                                 : ngtcp2_strerror(rv);
                sc->dead = true;
                continue;
            }
        }
        flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
                   &sc->bulk_more_to_flush);
    }
    impl_->reap_dead_conns(now_ns, send);
}

uint64_t QuicControlHost::next_expiry_ns() const
{
    uint64_t next = std::numeric_limits<uint64_t>::max();
    for (const auto &sc : impl_->conns) {
        if (sc->dead) {
            continue;
        }
        const uint64_t exp = ngtcp2_conn_get_expiry(sc->conn);
        if (exp < next) {
            next = exp;
        }
        if (sc->phase == Impl::ServerConn::Phase::closing && sc->closing_deadline_ns < next) {
            next = sc->closing_deadline_ns;
        }
    }
    return next;
}

void QuicControlHost::notify_host_error(pf_result code, const std::string &reason, uint64_t now_ns,
                                        const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr) {
        return;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    HostErrorMsg msg;
    msg.error_code = static_cast<int32_t>(code);
    msg.reason = reason;
    sc->tx.enqueue(encode_host_error(msg));
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send);
    sc->phase = Impl::ServerConn::Phase::closing;
    sc->closing_deadline_ns = now_ns + kRejectGraceNs;
    sc->close_app_err = kAppErrHostError;
    sc->close_reason = reason;
}

bool QuicControlHost::send_cursor_shape(const CursorShapeMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_cursor_shape(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_input_state(const InputStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_input_state(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_clipboard(const ClipboardMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_clipboard(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_display_list(const DisplayListMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_display_list(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_display_modes(const DisplayModesMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_display_modes(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_lock_state(const LockStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_lock_state(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_unlock_result(const UnlockResultMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_unlock_result(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_stream_capabilities(const StreamCapabilitiesMsg &msg, uint64_t now_ns,
                                               const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_stream_capabilities(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_agent_message(const uint8_t *payload, size_t len, uint64_t now_ns,
                                         const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_agent_session(payload, len);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_privacy_state(const PrivacyStateMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_privacy_state(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_file_clipboard_manifest(const FileClipboardManifestMsg &msg, uint64_t now_ns,
                                                   const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_file_clipboard_manifest(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::send_file_pull_request(const FilePullRequestMsg &msg, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->control_stream_id < 0) {
        return false;
    }
    std::vector<uint8_t> encoded = encode_file_pull_request(msg);
    if (encoded.empty()) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (!sc->tx.enqueue(std::move(encoded), true)) {
        return false;
    }
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return true;
}

bool QuicControlHost::can_open_bulk_uni_stream() const
{
    if (impl_->active_conn == nullptr || impl_->active_conn->phase != Impl::ServerConn::Phase::authenticated
        || impl_->active_conn->conn == nullptr) {
        return false;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    return sc->bulk_tx_streams.size() < kMaxConcurrentOutgoingBulkStreams
        && ngtcp2_conn_get_streams_uni_left(sc->conn) > 0;
}

int64_t QuicControlHost::open_bulk_uni_stream(BulkChunkPullFn pull_fn, uint64_t now_ns, const SendDatagramFn &send)
{
    if (!can_open_bulk_uni_stream() || !pull_fn) {
        return -1;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    int64_t sid = -1;
    if (ngtcp2_conn_open_uni_stream(sc->conn, &sid, nullptr) != 0 || sid < 0) {
        return -1;
    }
    OutgoingBulkStream bs;
    bs.stream_id = sid;
    bs.pull_fn = std::move(pull_fn);
    sc->bulk_tx_streams[sid] = std::move(bs);
    flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
               &sc->bulk_more_to_flush);
    return sid;
}

void QuicControlHost::cancel_bulk_uni_stream(int64_t stream_id, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr || stream_id < 0) {
        return;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    if (auto it = sc->bulk_tx_streams.find(stream_id); it != sc->bulk_tx_streams.end()) {
        it->second.aborted = true;
        ngtcp2_conn_shutdown_stream_write(sc->conn, 0, stream_id, kAppErrBulkCancelled);
        sc->bulk_tx_streams.erase(it);
        flush_conn(sc->conn, sc->control_stream_id, sc->tx, sc->remote, now_ns, send, &sc->bulk_tx_streams,
                   &sc->bulk_more_to_flush);
    }
}

bool QuicControlHost::has_pending_tx() const
{
    return impl_->active_conn != nullptr && impl_->active_conn->phase == Impl::ServerConn::Phase::authenticated
        && (impl_->active_conn->tx.has_unsent() || impl_->active_conn->bulk_more_to_flush);
}

void QuicControlHost::shutdown(uint64_t now_ns, const SendDatagramFn &send)
{
    for (auto &sc : impl_->conns) {
        emit_connection_close(sc->conn, sc->remote, kAppErrNormal, "host shutting down", now_ns, send);
    }
    impl_->active_conn = nullptr;
    impl_->conns.clear();
    impl_->cid_map.clear();
}

void QuicControlHost::drop_active_client(const std::string &reason, uint64_t now_ns, const SendDatagramFn &send)
{
    if (impl_->active_conn == nullptr) {
        return;
    }
    Impl::ServerConn *sc = impl_->active_conn;
    emit_connection_close(sc->conn, sc->remote, kAppErrNormal, reason.c_str(), now_ns, send);
    sc->close_reason = reason;
    sc->dead = true;
    impl_->reap_dead_conns(now_ns, send);
}

bool QuicControlHost::has_active_client() const
{
    return impl_->active_conn != nullptr;
}

const AuthenticatedPeer *QuicControlHost::active_client() const
{
    return impl_->active_conn != nullptr ? &impl_->active_conn->pending_peer : nullptr;
}

void QuicControlHost::update_host_capabilities(uint32_t host_codec_mask, uint8_t reference_window, bool can_recover)
{
    impl_->config.host_codec_mask = host_codec_mask;
    impl_->config.reference_window = reference_window;
    impl_->config.can_recover = can_recover;
}

void QuicControlHost::update_host_device_id(const std::string &new_device_id)
{
    if (!new_device_id.empty()) {
        impl_->config.identity.device_id = new_device_id;
    }
}

} // namespace pf::net
