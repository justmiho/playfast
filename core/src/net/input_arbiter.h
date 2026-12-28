// 键鼠输入争抢仲裁器（被控端本地物理输入优先）：
// 当被控端检测到本机物理键盘或鼠标输入时，立即进入可配置的优先锁定窗口（默认 5 秒），
// 在该窗口内拒绝/取消控制端远端键鼠注入；若本地用户持续操作则不断刷新倒计时，
// 本地停手满 5 秒后自动无缝恢复远端控制。
//
// 平台无关、线程安全、时间戳由调用方注入，便于高确定性单元测试。
#pragma once

#include <cstdint>
#include <mutex>

namespace pf::net {

constexpr int64_t kDefaultLocalInputHoldUs = 5'000'000; // 5 秒
constexpr int64_t kLocalMotionWindowUs = 300'000;       // 300 ms 移动防抖窗口
constexpr int32_t kLocalMotionDeadzonePx = 4;           // 未锁定时累计曼哈顿位移 >= 4 px 才触发，防桌面微振误触

struct LocalInputArbiterSnapshot {
    bool blocked = false;
    uint32_t remaining_ms = 0;
    int64_t blocked_until_us = 0;
    uint64_t preemptions = 0;
    uint64_t suppressed_events = 0;
};

class LocalInputArbiter {
public:
    explicit LocalInputArbiter(int64_t hold_duration_us = kDefaultLocalInputHoldUs);

    void set_hold_duration_us(int64_t hold_duration_us);
    int64_t hold_duration_us() const;

    // 清除当前锁定窗口和移动防抖累积（例如新客户端认证连入时重置，确保不带入历史锁定）。
    void reset_active_hold();

    // 被控端本机物理键盘按键、鼠标按键或滚轮事件。
    // 返回值：true 表示刚从“允许远端”进入“本地抢占”（调用方应立即释放远端已按住的键鼠）。
    bool on_local_discrete_input(int64_t now_us);

    // 被控端本机物理鼠标移动增量（像素）。
    // 未锁定时通过短窗口防抖过滤 1..3 px 传感器微振；已锁定时任何非零位移立即续期 5 秒。
    // 返回值：true 表示刚从“允许远端”进入“本地抢占”。
    bool on_local_mouse_motion(int32_t dx, int32_t dy, int64_t now_us);

    // 判定当前是否允许注入一条远端键鼠事件；若处于本地抢占窗口内，累加 suppressed_events 并返回 false。
    bool allow_remote(int64_t now_us);

    // 无副作用查询当前快照。
    LocalInputArbiterSnapshot snapshot(int64_t now_us) const;

private:
    bool activate_locked(int64_t now_us);

    mutable std::mutex mutex_;
    int64_t hold_duration_us_ = kDefaultLocalInputHoldUs;
    int64_t blocked_until_us_ = 0;
    int64_t motion_window_start_us_ = 0;
    int64_t motion_accum_px_ = 0;
    uint64_t preemptions_ = 0;
    uint64_t suppressed_events_ = 0;
};

} // namespace pf::net
