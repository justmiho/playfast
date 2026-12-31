#include "sha256.h"

#include "playfast/client_common.h"
#include "utf8_util.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace pf::client {
namespace {

constexpr std::array<uint32_t, 64> kRoundConstants = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

constexpr uint32_t rotr(uint32_t x, uint32_t n) noexcept
{
    return (x >> n) | (x << (32u - n));
}

constexpr uint32_t load_be32(const uint8_t *p) noexcept
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

constexpr void store_be32(uint8_t *p, uint32_t v) noexcept
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

constexpr void store_be64(uint8_t *p, uint64_t v) noexcept
{
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(v & 0xFFu);
        v >>= 8;
    }
}

} // namespace

Sha256::Sha256()
{
    reset();
}

void Sha256::reset()
{
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    bit_len_ = 0;
    buffer_len_ = 0;
    std::memset(buffer_, 0, sizeof(buffer_));
}

void Sha256::transform(const uint8_t block[64])
{
    uint32_t w[64];
    for (size_t i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (size_t i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (size_t i = 0; i < 64; ++i) {
        const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + w[i];
        const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const void *data, size_t len)
{
    if (data == nullptr || len == 0) {
        return;
    }
    const auto *bytes = static_cast<const uint8_t *>(data);
    bit_len_ += static_cast<uint64_t>(len) * 8u;
    size_t offset = 0;
    if (buffer_len_ > 0) {
        const size_t take = (len < (64 - buffer_len_)) ? len : (64 - buffer_len_);
        std::memcpy(buffer_ + buffer_len_, bytes, take);
        buffer_len_ += take;
        offset += take;
        if (buffer_len_ == 64) {
            transform(buffer_);
            buffer_len_ = 0;
        }
    }
    while (offset + 64 <= len) {
        transform(bytes + offset);
        offset += 64;
    }
    if (offset < len) {
        buffer_len_ = len - offset;
        std::memcpy(buffer_, bytes + offset, buffer_len_);
    }
}

void Sha256::finish(uint8_t out[32])
{
    uint8_t pad[64]{};
    pad[0] = 0x80u;
    const size_t cur = buffer_len_;
    const size_t pad_len = (cur < 56) ? (56 - cur) : (120 - cur);
    const uint64_t saved_bits = bit_len_;
    update(pad, pad_len);
    uint8_t len_bytes[8]{};
    store_be64(len_bytes, saved_bits);
    update(len_bytes, 8);
    bit_len_ = saved_bits;
    for (size_t i = 0; i < 8; ++i) {
        store_be32(out + i * 4, state_[i]);
    }
}

std::string Sha256::finish_hex()
{
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t digest[32]{};
    finish(digest);
    std::string hex(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(digest[i] >> 4) & 0x0Fu];
        hex[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    return hex;
}

void secure_wipe(std::string &s) noexcept
{
    if (!s.empty()) {
        volatile char *p = s.data();
        for (size_t i = 0; i < s.size(); ++i) {
            p[i] = 0;
        }
    }
    s.clear();
}

void secure_wipe(std::vector<uint8_t> &buf) noexcept
{
    if (!buf.empty()) {
        volatile uint8_t *p = buf.data();
        for (size_t i = 0; i < buf.size(); ++i) {
            p[i] = 0;
        }
    }
    buf.clear();
}

bool is_valid_sha256_hex(std::string_view hex)
{
    const std::string_view trimmed = trim_ascii(hex);
    if (trimmed.size() != 64) {
        return false;
    }
    for (char c : trimmed) {
        if (!is_hex_digit(c)) {
            return false;
        }
    }
    return true;
}

std::string sha256_bytes_hex(std::string_view data)
{
    Sha256 hasher;
    hasher.update(data.data(), data.size());
    return hasher.finish_hex();
}

bool sha256_file_hex(const std::string &utf8_path, std::string &out_hex, std::string &out_error)
{
    out_hex.clear();
    out_error.clear();
    if (utf8_path.empty()) {
        out_error = "文件路径为空";
        return false;
    }
    const std::u8string u8(reinterpret_cast<const char8_t *>(utf8_path.data()), utf8_path.size());
    const std::filesystem::path fs_path(u8);
    std::ifstream ifs(fs_path, std::ios::binary);
    if (!ifs.is_open()) {
        out_error = "无法读取已下载文件进行校验";
        return false;
    }
    Sha256 hasher;
    std::vector<char> buf(65536);
    while (ifs.good()) {
        ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = ifs.gcount();
        if (got > 0) {
            hasher.update(buf.data(), static_cast<size_t>(got));
        }
    }
    if (ifs.bad()) {
        out_error = "读取文件失败";
        return false;
    }
    out_hex = hasher.finish_hex();
    return true;
}

} // namespace pf::client
