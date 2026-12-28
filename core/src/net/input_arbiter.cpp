#include "input_arbiter.h"

#include <algorithm>
#include <cstdlib>
#include <limits>

namespace pf::net {

namespace {

int64_t abs64(int32_t v)
{
    return v < 0 ? -static_cast<int64_t>(v) : static_cast<int64_t>(v);
}

} // namespace

LocalInputArbiter::LocalInputArbiter(int64_t hold_duration_us)
    : hold_duration_us_(hold_duration_us > 0 ? hold_duration_us : 0)
{
}

void LocalInputArbiter::set_hold_duration_us(int64_t hold_duration_us)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    hold_duration_us_ = hold_duration_us > 0 ? hold_duration_us : 0;
    if (hold_duration_us_ == 0) {
        blocked_until_us_ = 0;
        motion_window_start_us_ = 0;
        motion_accum_px_ = 0;
    }
}

int64_t LocalInputArbiter::hold_duration_us() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return hold_duration_us_;
}

void LocalInputArbiter::reset_active_hold()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    blocked_until_us_ = 0;
    motion_window_start_us_ = 0;
    motion_accum_px_ = 0;
}

bool LocalInputArbiter::activate_locked(int64_t now_us)
{
    const bool was_blocked = blocked_until_us_ > now_us;
    const int64_t target = now_us + hold_duration_us_;
    if (target > blocked_until_us_) {
        blocked_until_us_ = target;
    }
    motion_window_start_us_ = 0;
    motion_accum_px_ = 0;
    if (!was_blocked) {
        ++preemptions_;
        return true;
    }
    return false;
}

bool LocalInputArbiter::on_local_discrete_input(int64_t now_us)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (hold_duration_us_ <= 0) {
        return false;
    }
    return activate_locked(now_us);
}

bool LocalInputArbiter::on_local_mouse_motion(int32_t dx, int32_t dy, int64_t now_us)
{
    const int64_t dist = abs64(dx) + abs64(dy);
    if (dist == 0) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (hold_duration_us_ <= 0) {
        return false;
    }
    if (blocked_until_us_ > now_us) {
        // 已经处于本地抢占期间，任何物理鼠标移动直接续期 5 秒。
        return activate_locked(now_us);
    }
    if (motion_window_start_us_ == 0 || now_us < motion_window_start_us_
        || now_us - motion_window_start_us_ > kLocalMotionWindowUs) {
        motion_window_start_us_ = now_us;
        motion_accum_px_ = 0;
    }
    motion_accum_px_ += dist;
    if (motion_accum_px_ >= kLocalMotionDeadzonePx) {
        return activate_locked(now_us);
    }
    return false;
}

bool LocalInputArbiter::allow_remote(int64_t now_us)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (hold_duration_us_ <= 0 || now_us >= blocked_until_us_) {
        return true;
    }
    ++suppressed_events_;
    return false;
}

LocalInputArbiterSnapshot LocalInputArbiter::snapshot(int64_t now_us) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    LocalInputArbiterSnapshot out{};
    out.preemptions = preemptions_;
    out.suppressed_events = suppressed_events_;
    if (hold_duration_us_ > 0 && blocked_until_us_ > now_us) {
        out.blocked = true;
        out.blocked_until_us = blocked_until_us_;
        const int64_t rem_us = blocked_until_us_ - now_us;
        // 向上取整到毫秒，避免剩余 100 us 时提前显示 0 ms。
        const int64_t rem_ms = (rem_us + 999) / 1000;
        out.remaining_ms = static_cast<uint32_t>(std::min<int64_t>(rem_ms, std::numeric_limits<uint32_t>::max()));
    }
    return out;
}

} // namespace pf::net
