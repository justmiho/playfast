// Android AAudio 低延迟立体声 Float32 播放器（48 kHz）。
// 约束：dataCallback 实时线程严禁互斥锁阻塞、JNI 反射或堆分配；
//       遇到 AAUDIO_ERROR_DISCONNECTED（蓝牙/耳机切换）时唤醒独立线程安全重建音频流。
#pragma once

#include "playfast/core.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

struct AAudioStreamStruct;
using AAudioStream = AAudioStreamStruct;

namespace pf::app {

class AAudioPlayer {
public:
    AAudioPlayer() = default;
    ~AAudioPlayer();

    AAudioPlayer(const AAudioPlayer &) = delete;
    AAudioPlayer &operator=(const AAudioPlayer &) = delete;

    bool start(pf_session *session);
    void stop();
    void set_muted(bool muted) { muted_.store(muted, std::memory_order_release); }
    bool muted() const { return muted_.load(std::memory_order_acquire); }

private:
    static int32_t on_audio_data(AAudioStream *stream, void *user_data, void *audio_data, int32_t num_frames);
    static void on_audio_error(AAudioStream *stream, void *user_data, int32_t error);

    bool open_stream();
    void close_stream();
    void watchdog_main();

    pf_session *session_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> muted_{false};
    std::atomic<bool> need_reopen_{false};

    std::mutex mutex_;
    std::condition_variable cv_;
    AAudioStream *stream_ = nullptr;
    std::thread watchdog_thread_;
};

} // namespace pf::app
