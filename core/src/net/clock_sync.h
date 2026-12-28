// 估计对端时钟和本地时钟差多少。纯逻辑。
//
// 做法和 NTP 一样：本地在 t0 发一个包，对端在它的时钟 T1 收到并立刻回，本地在 t3 收到回包。
//   往返时间 rtt = t3 - t0
//   时钟差 offset = T1 - (t0 + t3) / 2      （对端时钟 - 本地时钟，假设来回各花一半时间）
// 来回路径不对称时，误差最多 rtt / 2。所以在最近的一批样本里取 rtt 最小的那个：它排队最少、最可信。
// 只看最近的样本，是因为两台机器的晶振有几十 ppm 的偏差，时钟差会慢慢漂（每分钟几毫秒）。
#pragma once

#include <cstddef>
#include <cstdint>

namespace pf::net {

class ClockSync {
public:
    // 每 100 ms 一个样本时，这是最近 5 秒。
    static constexpr size_t kWindow = 50;

    // 不合理的样本（回包比发包还早）会被忽略，返回 false。
    bool add(int64_t sent_local_us, int64_t remote_us, int64_t received_local_us)
    {
        const int64_t rtt = received_local_us - sent_local_us;
        if (rtt < 0) {
            return false;
        }
        samples_[next_] = {rtt, remote_us - (sent_local_us + rtt / 2)};
        next_ = (next_ + 1) % kWindow;
        if (count_ < kWindow) {
            ++count_;
        }
        last_rtt_us_ = rtt;
        best_ = 0;
        for (size_t i = 1; i < count_; ++i) {
            if (samples_[i].rtt < samples_[best_].rtt) {
                best_ = i;
            }
        }
        return true;
    }

    bool valid() const { return count_ != 0; }
    int64_t offset_us() const { return valid() ? samples_[best_].offset : 0; } // 对端时钟 - 本地时钟
    int64_t last_rtt_us() const { return last_rtt_us_; }                         // 最近一个样本的往返时间
    int64_t to_local(int64_t remote_us) const { return remote_us - offset_us(); }

private:
    struct Sample {
        int64_t rtt = 0;
        int64_t offset = 0;
    };
    Sample samples_[kWindow];
    size_t count_ = 0;
    size_t next_ = 0;
    size_t best_ = 0;
    int64_t last_rtt_us_ = -1;
};

} // namespace pf::net
