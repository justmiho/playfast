// 低延迟远程桌面动态码率自适应（ABR）：
//   1. ArrivalDelayTracker（控制端接收侧）：按帧首包单向排队延迟增量（standing_queue_us，自动消除静态时钟差与
//      大帧体积序列化时间）、250 ms 快响丢包率与实收速率（rx_rate_kbps）持续采样，随 ClientReport 汇报给被控端。
//   2. AbrController（被控端发送侧）：结合排队膨胀、丢包率、中继单会话限速上限动态调节硬件编码器码率；
//      针对远程桌面“静止画面居多（App-Limited）”特点，明确禁止因实际发送码率低而误降目标码率（防静止坍塌）。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace pf::net {

struct ReceiverAbrMetrics {
    uint32_t standing_queue_us = 0; // 当前单向排队延迟增量（us，超出 10 秒基线的部分）
    uint32_t rx_rate_kbps = 0;      // 最近 250..500 ms 实收视频+FEC 速率（kbps）
    uint16_t fast_loss_permille = 0;
    bool valid = false;
};

class ArrivalDelayTracker {
public:
    void reset();

    // 每个解密后的视频包/FEC 包到达时调用（用于统计接收速率与 250 ms 快响丢包率）。
    void on_packet(uint16_t send_seq, size_t wire_bytes, int64_t now_us);

    // 每帧首包到达且解出 VideoFrameMeta.encoded_us 后（或收齐帧后用该帧首包到达时刻）喂入单向延迟样本。
    void on_frame_sample(int64_t host_encoded_us, int64_t first_packet_rx_us);

    ReceiverAbrMetrics snapshot(int64_t now_us) const;

private:
    static constexpr size_t kOwdBuckets = 10;     // 10 个 1 秒桶 = 10 秒基线滑窗
    static constexpr int64_t kOwdBucketUs = 1000000;
    static constexpr size_t kRateBuckets = 4;     // 4 个 250 ms 桶 = 1 秒滑窗
    static constexpr int64_t kRateBucketUs = 250000;

    struct OwdBucket {
        int64_t bucket_id = -1;
        int64_t min_owd_us = 0;
        bool valid = false;
    };
    struct RateBucket {
        int64_t bucket_id = -1;
        uint64_t bytes = 0;
        uint32_t loss_permille = 0;
        bool has_loss = false;
    };

    std::array<OwdBucket, kOwdBuckets> owd_buckets_{};
    int64_t smoothed_queue_us_ = 0;
    int64_t last_owd_sample_us_ = 0;
    bool has_owd_ = false;

    std::array<RateBucket, kRateBuckets> rate_buckets_{};
    bool seq_started_ = false;
    int64_t highest_seq_ = 0;
    uint64_t received_pkts_ = 0;
    int64_t subwin_start_us_ = 0;
    int64_t subwin_first_seq_ = 0;
    uint64_t subwin_received_ = 0;
    uint16_t latest_fast_loss_ = 0;
};

struct AbrConfig {
    bool enabled = true;
    uint32_t min_bitrate_kbps = 1500;
    uint32_t max_bitrate_kbps = 20000;
    uint32_t initial_bitrate_kbps = 20000;
};

struct AbrFeedback {
    uint32_t standing_queue_us = 0;
    uint32_t rx_rate_kbps = 0;
    uint32_t max_link_kbps = 0; // 0 = 无硬上限；中继模式下为服务端通告的单会话限速
    uint16_t loss_permille = 0;
    int64_t rtt_us = -1;
    bool relay_active = false;
    bool has_abr_telemetry = false;
};

class AbrController {
public:
    void reset(const AbrConfig &config, int64_t now_us);

    // 编码出一帧后记录实际输出字节数，用于识别“静止桌面（App-Limited）”与“满载发送”。
    void on_frame_encoded(size_t encoded_bytes, int64_t now_us);

    // 收到控制端 ClientReport 后更新目标码率。
    void on_feedback(const AbrFeedback &fb, int64_t now_us);

    // 检查是否需要把新的目标码率刷进硬件编码器（带变化幅度滞回与冷却时间，避免高频重配）。
    bool take_pending_bitrate(int64_t now_us, uint32_t &out_bitrate_kbps);

    // 当编码分辨率动态变化导致标称码率上限调整时，平滑更新上限而不丢失既有网络拥塞状态；
    // 若调用方紧接着按返回的目标码率重建了硬件编码器，传 mark_applied = true 同步刷新已生效码率。
    uint32_t update_max_bitrate_kbps(uint32_t new_max_bitrate_kbps, bool mark_applied = false);

    // 用户运行期显式修改 ABR 开关或目标/上限码率时调用：立即更新目标码率并标记需尽快应用到编码器。
    uint32_t reconfigure(bool enabled, uint32_t new_max_bitrate_kbps, bool mark_applied = false);

    uint32_t target_bitrate_kbps() const { return target_kbps_; }
    uint32_t applied_bitrate_kbps() const { return applied_kbps_; }
    uint32_t effective_max_kbps() const { return effective_cap_kbps(); }
    bool enabled() const { return config_.enabled; }

private:
    uint32_t effective_cap_kbps() const;
    uint32_t recent_tx_kbps(int64_t now_us) const;

    static constexpr size_t kTxBuckets = 4; // 4 x 250 ms
    static constexpr int64_t kTxBucketUs = 250000;
    struct TxBucket {
        int64_t bucket_id = -1;
        uint64_t bytes = 0;
    };

    AbrConfig config_{};
    uint32_t target_kbps_ = 20000;
    uint32_t applied_kbps_ = 20000;
    uint32_t external_cap_kbps_ = 0;
    int64_t min_rtt_us_ = -1;
    int64_t last_decrease_us_ = 0;
    int64_t last_increase_us_ = 0;
    int64_t last_apply_us_ = 0;
    uint32_t consecutive_overuse_ = 0;
    bool force_apply_ = false;
    std::array<TxBucket, kTxBuckets> tx_buckets_{};
};

} // namespace pf::net
