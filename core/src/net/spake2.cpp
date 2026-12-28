#include "spake2.h"

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/sha.h>

#include <cstring>
#include <memory>
#include <vector>

namespace pf::net {

namespace {

// RFC 9382 §4：NIST P-256 标准点 M 与 N（SEC1 压缩格式，33 字节）。
constexpr uint8_t kPointM[33] = {
    0x02, 0x88, 0x6e, 0x2f, 0x97, 0xac, 0xe4, 0x6e, 0x55, 0xba, 0x9d, 0xd7, 0x24, 0x25, 0x79, 0xf2, 0x99,
    0x3b, 0x64, 0xe1, 0x6e, 0xf3, 0xdc, 0xab, 0x95, 0xaf, 0xd4, 0x97, 0x33, 0x3d, 0x8f, 0xa1, 0x2f,
};
constexpr uint8_t kPointN[33] = {
    0x03, 0xd8, 0xbb, 0xd6, 0xc6, 0x39, 0xc6, 0x29, 0x37, 0xb0, 0x4d, 0x99, 0x7f, 0x38, 0xc3, 0x77, 0x07,
    0x19, 0xc6, 0x29, 0xd7, 0x01, 0x4d, 0x49, 0xa2, 0x4b, 0x4f, 0x98, 0xba, 0xa1, 0x29, 0x2b, 0x49,
};

constexpr char kPbkdf2Salt[] = "playfast-spake2-v1";
constexpr int kPbkdf2Iterations = 10000;
constexpr char kTranscriptContext[] = "playfast-auth-v1";

struct GroupDeleter {
    void operator()(EC_GROUP *g) const { EC_GROUP_free(g); }
};
struct PointDeleter {
    void operator()(EC_POINT *p) const { EC_POINT_free(p); }
};
struct BnCtxDeleter {
    void operator()(BN_CTX *c) const { BN_CTX_free(c); }
};
struct SecretBnDeleter {
    void operator()(BIGNUM *b) const { BN_clear_free(b); }
};

using UniqueGroup = std::unique_ptr<EC_GROUP, GroupDeleter>;
using UniquePoint = std::unique_ptr<EC_POINT, PointDeleter>;
using UniqueBnCtx = std::unique_ptr<BN_CTX, BnCtxDeleter>;
using UniqueSecretBn = std::unique_ptr<BIGNUM, SecretBnDeleter>;

UniquePoint decode_point(const EC_GROUP *group, const uint8_t bytes[33], BN_CTX *ctx)
{
    UniquePoint pt(EC_POINT_new(group));
    if (!pt) {
        return nullptr;
    }
    if (EC_POINT_oct2point(group, pt.get(), bytes, 33, ctx) != 1) {
        return nullptr;
    }
    if (EC_POINT_is_on_curve(group, pt.get(), ctx) != 1 || EC_POINT_is_at_infinity(group, pt.get()) != 0) {
        return nullptr;
    }
    return pt;
}

bool encode_point(const EC_GROUP *group, const EC_POINT *pt, BN_CTX *ctx, uint8_t out[33])
{
    if (EC_POINT_is_at_infinity(group, pt) != 0) {
        return false;
    }
    const size_t n = EC_POINT_point2oct(group, pt, POINT_CONVERSION_COMPRESSED, out, 33, ctx);
    return n == 33;
}

void append_len_prefixed(std::vector<uint8_t> &buf, const uint8_t *data, size_t len)
{
    const uint64_t ulen = static_cast<uint64_t>(len);
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((ulen >> (i * 8)) & 0xff));
    }
    buf.insert(buf.end(), data, data + len);
}

bool hmac_sha256_label(const uint8_t key[32], const char *label, uint8_t out[32])
{
    unsigned int out_len = 0;
    uint8_t *res = HMAC(EVP_sha256(), key, 32, reinterpret_cast<const unsigned char *>(label), std::strlen(label), out,
                        &out_len);
    return res != nullptr && out_len == 32;
}

} // namespace

Spake2Session::~Spake2Session()
{
    reset();
}

void Spake2Session::reset()
{
    started_ = false;
    OPENSSL_cleanse(scalar_bytes_.data(), scalar_bytes_.size());
    OPENSSL_cleanse(w_bytes_.data(), w_bytes_.size());
    OPENSSL_cleanse(local_pub_.data(), local_pub_.size());
}

bool Spake2Session::start(Role role, std::string_view access_code, uint8_t out_pub[kPointSize], std::string &error)
{
    reset();
    if (access_code.empty()) {
        error = "empty access code";
        return false;
    }

    UniqueGroup group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1));
    UniqueBnCtx ctx(BN_CTX_new());
    if (!group || !ctx) {
        error = "failed to initialize P-256 curve";
        return false;
    }

    const BIGNUM *order = EC_GROUP_get0_order(group.get());
    UniqueSecretBn order_minus_1(BN_dup(order));
    if (!order_minus_1 || BN_sub_word(order_minus_1.get(), 1) != 1) {
        error = "failed to compute curve order";
        return false;
    }

    // 1. 从校验码派生标量 w ∈ [1, n - 1]。48 字节取模使模偏置 < 2^-128。
    uint8_t w_raw[48] = {};
    if (PKCS5_PBKDF2_HMAC(access_code.data(), static_cast<int>(access_code.size()),
                          reinterpret_cast<const unsigned char *>(kPbkdf2Salt),
                          static_cast<int>(sizeof(kPbkdf2Salt) - 1), kPbkdf2Iterations, EVP_sha256(), sizeof(w_raw),
                          w_raw)
        != 1) {
        error = "PBKDF2 failed";
        return false;
    }
    UniqueSecretBn w_full(BN_bin2bn(w_raw, sizeof(w_raw), nullptr));
    OPENSSL_cleanse(w_raw, sizeof(w_raw));
    UniqueSecretBn w(BN_new());
    if (!w_full || !w || BN_mod(w.get(), w_full.get(), order_minus_1.get(), ctx.get()) != 1
        || BN_add_word(w.get(), 1) != 1) {
        error = "failed to reduce password scalar";
        return false;
    }

    // 2. 生成随机临时标量 scalar ∈ [1, n - 1]。
    UniqueSecretBn scalar(BN_new());
    if (!scalar || BN_rand_range(scalar.get(), order_minus_1.get()) != 1 || BN_add_word(scalar.get(), 1) != 1) {
        error = "failed to generate ephemeral scalar";
        return false;
    }

    // 3. 计算己方公开点：Client = x*G + w*M，Host = y*G + w*N。
    const uint8_t *base_bytes = (role == Role::client) ? kPointM : kPointN;
    UniquePoint base_pt = decode_point(group.get(), base_bytes, ctx.get());
    UniquePoint pub_pt(EC_POINT_new(group.get()));
    if (!base_pt || !pub_pt
        || EC_POINT_mul(group.get(), pub_pt.get(), scalar.get(), base_pt.get(), w.get(), ctx.get()) != 1) {
        error = "EC_POINT_mul failed";
        return false;
    }
    if (!encode_point(group.get(), pub_pt.get(), ctx.get(), local_pub_.data())) {
        error = "failed to encode SPAKE2 public point";
        return false;
    }

    if (BN_bn2binpad(scalar.get(), scalar_bytes_.data(), static_cast<int>(scalar_bytes_.size())) != 32
        || BN_bn2binpad(w.get(), w_bytes_.data(), static_cast<int>(w_bytes_.size())) != 32) {
        reset();
        error = "failed to serialize SPAKE2 scalars";
        return false;
    }

    role_ = role;
    started_ = true;
    std::memcpy(out_pub, local_pub_.data(), kPointSize);
    return true;
}

bool Spake2Session::finish(const uint8_t peer_pub[kPointSize], const uint8_t tls_exporter[32],
                           std::string_view host_device_id, uint8_t out_local_confirm[kConfirmSize],
                           uint8_t out_expected_peer_confirm[kConfirmSize], uint8_t out_session_secret[kSecretSize],
                           std::string &error)
{
    if (!started_) {
        error = "SPAKE2 session not started";
        return false;
    }

    // 不管成功还是失败，结束时立即销毁临时私钥材料。
    struct Guard {
        Spake2Session *self;
        ~Guard() { self->reset(); }
    } cleanup{this};

    UniqueGroup group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1));
    UniqueBnCtx ctx(BN_CTX_new());
    if (!group || !ctx) {
        error = "failed to initialize P-256 curve";
        return false;
    }

    const BIGNUM *order = EC_GROUP_get0_order(group.get());
    UniqueSecretBn scalar(BN_bin2bn(scalar_bytes_.data(), static_cast<int>(scalar_bytes_.size()), nullptr));
    UniqueSecretBn w(BN_bin2bn(w_bytes_.data(), static_cast<int>(w_bytes_.size()), nullptr));
    UniqueSecretBn neg_w(BN_new());
    if (!scalar || !w || !neg_w || BN_sub(neg_w.get(), order, w.get()) != 1) {
        error = "failed to restore SPAKE2 scalars";
        return false;
    }

    // 校验对端发来的点在 P-256 曲线上且非无穷远点。
    UniquePoint peer_pt = decode_point(group.get(), peer_pub, ctx.get());
    if (!peer_pt) {
        error = "invalid peer SPAKE2 point";
        return false;
    }

    // Client 用 N 去减 pB（pB - w*N）；Host 用 M 去减 pA（pA - w*M）。
    const uint8_t *peer_base_bytes = (role_ == Role::client) ? kPointN : kPointM;
    UniquePoint peer_base = decode_point(group.get(), peer_base_bytes, ctx.get());
    UniquePoint neg_w_base(EC_POINT_new(group.get()));
    UniquePoint unblinded(EC_POINT_new(group.get()));
    UniquePoint shared_pt(EC_POINT_new(group.get()));
    if (!peer_base || !neg_w_base || !unblinded || !shared_pt
        || EC_POINT_mul(group.get(), neg_w_base.get(), nullptr, peer_base.get(), neg_w.get(), ctx.get()) != 1
        || EC_POINT_add(group.get(), unblinded.get(), peer_pt.get(), neg_w_base.get(), ctx.get()) != 1) {
        error = "failed to unblind peer SPAKE2 point";
        return false;
    }
    if (EC_POINT_is_at_infinity(group.get(), unblinded.get()) != 0) {
        error = "degenerate SPAKE2 point";
        return false;
    }
    if (EC_POINT_mul(group.get(), shared_pt.get(), nullptr, unblinded.get(), scalar.get(), ctx.get()) != 1) {
        error = "failed to derive SPAKE2 shared point";
        return false;
    }

    uint8_t shared_bytes[kPointSize] = {};
    if (!encode_point(group.get(), shared_pt.get(), ctx.get(), shared_bytes)) {
        error = "degenerate SPAKE2 shared point";
        return false;
    }

    // 按固定角色顺序（始终 pA 在前、pB 在后）拼出通道绑定转录 TT。
    const uint8_t *pa = (role_ == Role::client) ? local_pub_.data() : peer_pub;
    const uint8_t *pb = (role_ == Role::client) ? peer_pub : local_pub_.data();

    std::vector<uint8_t> tt;
    tt.reserve(256);
    append_len_prefixed(tt, reinterpret_cast<const uint8_t *>(kTranscriptContext), sizeof(kTranscriptContext) - 1);
    append_len_prefixed(tt, tls_exporter, 32);
    append_len_prefixed(tt, reinterpret_cast<const uint8_t *>(host_device_id.data()), host_device_id.size());
    append_len_prefixed(tt, pa, kPointSize);
    append_len_prefixed(tt, pb, kPointSize);
    append_len_prefixed(tt, shared_bytes, kPointSize);
    append_len_prefixed(tt, w_bytes_.data(), w_bytes_.size());

    uint8_t hash_tt[32] = {};
    SHA256(tt.data(), tt.size(), hash_tt);
    OPENSSL_cleanse(tt.data(), tt.size());
    OPENSSL_cleanse(shared_bytes, sizeof(shared_bytes));

    uint8_t confirm_host[kConfirmSize] = {};
    uint8_t confirm_client[kConfirmSize] = {};
    const bool ok = hmac_sha256_label(hash_tt, "playfast-confirm-host", confirm_host)
        && hmac_sha256_label(hash_tt, "playfast-confirm-client", confirm_client)
        && hmac_sha256_label(hash_tt, "playfast-session-secret", out_session_secret);
    OPENSSL_cleanse(hash_tt, sizeof(hash_tt));
    if (!ok) {
        OPENSSL_cleanse(confirm_host, sizeof(confirm_host));
        OPENSSL_cleanse(confirm_client, sizeof(confirm_client));
        error = "HMAC-SHA256 key derivation failed";
        return false;
    }

    if (role_ == Role::client) {
        std::memcpy(out_local_confirm, confirm_client, kConfirmSize);
        std::memcpy(out_expected_peer_confirm, confirm_host, kConfirmSize);
    } else {
        std::memcpy(out_local_confirm, confirm_host, kConfirmSize);
        std::memcpy(out_expected_peer_confirm, confirm_client, kConfirmSize);
    }
    OPENSSL_cleanse(confirm_host, sizeof(confirm_host));
    OPENSSL_cleanse(confirm_client, sizeof(confirm_client));
    return true;
}

bool Spake2Session::verify_confirm(const uint8_t expected[kConfirmSize], const uint8_t received[kConfirmSize])
{
    return CRYPTO_memcmp(expected, received, kConfirmSize) == 0;
}

} // namespace pf::net
