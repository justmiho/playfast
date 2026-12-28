// 媒体面 UDP 数据报的 AEAD 认证加密（AES-256-GCM）与滑动窗口防重放。
// 纯逻辑，不碰 socket、不碰时钟，各平台通用。
//
// 线路封装格式（所有加密媒体包均以此发送，首字节 0xA0 落在 RFC 9443 的 128..191 区间，与 QUIC 零重叠）：
//
//   偏移      长度  含义
//   0         1     外层标记字节 kMediaCipherHeader（0xA0，表示 AES-256-GCM v1）
//   1         8     packet_number（大端 uint64_t，从 1 起严格单调递增，永不复用）
//   9         N     密文（长度与明文相同；明文首字节仍是 0x80 | PacketType）
//   9 + N     16    AES-256-GCM 认证标签（Tag）
//
// 密钥派生（仿 RFC 9001 §5.3）：
//   输入为 QUIC 控制面通过 TLS 1.3 exporter + SPAKE2 导出的 32 字节单方向密钥 dir_key：
//     enc_key = HMAC-SHA256(dir_key, "pf-media-aead-key-v1\x01")          (32 字节)
//     iv_base = HMAC-SHA256(dir_key, "pf-media-aead-iv-v1\x01")[0..11]   (12 字节)
//   每包 96-bit Nonce = iv_base XOR (0x00000000 || be64(packet_number))。
//   外层 9 字节头（标记字节 + packet_number）完整作为 AAD 参与认证。
//
// 防重放：
//   接收端维护 2048 包的滑动窗口（底层 4096-bit 环形位图避免窗口边缘字截断）。
//   解密前先只读预检 packet_number，重复或已滑出窗口的包直接跳过解密返回 replayed；
//   只有在 AEAD 认证标签校验通过后才推进窗口，防止伪造超大包号污染窗口。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct evp_cipher_ctx_st;

namespace pf::net {

constexpr uint8_t kMediaCipherHeader = 0xA0; // 160，高两位 10，稳落 RFC 9443 媒体区间 128..191
constexpr size_t kMediaCipherHeaderSize = 9; // 1B marker + 8B packet_number
constexpr size_t kMediaCipherTagSize = 16;   // AES-256-GCM 128-bit tag
constexpr size_t kMediaCipherOverhead = kMediaCipherHeaderSize + kMediaCipherTagSize; // 25 字节
constexpr size_t kMediaReplayWindow = 2048;

enum class MediaDecryptStatus {
    ok,          // 解密且验签成功，且通过防重放检查
    replayed,    // 网络层重复包或旧包重放（已见过或滑出防重放窗口）；应静默丢弃
    auth_failed, // 格式正确但 AEAD 认证标签校验失败（篡改、伪造或密钥不匹配）
    invalid,     // 未初始化、长度不足、首字节标记不对、包号为 0 或输出缓冲不足
};

// 单方向加密器（持有一个会话方向的密钥和单调包号）。
// 非线程安全；多线程共用发送路径时需由调用方加锁保护。
class MediaEncryptor {
public:
    MediaEncryptor() = default;
    ~MediaEncryptor();
    MediaEncryptor(const MediaEncryptor &) = delete;
    MediaEncryptor &operator=(const MediaEncryptor &) = delete;

    // 装载（或更换）32 字节方向密钥，重置 packet_number 为 1。
    bool reset(const std::array<uint8_t, 32> &direction_key);

    // 安全擦除密钥材料并停用加密器。
    void clear();

    bool active() const { return active_; }
    uint64_t next_packet_number() const { return next_pn_; }

    // 仅允许单调前推包号（绝不后退），用于测试大跨度乱序与防重放边界。
    bool advance_packet_number(uint64_t next_pn);

    // 将 plaintext（长度须 > 0）加密并封装进 out（容量至少 plaintext_size + kMediaCipherOverhead，不可与输入重叠）。
    // 成功返回 true 并写入 out_size。包号耗尽（达到上限）时返回 false 绝不复用 nonce。
    bool encrypt(const uint8_t *plaintext, size_t plaintext_size, uint8_t *out, size_t out_capacity,
                 size_t &out_size);

private:
    evp_cipher_ctx_st *ctx_ = nullptr;
    std::array<uint8_t, 12> iv_base_{};
    uint64_t next_pn_ = 1;
    bool active_ = false;
    bool exhausted_ = false;
};

// 单方向解密器（持有一个会话方向的密钥与 2048 包防重放滑动窗口）。
// 非线程安全，通常由收包线程独占。
class MediaDecryptor {
public:
    MediaDecryptor() = default;
    ~MediaDecryptor();
    MediaDecryptor(const MediaDecryptor &) = delete;
    MediaDecryptor &operator=(const MediaDecryptor &) = delete;

    // 装载（或更换）32 字节方向密钥，清空防重放窗口。
    bool reset(const std::array<uint8_t, 32> &direction_key);

    // 安全擦除密钥材料、清空防重放窗口并停用解密器。
    void clear();

    bool active() const { return active_; }
    uint64_t highest_packet_number() const { return highest_pn_; }

    // 解密并校验来自网络的密文数据报（out 不可与 datagram 重叠）。
    // 返回 ok 时 out_size 为明文长度；返回非 ok 时 out_size 为 0（验签失败的未认证字节会被清零）。
    MediaDecryptStatus decrypt(const uint8_t *datagram, size_t size, uint8_t *out, size_t out_capacity,
                               size_t &out_size);

private:
    static constexpr size_t kBitmapWords = 64; // 4096 bit 环形位图，严格大于 kMediaReplayWindow (2048)

    bool is_replayed(uint64_t pn) const;
    void record_accepted(uint64_t pn);

    evp_cipher_ctx_st *ctx_ = nullptr;
    std::array<uint8_t, 12> iv_base_{};
    bool active_ = false;
    bool initialized_ = false;
    uint64_t highest_pn_ = 0;
    uint64_t bitmap_[kBitmapWords] = {};
};

} // namespace pf::net
