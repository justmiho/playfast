// 无锁单生产者单消费者（SPSC）定长环形队列：用于信令线程与 Relay Worker 线程之间零锁通信。
// head_ 与 tail_ 分别对齐至独立 64 字节缓存行，彻底避免跨核伪共享（false sharing）。
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace pf::srv {

#if defined(_MSC_VER)
#    pragma warning(push)
#    pragma warning(disable : 4324) // 有意按 64 字节缓存行对齐填充以避免跨核伪共享
#endif

template <typename T, size_t CapacityPow2>
class SpscRing {
    static_assert((CapacityPow2 & (CapacityPow2 - 1)) == 0 && CapacityPow2 >= 2,
                  "SpscRing capacity must be a power of 2 >= 2");

public:
    SpscRing() : storage_(std::make_unique<T[]>(CapacityPow2)) {}
    SpscRing(const SpscRing &) = delete;
    SpscRing &operator=(const SpscRing &) = delete;

    bool try_push(const T &item)
    {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) & kMask;
        if (next == head_.load(std::memory_order_acquire)) {
            return false;
        }
        storage_[tail] = item;
        tail_.store(next, std::memory_order_release);
        return true;
    }

    bool try_push(T &&item)
    {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) & kMask;
        if (next == head_.load(std::memory_order_acquire)) {
            return false;
        }
        storage_[tail] = std::move(item);
        tail_.store(next, std::memory_order_release);
        return true;
    }

    bool try_pop(T &out)
    {
        const size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        out = std::move(storage_[head]);
        head_.store((head + 1) & kMask, std::memory_order_release);
        return true;
    }

    bool empty() const
    {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

private:
    static constexpr size_t kMask = CapacityPow2 - 1;

    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    alignas(64) std::unique_ptr<T[]> storage_;
};

// 运行期定容的无锁 SPSC 环形队列：未 reset() 前不分配内存，支持按配置档位（如 --light）动态选择深度。
template <typename T>
class DynamicSpscRing {
public:
    DynamicSpscRing() = default;
    explicit DynamicSpscRing(size_t capacity_pow2) { reset(capacity_pow2); }
    DynamicSpscRing(const DynamicSpscRing &) = delete;
    DynamicSpscRing &operator=(const DynamicSpscRing &) = delete;

    // 仅在生产者与消费者均停止时调用；传入 0 释放底层缓冲区。
    void reset(size_t capacity)
    {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        if (capacity == 0) {
            storage_.reset();
            mask_ = 0;
            return;
        }
        size_t pow2 = 2;
        while (pow2 < capacity && pow2 < (size_t{1} << 20)) {
            pow2 <<= 1;
        }
        storage_ = std::make_unique<T[]>(pow2);
        mask_ = pow2 - 1;
    }

    size_t capacity() const { return storage_ ? (mask_ + 1) : 0; }

    bool try_push(const T &item)
    {
        if (!storage_) {
            return false;
        }
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) & mask_;
        if (next == head_.load(std::memory_order_acquire)) {
            return false;
        }
        storage_[tail] = item;
        tail_.store(next, std::memory_order_release);
        return true;
    }

    bool try_push(T &&item)
    {
        if (!storage_) {
            return false;
        }
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) & mask_;
        if (next == head_.load(std::memory_order_acquire)) {
            return false;
        }
        storage_[tail] = std::move(item);
        tail_.store(next, std::memory_order_release);
        return true;
    }

    bool try_pop(T &out)
    {
        if (!storage_) {
            return false;
        }
        const size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        out = std::move(storage_[head]);
        head_.store((head + 1) & mask_, std::memory_order_release);
        return true;
    }

    bool empty() const
    {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

private:
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    alignas(64) std::unique_ptr<T[]> storage_;
    size_t mask_ = 0;
};

#if defined(_MSC_VER)
#    pragma warning(pop)
#endif

} // namespace pf::srv
