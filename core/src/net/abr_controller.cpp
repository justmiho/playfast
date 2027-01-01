#include "abr_controller.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pf::net {

// ---- ArrivalDelayTracker ----

void ArrivalDelayTracker::reset()
{
    owd_buckets_ = {};
    smoothed_queue_us_ = 0;
    last_owd_sample_us_ = 0;
    has_owd_ = false;

    rate_buckets_ = {};
    seq_started_ = false;
    highest_seq_ = 0;
    received_pkts_ = 0;
    subwin_start_us_ = 0;
    subwin_first_seq_ = 0;
    subwin_received_ = 0;
    latest_fast_loss_ = 0;
}

void ArrivalDelayTracker::on_packet(uint16_t send_seq, size_t wire_bytes, int64_t now_us)
{
    const int64_t bid = now_us / kRateBucketUs;
    RateBucket &rb = rate_buckets_[static_cast<size_t>(bid >= 0 ? (bid % static_cast<int64_t>(kRateBuckets)) : 0)];
    if (rb.bucket_id != bid) {
        rb.bucket_id = bid;
        rb.bytes = 0;
        rb.loss_permille = 0;
        rb.has_loss = false;
    }
    rb.bytes += wire_bytes;

    if (!seq_started_) {
        seq_started_ = true;
        highest_seq_ = send_seq;
        received_pkts_ = 1;
        subwin_start_us_ = now_us;
        subwin_first_seq_ = highest_seq_;
        subwin_received_ = 1;
        return;
    }

    const int16_t delta = static_cast<int16_t>(static_cast<uint16_t>(send_seq - static_cast<uint16_t>(highest_seq_)));
    if (delta > 0) {
        highest_seq_ += delta;
    }
    ++received_pkts_;

    if (now_us - subwin_start_us_ >= kRateBucketUs) {
        const uint64_t expected = static_cast<uint64_t>(highest_seq_ - subwin_first_seq_);
        const uint64_t got = received_pkts_ - subwin_received_;
        if (expected >= 12) {
            const uint32_t permille =
                static_cast<uint32_t>((expected > got ? (expected - got) : 0) * 1000ull / expected);
            rb.loss_permille = permille;
            rb.has_loss = true;
            latest_fast_loss_ = static_cast<uint16_t>(std::min<uint32_t>(permille, 1000u));
            subwin_start_us_ = now_us;
            subwin_first_seq_ = highest_seq_;
            subwin_received_ = received_pkts_;
        } else if (now_us - subwin_start_us_ >= 1000000) {
            // 极低发包率（静态桌面）：刷新子窗口避免卡死在旧丢包值
            latest_fast_loss_ = 0;
            subwin_start_us_ = now_us;
            subwin_first_seq_ = highest_seq_;
            subwin_received_ = received_pkts_;
        }
    }
}

void ArrivalDelayTracker::on_frame_sample(int64_t host_encoded_us, int64_t first_packet_rx_us)
{
    if (host_encoded_us <= 0 || first_packet_rx_us <= 0) {
        return;
    }
    const int64_t raw_owd = first_packet_rx_us - host_encoded_us;
    const int64_t bid = first_packet_rx_us / kOwdBucketUs;
    OwdBucket &b = owd_buckets_[static_cast<size_t>(bid >= 0 ? (bid % static_cast<int64_t>(kOwdBuckets)) : 0)];
    if (!b.valid || b.bucket_id != bid) {
        b.bucket_id = bid;
        b.min_owd_us = raw_owd;
        b.valid = true;
    } else if (raw_owd < b.min_owd_us) {
        b.min_owd_us = raw_owd;
    }

    int64_t min_owd = raw_owd;
    for (const OwdBucket &ob : owd_buckets_) {
        if (ob.valid && (bid - ob.bucket_id) < static_cast<int64_t>(kOwdBuckets) && ob.min_owd_us < min_owd) {
            min_owd = ob.min_owd_us;
        }
    }

    const int64_t inst_queue = std::clamp<int64_t>(raw_owd - min_owd, 0, 2'000'000);
    if (!has_owd_) {
        smoothed_queue_us_ = inst_queue;
        has_owd_ = true;
    } else {
        // 排队膨胀快跟（alpha=0.5），回落略平滑（alpha=0.25）抗单帧抖动毛刺。
        if (inst_queue >= smoothed_queue_us_) {
            smoothed_queue_us_ = (smoothed_queue_us_ + inst_queue) / 2;
        } else {
            smoothed_queue_us_ = (smoothed_queue_us_ * 3 + inst_queue) / 4;
        }
    }
    last_owd_sample_us_ = first_packet_rx_us;
}

ReceiverAbrMetrics ArrivalDelayTracker::snapshot(int64_t now_us) const
{
    ReceiverAbrMetrics m{};
    m.valid = has_owd_ || seq_started_;

    // 如果超过 1 秒没有新帧样本（静止桌面），排队延迟自然衰减回 0。
    if (has_owd_ && now_us - last_owd_sample_us_ <= 1000000) {
        m.standing_queue_us = static_cast<uint32_t>(std::clamp<int64_t>(smoothed_queue_us_, 0, 2'000'000));
    } else {
        m.standing_queue_us = 0;
    }

    const int64_t cur_bid = now_us / kRateBucketUs;
    uint64_t total_bytes = 0;
    int64_t active_buckets = 0;
    uint32_t max_loss = 0;
    for (const RateBucket &rb : rate_buckets_) {
        if (rb.bucket_id >= 0 && (cur_bid - rb.bucket_id) >= 0 && (cur_bid - rb.bucket_id) < 2) {
            total_bytes += rb.bytes;
            ++active_buckets;
        }
        if (rb.bucket_id >= 0 && (cur_bid - rb.bucket_id) >= 0
            && (cur_bid - rb.bucket_id) < static_cast<int64_t>(kRateBuckets) && rb.has_loss) {
            max_loss = std::max(max_loss, rb.loss_permille);
        }
    }
    if (active_buckets > 0) {
        // 计算最近 500 ms 窗口内实收速率（kbps）：bytes * 8 / window_ms
        const int64_t window_us = std::max<int64_t>((now_us - (cur_bid - 1) * kRateBucketUs), kRateBucketUs);
        const uint64_t kbps = (total_bytes * 8000ull) / static_cast<uint64_t>(window_us);
        m.rx_rate_kbps = static_cast<uint32_t>(std::min<uint64_t>(kbps, 1'000'000ull));
    }
    m.fast_loss_permille = static_cast<uint16_t>(std::min<uint32_t>(std::max<uint32_t>(max_loss, latest_fast_loss_), 1000u));
    return m;
}

// ---- AbrController ----

void AbrController::reset(const AbrConfig &config, int64_t now_us)
{
    config_ = config;
    config_.min_bitrate_kbps = std::clamp<uint32_t>(config_.min_bitrate_kbps != 0 ? config_.min_bitrate_kbps : 1500u,
                                                    500u, 100000u);
    config_.max_bitrate_kbps = std::max(config_.max_bitrate_kbps != 0 ? config_.max_bitrate_kbps : 20000u,
                                        config_.min_bitrate_kbps);
    const uint32_t init_req = config_.initial_bitrate_kbps != 0 ? config_.initial_bitrate_kbps : config_.max_bitrate_kbps;
    target_kbps_ = std::clamp(init_req, config_.min_bitrate_kbps, config_.max_bitrate_kbps);
    applied_kbps_ = target_kbps_;
    external_cap_kbps_ = 0;
    min_rtt_us_ = -1;
    last_decrease_us_ = now_us;
    last_increase_us_ = now_us;
    last_apply_us_ = now_us;
    consecutive_overuse_ = 0;
    force_apply_ = false;
    tx_buckets_ = {};
}

uint32_t AbrController::effective_cap_kbps() const
{
    if (external_cap_kbps_ > 0 && external_cap_kbps_ < config_.max_bitrate_kbps) {
        return std::max(external_cap_kbps_, config_.min_bitrate_kbps);
    }
    return config_.max_bitrate_kbps;
}

uint32_t AbrController::recent_tx_kbps(int64_t now_us) const
{
    const int64_t cur_bid = now_us / kTxBucketUs;
    uint64_t total_bytes = 0;
    for (const TxBucket &tb : tx_buckets_) {
        if (tb.bucket_id >= 0 && (cur_bid - tb.bucket_id) >= 0 && (cur_bid - tb.bucket_id) < 2) {
            total_bytes += tb.bytes;
        }
    }
    const int64_t window_us = std::max<int64_t>(now_us - (cur_bid - 1) * kTxBucketUs, kTxBucketUs);
    const uint64_t kbps = (total_bytes * 8000ull) / static_cast<uint64_t>(window_us);
    return static_cast<uint32_t>(std::min<uint64_t>(kbps, 1'000'000ull));
}

void AbrController::on_frame_encoded(size_t encoded_bytes, int64_t now_us)
{
    const int64_t bid = now_us / kTxBucketUs;
    TxBucket &tb = tx_buckets_[static_cast<size_t>(bid >= 0 ? (bid % static_cast<int64_t>(kTxBuckets)) : 0)];
    if (tb.bucket_id != bid) {
        tb.bucket_id = bid;
        tb.bytes = 0;
    }
    tb.bytes += encoded_bytes;
}

void AbrController::on_feedback(const AbrFeedback &fb, int64_t now_us)
{
    external_cap_kbps_ = fb.max_link_kbps;
    const uint32_t cap = effective_cap_kbps();

    // 即使 ABR 被用户关闭，中继服务端下发的硬限速上限仍然生效，避免触发服务端令牌桶丢包。
    if (!config_.enabled) {
        const uint32_t clamped = std::min(config_.max_bitrate_kbps, cap);
        if (clamped != target_kbps_) {
            target_kbps_ = clamped;
            force_apply_ = true;
        }
        return;
    }

    if (fb.rtt_us > 0) {
        if (min_rtt_us_ < 0 || fb.rtt_us < min_rtt_us_) {
            min_rtt_us_ = fb.rtt_us;
        } else {
            // 极缓慢上漂以适应路径切换（如直连切中继）。
            min_rtt_us_ = min_rtt_us_ + (fb.rtt_us - min_rtt_us_) / 64;
        }
    }

    if (target_kbps_ > cap) {
        target_kbps_ = cap;
        force_apply_ = true;
    }

    const int64_t base_rtt = min_rtt_us_ > 0 ? min_rtt_us_ : 20000;
    const uint32_t queue_high_us = static_cast<uint32_t>(std::clamp<int64_t>(base_rtt / 4, 22000, 38000));
    const uint32_t queue_severe_us = static_cast<uint32_t>(std::clamp<int64_t>(base_rtt / 2, 42000, 80000));

    const bool severe_queue = fb.has_abr_telemetry && fb.standing_queue_us >= queue_severe_us;
    const bool mild_queue = fb.has_abr_telemetry && fb.standing_queue_us >= queue_high_us;
    const bool severe_loss = fb.loss_permille >= 150;
    const bool high_loss = fb.loss_permille >= 80;

    if (mild_queue) {
        ++consecutive_overuse_;
    } else {
        consecutive_overuse_ = 0;
    }

    const bool congested = severe_queue || consecutive_overuse_ >= 3 || high_loss;
    if (congested) {
        // 至少间隔 200 ms 才执行下一次乘性降速，防止单次突波连续连砍多次。
        if (now_us - last_decrease_us_ >= 200000) {
            const double factor = (severe_queue || severe_loss) ? 0.78 : 0.85;
            uint32_t next = static_cast<uint32_t>(static_cast<double>(target_kbps_) * factor);

            // 仅在持续满载发送，或存在重度排队/真实丢包时才用对端实收速率锚定下降幅度，
            // 避免间歇滚屏（滑 200ms 停 300ms）叠加模拟器/系统调度毛刺把 50 Mbps 一刀腰斩。
            const uint32_t tx_kbps = recent_tx_kbps(now_us);
            const bool saturated_tx = tx_kbps >= (target_kbps_ * 70u) / 100u;
            const bool real_congestion_signal = severe_queue || fb.loss_permille >= 25;
            if (fb.has_abr_telemetry && fb.rx_rate_kbps > 0
                && (saturated_tx || (real_congestion_signal && tx_kbps >= (target_kbps_ * 45u) / 100u))) {
                const uint32_t rx_anchor = static_cast<uint32_t>(static_cast<double>(fb.rx_rate_kbps) * 0.90);
                next = std::min(next, std::max(config_.min_bitrate_kbps, rx_anchor));
            }

            target_kbps_ = std::clamp(next, config_.min_bitrate_kbps, cap);
            last_decrease_us_ = now_us;
            last_increase_us_ = now_us;
            consecutive_overuse_ = 0;
            force_apply_ = true;
        }
        return;
    }

    // 正常区间：排队低于 10 ms 且丢包低于 2%，允许在冷却期后平滑回升；
    // 关键：桌面静止（tx_kbps 很低）时绝不下调 target_kbps_，且若此前因拥塞降过码率仍允许平滑恢复回标称画质。
    const bool healthy = (!fb.has_abr_telemetry || fb.standing_queue_us < 10000) && fb.loss_permille < 20;
    if (healthy && target_kbps_ < cap && (now_us - last_decrease_us_ >= 400000) && (now_us - last_increase_us_ >= 300000)) {
        const uint32_t tx_kbps = recent_tx_kbps(now_us);
        const uint32_t nominal_kbps = std::min(config_.initial_bitrate_kbps, cap);
        const bool recovering_dip = target_kbps_ < nominal_kbps;
        const bool actively_probing = tx_kbps >= (target_kbps_ * 60u) / 100u;
        if (recovering_dip || actively_probing) {
            const uint32_t step = std::max<uint32_t>((target_kbps_ * 8u) / 100u, 200u);
            target_kbps_ = std::min(cap, target_kbps_ + step);
            last_increase_us_ = now_us;
        }
    }
}

bool AbrController::take_pending_bitrate(int64_t now_us, uint32_t &out_bitrate_kbps)
{
    if (target_kbps_ == applied_kbps_) {
        force_apply_ = false;
        return false;
    }
    const uint32_t diff = target_kbps_ > applied_kbps_ ? (target_kbps_ - applied_kbps_) : (applied_kbps_ - target_kbps_);
    const uint32_t threshold = std::max<uint32_t>((applied_kbps_ * 8u) / 100u, 150u);
    const int64_t min_interval = (target_kbps_ < applied_kbps_ || force_apply_) ? 150000 : 200000;
    if (now_us - last_apply_us_ < min_interval) {
        return false;
    }
    if (!force_apply_ && diff < threshold && target_kbps_ != effective_cap_kbps()) {
        return false;
    }
    applied_kbps_ = target_kbps_;
    last_apply_us_ = now_us;
    force_apply_ = false;
    out_bitrate_kbps = applied_kbps_;
    return true;
}

uint32_t AbrController::update_max_bitrate_kbps(uint32_t new_max_bitrate_kbps, bool mark_applied)
{
    const uint32_t old_cap = effective_cap_kbps();
    const bool was_at_ceiling = (target_kbps_ >= old_cap);
    config_.max_bitrate_kbps =
        std::max(new_max_bitrate_kbps != 0 ? new_max_bitrate_kbps : 20000u, config_.min_bitrate_kbps);
    config_.initial_bitrate_kbps = config_.max_bitrate_kbps;
    const uint32_t next_cap = effective_cap_kbps();

    if (!config_.enabled || was_at_ceiling || target_kbps_ > next_cap) {
        target_kbps_ = next_cap;
    } else {
        target_kbps_ = std::clamp(target_kbps_, config_.min_bitrate_kbps, next_cap);
    }
    if (mark_applied) {
        applied_kbps_ = target_kbps_;
        force_apply_ = false;
    } else if (target_kbps_ != applied_kbps_) {
        force_apply_ = true;
    }
    return target_kbps_;
}

uint32_t AbrController::reconfigure(bool enabled, uint32_t new_max_bitrate_kbps, bool mark_applied)
{
    config_.enabled = enabled;
    config_.max_bitrate_kbps =
        std::max(new_max_bitrate_kbps != 0 ? new_max_bitrate_kbps : 20000u, config_.min_bitrate_kbps);
    config_.initial_bitrate_kbps = config_.max_bitrate_kbps;
    const uint32_t next_cap = effective_cap_kbps();
    target_kbps_ = next_cap;
    consecutive_overuse_ = 0;
    if (mark_applied) {
        applied_kbps_ = target_kbps_;
        force_apply_ = false;
    } else {
        force_apply_ = (target_kbps_ != applied_kbps_);
    }
    return target_kbps_;
}

} // namespace pf::net
