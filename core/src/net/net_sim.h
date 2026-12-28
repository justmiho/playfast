// 开发用的"坏网络"模拟：在被控端这一头按设定丢包、重复、延迟（带抖动，抖动自然带来乱序）、周期性断流。
// 只用于测试丢包恢复，产品里不会打开。
//
// 用环境变量 PF_NET_SIM 打开，被控端启动时读一次：
//
//   PF_NET_SIM=loss=2,delay=20,jitter=10,dup=0.5,seed=7
//   PF_NET_SIM=delay=15,outage=60,period=2000
//
//   loss    丢包率，百分比（可以带小数）。每个包独立地丢。只作用于被控端发出去的视频包和冗余包（包括重传的）。
//   dup     重复率，百分比。作用范围同 loss。
//   delay   单程延迟，毫秒。两个方向都拖：被控端发出去的包晚这么久才发，收到的包晚这么久才处理，
//           所以控制端量到的往返时间是它的两倍。
//   jitter  在 delay 之上再随机多等 0..jitter 毫秒，只加在视频包和冗余包上。大于包间隔时会乱序。
//   outage  断流：每个周期的最后这么多毫秒里，两个方向的包全部丢掉。0 = 不断。
//   period  断流的周期，毫秒，默认 1000。
//   seed    随机数种子，默认 1。同一个种子、同样的包序列，丢哪些包是一样的。
//
// 打开期间会把系统定时器的精度调到 1 ms（timeBeginPeriod），不然延迟会有十几毫秒的误差。
#pragma once

#include "udp_socket.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace pf::net {

struct NetSimConfig {
    double loss_percent = 0.0;
    double dup_percent = 0.0;
    uint32_t delay_ms = 0;
    uint32_t jitter_ms = 0;
    uint32_t outage_ms = 0;
    uint32_t period_ms = 1000;
    uint32_t seed = 1;

    bool enabled() const
    {
        return loss_percent > 0.0 || dup_percent > 0.0 || delay_ms != 0 || jitter_ms != 0 || outage_ms != 0;
    }
};

// 解析 "loss=2,delay=20" 这样的文本。空串是合法的（什么都不开）。写错了返回 false 并说明错在哪。
bool parse_net_sim(const std::string &text, NetSimConfig &config, std::string &error);

class NetSim {
public:
    // socket 要活得比这个对象久。
    NetSim(UdpSocket &socket, const NetSimConfig &config);
    ~NetSim();
    NetSim(const NetSim &) = delete;
    NetSim &operator=(const NetSim &) = delete;

    // 代替 socket.send_to()，发视频包和冗余包：丢包、重复、延迟、抖动、断流都作用在它们上。
    // 几个线程可以同时调用。
    void send(const Endpoint &to, const uint8_t *data, size_t size);
    // 发别的包（host_report）：只有延迟和断流。
    void send_control(const Endpoint &to, const uint8_t *data, size_t size);

    // 收到的包要不要过一遍模拟（有延迟或者断流时要）。要的话：
    //   从 socket 收到一个包就 hold()（断流期间到的直接丢掉）；
    //   然后反复 release() 取"已经到点"的包来处理，取到返回 0 为止。
    // 这两个只能在一个线程上调。
    bool filters_incoming() const { return config_.delay_ms != 0 || config_.outage_ms != 0; }
    void hold(const Endpoint &from, const uint8_t *data, size_t size);
    size_t release(Endpoint &from, uint8_t *buffer, size_t capacity);

    uint64_t packets_seen() const { return seen_.load(); }             // 交给 send() 的包
    uint64_t packets_dropped() const { return dropped_.load(); }       // 其中按 loss 丢掉的
    uint64_t packets_duplicated() const { return duplicated_.load(); } // 其中重复了的
    uint64_t packets_cut() const { return cut_.load(); }               // 断流期间丢掉的（两个方向、所有种类）

private:
    struct Delayed {
        Endpoint peer;
        std::vector<uint8_t> data;
    };

    bool in_outage(int64_t now_us) const;
    void enqueue(const Endpoint &to, const uint8_t *data, size_t size, int64_t wait_us);
    void run();

    UdpSocket &socket_;
    NetSimConfig config_;
    int64_t started_us_ = 0;
    std::mutex rng_mutex_;
    std::mt19937 rng_; // 由 rng_mutex_ 保护
    std::atomic<uint64_t> seen_{0};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> duplicated_{0};
    std::atomic<uint64_t> cut_{0};

    // 有延迟时才用得到：按"该发出去的时刻"（微秒）排队，由一个线程到点发出。
    std::mutex mutex_;
    std::condition_variable wake_;
    std::multimap<int64_t, Delayed> queue_;
    bool stop_ = false;
    std::thread thread_;

    // 收到的包，按"该交给被控端的时刻"排队。只有调 hold / release 的那个线程碰它。
    std::multimap<int64_t, Delayed> incoming_;
};

} // namespace pf::net
