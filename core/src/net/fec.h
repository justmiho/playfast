// 前向纠错：GF(2^8) 上的 Cauchy Reed-Solomon，纯逻辑。
//
// 一块里有 k 个数据分片，给它算 m 个冗余分片；k 个数据里丢了不超过"收到的冗余个数"的任意几个，都能算回来。
// 限制：k <= kFecMaxBlockData，m <= kFecMaxBlockParity（两者之和不能超过 256，这是 GF(2^8) 决定的）。
//
// 分片可以不一样长：短的当作后面补了 0。冗余分片的长度（length）要不小于最长的数据分片。
//
// 冗余 j 对数据 i 的系数是 1 / (i xor (255 - j))。Cauchy 矩阵的任意方子阵都可逆，所以拿到哪几个冗余都行。
#pragma once

#include <cstddef>
#include <cstdint>

namespace pf::net {

constexpr size_t kFecMaxBlockData = 128;
constexpr size_t kFecMaxBlockParity = 64;

struct FecShard {
    const uint8_t *data = nullptr; // nullptr = 这个分片没有（丢了）
    size_t size = 0;
};

struct FecMissing {
    size_t index = 0;       // 第几个数据分片
    uint8_t *out = nullptr; // 算出来写到这里
    size_t size = 0;        // 写多少字节（这个分片的真实长度）
};

// 算第 parity_index 个冗余分片，写 length 字节到 out。
void fec_encode(const FecShard *data, size_t count, size_t parity_index, uint8_t *out, size_t length);

// 把缺的数据分片算回来。
//   data            count 个数据分片，缺的那些 data 为 nullptr
//   parity          手里的冗余分片，每个都是 length 字节；parity_indices[i] 是它的序号
//   missing         要算回来的分片，必须正好是 data 里缺的那些
// 冗余不够（parity_count < missing_count）或者参数不对返回 false，不写任何东西。
bool fec_recover(const FecShard *data, size_t count, const FecShard *parity, const uint8_t *parity_indices,
                 size_t parity_count, size_t length, const FecMissing *missing, size_t missing_count);

// 丢包率（千分之几）对应加多少冗余（百分之几，相对数据包数）。0 表示不加。
// 是拍的：按"每帧约 30 个包时，冗余不够用的帧不到 1%"估的，没有在真实网络上调过。
uint32_t fec_percent_for_loss(uint32_t loss_permille);

// 以首个编码帧为时间原点；RTT 与首个丢包统计窗口收敛前也要保护画面。
uint32_t fec_percent_for_frame(uint32_t loss_permille, int64_t stream_age_us, bool keyframe, bool nack_disabled);

} // namespace pf::net
