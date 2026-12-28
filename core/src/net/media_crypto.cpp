#include "media_crypto.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <climits>
#include <cstring>

namespace pf::net {

namespace {

constexpr size_t kAes256KeySize = 32;
constexpr size_t kGcmIvSize = 12;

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

bool derive_key_and_iv(const std::array<uint8_t, 32> &direction_key, std::array<uint8_t, kAes256KeySize> &enc_key,
                       std::array<uint8_t, kGcmIvSize> &iv_base)
{
    static constexpr uint8_t kKeyLabel[] = "pf-media-aead-key-v1\x01";
    static constexpr uint8_t kIvLabel[] = "pf-media-aead-iv-v1\x01";

    unsigned int key_len = 0;
    if (HMAC(EVP_sha256(), direction_key.data(), static_cast<int>(direction_key.size()), kKeyLabel,
             sizeof(kKeyLabel) - 1, enc_key.data(), &key_len)
            == nullptr
        || key_len != kAes256KeySize) {
        OPENSSL_cleanse(enc_key.data(), enc_key.size());
        return false;
    }

    uint8_t iv_full[32] = {};
    unsigned int iv_len = 0;
    const bool iv_ok = HMAC(EVP_sha256(), direction_key.data(), static_cast<int>(direction_key.size()), kIvLabel,
                            sizeof(kIvLabel) - 1, iv_full, &iv_len)
            != nullptr
        && iv_len == sizeof(iv_full);
    if (iv_ok) {
        std::memcpy(iv_base.data(), iv_full, iv_base.size());
    } else {
        OPENSSL_cleanse(enc_key.data(), enc_key.size());
        OPENSSL_cleanse(iv_base.data(), iv_base.size());
    }
    OPENSSL_cleanse(iv_full, sizeof(iv_full));
    return iv_ok;
}

void build_nonce(const std::array<uint8_t, kGcmIvSize> &iv_base, uint64_t pn, uint8_t (&nonce)[kGcmIvSize])
{
    std::memcpy(nonce, iv_base.data(), kGcmIvSize);
    uint8_t pn_be[8];
    put_u64(pn_be, pn);
    for (size_t i = 0; i < sizeof(pn_be); ++i) {
        nonce[4 + i] ^= pn_be[i];
    }
}

} // namespace

// ---- MediaEncryptor ----

MediaEncryptor::~MediaEncryptor()
{
    clear();
    if (ctx_ != nullptr) {
        EVP_CIPHER_CTX_free(ctx_);
        ctx_ = nullptr;
    }
}

bool MediaEncryptor::reset(const std::array<uint8_t, 32> &direction_key)
{
    clear();

    if (ctx_ == nullptr) {
        ctx_ = EVP_CIPHER_CTX_new();
        if (ctx_ == nullptr) {
            return false;
        }
    }

    std::array<uint8_t, kAes256KeySize> enc_key{};
    std::array<uint8_t, kGcmIvSize> iv_base{};
    if (!derive_key_and_iv(direction_key, enc_key, iv_base)) {
        return false;
    }

    const bool ok = EVP_EncryptInit_ex(ctx_, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kGcmIvSize), nullptr) == 1
        && EVP_EncryptInit_ex(ctx_, nullptr, nullptr, enc_key.data(), nullptr) == 1;
    OPENSSL_cleanse(enc_key.data(), enc_key.size());
    if (!ok) {
        EVP_CIPHER_CTX_reset(ctx_);
        OPENSSL_cleanse(iv_base.data(), iv_base.size());
        return false;
    }

    iv_base_ = iv_base;
    OPENSSL_cleanse(iv_base.data(), iv_base.size());
    next_pn_ = 1;
    exhausted_ = false;
    active_ = true;
    return true;
}

void MediaEncryptor::clear()
{
    if (ctx_ != nullptr) {
        EVP_CIPHER_CTX_reset(ctx_);
    }
    OPENSSL_cleanse(iv_base_.data(), iv_base_.size());
    next_pn_ = 1;
    exhausted_ = false;
    active_ = false;
}

bool MediaEncryptor::advance_packet_number(uint64_t next_pn)
{
    if (!active_ || exhausted_ || next_pn < next_pn_ || next_pn == 0) {
        return false;
    }
    next_pn_ = next_pn;
    return true;
}

bool MediaEncryptor::encrypt(const uint8_t *plaintext, size_t plaintext_size, uint8_t *out, size_t out_capacity,
                             size_t &out_size)
{
    out_size = 0;
    if (!active_ || exhausted_ || ctx_ == nullptr || plaintext == nullptr || out == nullptr || plaintext_size == 0) {
        return false;
    }
    if (plaintext_size > static_cast<size_t>(INT_MAX) - kMediaCipherOverhead
        || out_capacity < plaintext_size + kMediaCipherOverhead) {
        return false;
    }

    const uint64_t pn = next_pn_;
    if (next_pn_ == UINT64_MAX) {
        exhausted_ = true;
    } else {
        ++next_pn_;
    }

    out[0] = kMediaCipherHeader;
    put_u64(out + 1, pn);

    uint8_t nonce[kGcmIvSize];
    build_nonce(iv_base_, pn, nonce);

    int aad_len = 0;
    int ct_len = 0;
    int final_len = 0;
    const bool ok = EVP_EncryptInit_ex(ctx_, nullptr, nullptr, nullptr, nonce) == 1
        && EVP_EncryptUpdate(ctx_, nullptr, &aad_len, out, static_cast<int>(kMediaCipherHeaderSize)) == 1
        && EVP_EncryptUpdate(ctx_, out + kMediaCipherHeaderSize, &ct_len, plaintext, static_cast<int>(plaintext_size))
            == 1
        && EVP_EncryptFinal_ex(ctx_, out + kMediaCipherHeaderSize + ct_len, &final_len) == 1
        && static_cast<size_t>(ct_len + final_len) == plaintext_size
        && EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_GCM_GET_TAG, static_cast<int>(kMediaCipherTagSize),
                               out + kMediaCipherHeaderSize + plaintext_size)
            == 1;
    OPENSSL_cleanse(nonce, sizeof(nonce));
    if (!ok) {
        return false;
    }

    out_size = plaintext_size + kMediaCipherOverhead;
    return true;
}

// ---- MediaDecryptor ----

MediaDecryptor::~MediaDecryptor()
{
    clear();
    if (ctx_ != nullptr) {
        EVP_CIPHER_CTX_free(ctx_);
        ctx_ = nullptr;
    }
}

bool MediaDecryptor::reset(const std::array<uint8_t, 32> &direction_key)
{
    clear();

    if (ctx_ == nullptr) {
        ctx_ = EVP_CIPHER_CTX_new();
        if (ctx_ == nullptr) {
            return false;
        }
    }

    std::array<uint8_t, kAes256KeySize> enc_key{};
    std::array<uint8_t, kGcmIvSize> iv_base{};
    if (!derive_key_and_iv(direction_key, enc_key, iv_base)) {
        return false;
    }

    const bool ok = EVP_DecryptInit_ex(ctx_, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kGcmIvSize), nullptr) == 1
        && EVP_DecryptInit_ex(ctx_, nullptr, nullptr, enc_key.data(), nullptr) == 1;
    OPENSSL_cleanse(enc_key.data(), enc_key.size());
    if (!ok) {
        EVP_CIPHER_CTX_reset(ctx_);
        OPENSSL_cleanse(iv_base.data(), iv_base.size());
        return false;
    }

    iv_base_ = iv_base;
    OPENSSL_cleanse(iv_base.data(), iv_base.size());
    active_ = true;
    return true;
}

void MediaDecryptor::clear()
{
    if (ctx_ != nullptr) {
        EVP_CIPHER_CTX_reset(ctx_);
    }
    OPENSSL_cleanse(iv_base_.data(), iv_base_.size());
    active_ = false;
    initialized_ = false;
    highest_pn_ = 0;
    std::memset(bitmap_, 0, sizeof(bitmap_));
}

bool MediaDecryptor::is_replayed(uint64_t pn) const
{
    if (!initialized_ || pn > highest_pn_) {
        return false;
    }
    const uint64_t diff = highest_pn_ - pn;
    if (diff >= kMediaReplayWindow) {
        return true;
    }
    const size_t word = static_cast<size_t>((pn >> 6) & (kBitmapWords - 1));
    const uint64_t bit = 1ull << (pn & 63u);
    return (bitmap_[word] & bit) != 0;
}

void MediaDecryptor::record_accepted(uint64_t pn)
{
    if (!initialized_) {
        std::memset(bitmap_, 0, sizeof(bitmap_));
        initialized_ = true;
        highest_pn_ = pn;
        bitmap_[static_cast<size_t>((pn >> 6) & (kBitmapWords - 1))] = 1ull << (pn & 63u);
        return;
    }

    if (pn > highest_pn_) {
        const uint64_t old_block = highest_pn_ >> 6;
        const uint64_t new_block = pn >> 6;
        const uint64_t block_diff = new_block - old_block;
        if (block_diff >= kBitmapWords) {
            std::memset(bitmap_, 0, sizeof(bitmap_));
        } else {
            for (uint64_t step = 1; step <= block_diff; ++step) {
                bitmap_[static_cast<size_t>((old_block + step) & (kBitmapWords - 1))] = 0;
            }
        }
        highest_pn_ = pn;
    }
    bitmap_[static_cast<size_t>((pn >> 6) & (kBitmapWords - 1))] |= (1ull << (pn & 63u));
}

MediaDecryptStatus MediaDecryptor::decrypt(const uint8_t *datagram, size_t size, uint8_t *out, size_t out_capacity,
                                           size_t &out_size)
{
    out_size = 0;
    if (!active_ || ctx_ == nullptr || datagram == nullptr || out == nullptr || size <= kMediaCipherOverhead) {
        return MediaDecryptStatus::invalid;
    }
    if (datagram[0] != kMediaCipherHeader) {
        return MediaDecryptStatus::invalid;
    }

    const uint64_t pn = get_u64(datagram + 1);
    if (pn == 0) {
        return MediaDecryptStatus::invalid;
    }

    const size_t ct_size = size - kMediaCipherOverhead;
    if (ct_size > out_capacity || ct_size > static_cast<size_t>(INT_MAX)) {
        return MediaDecryptStatus::invalid;
    }

    // 先只读预检防重放窗口；未通过验签前绝不推进窗口。
    if (is_replayed(pn)) {
        return MediaDecryptStatus::replayed;
    }

    uint8_t nonce[kGcmIvSize];
    build_nonce(iv_base_, pn, nonce);

    uint8_t tag[kMediaCipherTagSize];
    std::memcpy(tag, datagram + kMediaCipherHeaderSize + ct_size, kMediaCipherTagSize);

    int aad_len = 0;
    int pt_len = 0;
    int final_len = 0;
    const bool ok = EVP_DecryptInit_ex(ctx_, nullptr, nullptr, nullptr, nonce) == 1
        && EVP_DecryptUpdate(ctx_, nullptr, &aad_len, datagram, static_cast<int>(kMediaCipherHeaderSize)) == 1
        && EVP_DecryptUpdate(ctx_, out, &pt_len, datagram + kMediaCipherHeaderSize, static_cast<int>(ct_size)) == 1
        && EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_GCM_SET_TAG, static_cast<int>(kMediaCipherTagSize), tag) == 1
        && EVP_DecryptFinal_ex(ctx_, out + pt_len, &final_len) == 1
        && static_cast<size_t>(pt_len + final_len) == ct_size;
    OPENSSL_cleanse(nonce, sizeof(nonce));
    OPENSSL_cleanse(tag, sizeof(tag));

    if (!ok) {
        // 认证失败：清零未认证的输出字节，绝不更新防重放窗口。
        std::memset(out, 0, ct_size);
        return MediaDecryptStatus::auth_failed;
    }

    record_accepted(pn);
    out_size = ct_size;
    return MediaDecryptStatus::ok;
}

} // namespace pf::net
