#include "fec.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace pf::net {

namespace {

// GF(2^8)，本原多项式 x^8 + x^4 + x^3 + x^2 + 1（0x11d）。
struct Tables {
    uint8_t inverse[256];
    uint8_t mul[256][256];

    Tables()
    {
        uint8_t exp[510];
        uint8_t log[256] = {};
        unsigned value = 1;
        for (unsigned i = 0; i < 255; ++i) {
            exp[i] = static_cast<uint8_t>(value);
            exp[i + 255] = static_cast<uint8_t>(value);
            log[value] = static_cast<uint8_t>(i);
            value <<= 1;
            if ((value & 0x100) != 0) {
                value ^= 0x11d;
            }
        }
        for (unsigned a = 0; a < 256; ++a) {
            for (unsigned b = 0; b < 256; ++b) {
                mul[a][b] = a == 0 || b == 0 ? uint8_t{0} : exp[log[a] + log[b]];
            }
        }
        inverse[0] = 0;
        for (unsigned a = 1; a < 256; ++a) {
            inverse[a] = exp[255 - log[a]];
        }
    }
};

const Tables &tables()
{
    static const Tables instance;
    return instance;
}

uint8_t coefficient(size_t parity, size_t data)
{
    // data < 128，255 - parity >= 192，两者不会相等，异或不为 0。
    return tables().inverse[data ^ (255 - parity)];
}

// dst ^= c * src
void mul_add(uint8_t *dst, const uint8_t *src, size_t size, uint8_t c)
{
    if (c == 0) {
        return;
    }
    const uint8_t *row = tables().mul[c];
    for (size_t i = 0; i < size; ++i) {
        dst[i] ^= row[src[i]];
    }
}

} // namespace

void fec_encode(const FecShard *data, size_t count, size_t parity_index, uint8_t *out, size_t length)
{
    std::memset(out, 0, length);
    for (size_t i = 0; i < count; ++i) {
        mul_add(out, data[i].data, std::min(data[i].size, length), coefficient(parity_index, i));
    }
}

bool fec_recover(const FecShard *data, size_t count, const FecShard *parity, const uint8_t *parity_indices,
                 size_t parity_count, size_t length, const FecMissing *missing, size_t missing_count)
{
    if (missing_count == 0) {
        return true;
    }
    if (count > kFecMaxBlockData || missing_count > parity_count || missing_count > kFecMaxBlockParity) {
        return false;
    }
    const size_t e = missing_count; // 用前 e 个冗余就够了
    for (size_t r = 0; r < e; ++r) {
        if (parity[r].data == nullptr || parity[r].size != length || parity_indices[r] >= kFecMaxBlockParity) {
            return false;
        }
    }
    for (size_t c = 0; c < e; ++c) {
        if (missing[c].index >= count || data[missing[c].index].data != nullptr || missing[c].size > length) {
            return false;
        }
    }

    // 每个冗余减掉已有数据的贡献，剩下的只和缺的那几个分片有关：S = A * D_missing。
    std::vector<uint8_t> syndromes(e * length);
    for (size_t r = 0; r < e; ++r) {
        uint8_t *s = syndromes.data() + r * length;
        std::memcpy(s, parity[r].data, length);
        for (size_t i = 0; i < count; ++i) {
            if (data[i].data != nullptr) {
                mul_add(s, data[i].data, std::min(data[i].size, length), coefficient(parity_indices[r], i));
            }
        }
    }

    // 对 A 求逆（高斯-约当消元）。
    const Tables &t = tables();
    std::vector<uint8_t> a(e * e);
    std::vector<uint8_t> inv(e * e, 0);
    for (size_t r = 0; r < e; ++r) {
        for (size_t c = 0; c < e; ++c) {
            a[r * e + c] = coefficient(parity_indices[r], missing[c].index);
        }
        inv[r * e + r] = 1;
    }
    for (size_t col = 0; col < e; ++col) {
        size_t pivot = col;
        while (pivot < e && a[pivot * e + col] == 0) {
            ++pivot;
        }
        if (pivot == e) {
            return false; // 只有冗余序号重复时才会这样
        }
        if (pivot != col) {
            for (size_t c = 0; c < e; ++c) {
                std::swap(a[pivot * e + c], a[col * e + c]);
                std::swap(inv[pivot * e + c], inv[col * e + c]);
            }
        }
        const uint8_t scale = t.inverse[a[col * e + col]];
        for (size_t c = 0; c < e; ++c) {
            a[col * e + c] = t.mul[scale][a[col * e + c]];
            inv[col * e + c] = t.mul[scale][inv[col * e + c]];
        }
        for (size_t r = 0; r < e; ++r) {
            const uint8_t factor = a[r * e + col];
            if (r == col || factor == 0) {
                continue;
            }
            for (size_t c = 0; c < e; ++c) {
                a[r * e + c] ^= t.mul[factor][a[col * e + c]];
                inv[r * e + c] ^= t.mul[factor][inv[col * e + c]];
            }
        }
    }

    // D_missing = A^-1 * S
    for (size_t c = 0; c < e; ++c) {
        std::memset(missing[c].out, 0, missing[c].size);
        for (size_t r = 0; r < e; ++r) {
            mul_add(missing[c].out, syndromes.data() + r * length, missing[c].size, inv[c * e + r]);
        }
    }
    return true;
}

uint32_t fec_percent_for_loss(uint32_t loss_permille)
{
    if (loss_permille == 0) {
        return 0;
    }
    return std::min<uint32_t>(2 + loss_permille * 3 / 10, 50);
}

uint32_t fec_percent_for_frame(uint32_t loss_permille, int64_t stream_age_us, bool keyframe, bool nack_disabled)
{
    // 首帧可能比首份 client_report 更早发出，起播保护不能依赖反馈中的 NACK 标志。
    constexpr int64_t kStartupUs = 1500000;
    const bool protect = keyframe || stream_age_us < kStartupUs || (nack_disabled && loss_permille > 0);
    const uint32_t floor = protect ? 10u : (nack_disabled ? 2u : 0u);
    return std::max(floor, fec_percent_for_loss(loss_permille));
}

} // namespace pf::net
