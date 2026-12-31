#include "net_sim.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

#  include <timeapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace pf::net {

namespace {

int64_t steady_us()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

} // namespace

bool parse_net_sim(const std::string &text, NetSimConfig &config, std::string &error)
{
    config = {};
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string item = text.substr(start, end - start);
        start = end + 1;
        if (item.empty()) {
            continue;
        }
        const size_t equals = item.find('=');
        const std::string key = item.substr(0, equals);
        const std::string value = equals == std::string::npos ? std::string() : item.substr(equals + 1);
        char *parsed_end = nullptr;
        const double number = std::strtod(value.c_str(), &parsed_end);
        if (value.empty() || *parsed_end != '\0' || !(number >= 0.0)) {
            error = "bad value in \"" + item + "\"";
            return false;
        }
        const bool percent = key == "loss" || key == "dup";
        if ((percent && number > 100.0) || (!percent && number > 10000.0 && key != "seed")) {
            error = "value out of range in \"" + item + "\"";
            return false;
        }
        if (key == "loss") {
            config.loss_percent = number;
        } else if (key == "dup") {
            config.dup_percent = number;
        } else if (key == "delay") {
            config.delay_ms = static_cast<uint32_t>(number);
        } else if (key == "jitter") {
            config.jitter_ms = static_cast<uint32_t>(number);
        } else if (key == "outage") {
            config.outage_ms = static_cast<uint32_t>(number);
        } else if (key == "period") {
            config.period_ms = static_cast<uint32_t>(number);
        } else if (key == "seed") {
            config.seed = static_cast<uint32_t>(number);
        } else {
            error = "unknown key \"" + key + "\" (known: loss, dup, delay, jitter, outage, period, seed)";
            return false;
        }
    }
    if (config.outage_ms != 0 && config.outage_ms >= config.period_ms) {
        error = "outage must be shorter than period (" + std::to_string(config.period_ms) + " ms)";
        return false;
    }
    return true;
}

NetSim::NetSim(UdpSocket &socket, const NetSimConfig &config)
    : socket_(socket)
    , config_(config)
    , started_us_(steady_us())
    , rng_(config.seed)
{
#if defined(_WIN32)
    timeBeginPeriod(1);
#endif
    if (config_.delay_ms != 0 || config_.jitter_ms != 0) {
        thread_ = std::thread([this] { run(); });
    }
}

NetSim::~NetSim()
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
#if defined(_WIN32)
    timeEndPeriod(1);
#endif
}

bool NetSim::in_outage(int64_t now_us) const
{
    if (config_.outage_ms == 0) {
        return false;
    }
    const int64_t period = static_cast<int64_t>(config_.period_ms) * 1000;
    const int64_t outage = static_cast<int64_t>(config_.outage_ms) * 1000;
    return (now_us - started_us_) % period >= period - outage;
}

void NetSim::send(const Endpoint &to, const uint8_t *data, size_t size)
{
    ++seen_;
    if (in_outage(steady_us())) {
        ++cut_;
        return;
    }
    bool drop = false;
    bool duplicate = false;
    int64_t wait_us[2] = {};
    {
        const std::lock_guard<std::mutex> lock(rng_mutex_);
        std::uniform_real_distribution<double> percent(0.0, 100.0);
        drop = percent(rng_) < config_.loss_percent;
        duplicate = !drop && percent(rng_) < config_.dup_percent;
        for (int64_t &wait : wait_us) {
            wait = static_cast<int64_t>(config_.delay_ms) * 1000;
            if (config_.jitter_ms != 0) {
                wait += std::uniform_int_distribution<int64_t>(0, static_cast<int64_t>(config_.jitter_ms) * 1000)(rng_);
            }
        }
    }
    if (drop) {
        ++dropped_;
        return;
    }
    enqueue(to, data, size, wait_us[0]);
    if (duplicate) {
        ++duplicated_;
        enqueue(to, data, size, wait_us[1]);
    }
}

void NetSim::send_control(const Endpoint &to, const uint8_t *data, size_t size)
{
    if (in_outage(steady_us())) {
        ++cut_;
        return;
    }
    enqueue(to, data, size, static_cast<int64_t>(config_.delay_ms) * 1000);
}

void NetSim::enqueue(const Endpoint &to, const uint8_t *data, size_t size, int64_t wait_us)
{
    if (!thread_.joinable()) {
        socket_.send_to(to, data, size);
        return;
    }
    Delayed delayed;
    delayed.peer = to;
    delayed.data.assign(data, data + size);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        queue_.emplace(steady_us() + wait_us, std::move(delayed));
    }
    wake_.notify_one();
}

void NetSim::run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        if (queue_.empty()) {
            wake_.wait(lock);
            continue;
        }
        const int64_t due = queue_.begin()->first;
        const int64_t now = steady_us();
        if (due > now) {
            wake_.wait_for(lock, std::chrono::microseconds(due - now));
            continue;
        }
        const Delayed delayed = std::move(queue_.begin()->second);
        queue_.erase(queue_.begin());
        lock.unlock();
        socket_.send_to(delayed.peer, delayed.data.data(), delayed.data.size());
        lock.lock();
    }
}

void NetSim::hold(const Endpoint &from, const uint8_t *data, size_t size)
{
    const int64_t now = steady_us();
    if (in_outage(now)) {
        ++cut_;
        return;
    }
    Delayed delayed;
    delayed.peer = from;
    delayed.data.assign(data, data + size);
    incoming_.emplace(now + static_cast<int64_t>(config_.delay_ms) * 1000, std::move(delayed));
}

size_t NetSim::release(Endpoint &from, uint8_t *buffer, size_t capacity)
{
    if (incoming_.empty() || incoming_.begin()->first > steady_us()) {
        return 0;
    }
    const Delayed &delayed = incoming_.begin()->second;
    const size_t size = std::min(delayed.data.size(), capacity);
    from = delayed.peer;
    std::memcpy(buffer, delayed.data.data(), size);
    incoming_.erase(incoming_.begin());
    return size;
}

} // namespace pf::net
