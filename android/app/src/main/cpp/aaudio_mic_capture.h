// Android AAudio 24 kHz 单声道 PCM16 麦克风采集（供 MiniSkydive AI 语音控屏直推 PF_AGENT_MSG_WS_AUDIO）。
// 约束：
//   - 实时采集回调只写入预分配无锁单生产者单消费者环形缓冲，绝不加锁、绝不分配内存或调 QUIC 发送接口；
//   - 支持三级降级（24k 低延迟语音 -> 24k 通用 -> 设备原生采样率/声道），并在发送线程内无杂音重采样至 24 kHz 单声道。
#pragma once

#include "playfast/core.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

struct AAudioStreamStruct;
using AAudioStream = AAudioStreamStruct;

namespace pf::app {

class AAudioMicCapture {
public:
    AAudioMicCapture();
    ~AAudioMicCapture();

    AAudioMicCapture(const AAudioMicCapture &) = delete;
    AAudioMicCapture &operator=(const AAudioMicCapture &) = delete;

    bool start(pf_session *session);
    void stop();
    bool running() const { return running_.load(std::memory_order_acquire); }
    uint64_t last_samples_sent() const { return total_samples_sent_.load(std::memory_order_acquire); }
    int32_t last_peak_abs() const { return peak_abs_sample_.load(std::memory_order_acquire); }

private:
    static constexpr uint32_t kTargetSampleRate = 24000u;
    static constexpr uint32_t kFrameSamples = 960u;      // 40 ms @ 24 kHz = 1920 bytes（与桌面端 voice_capture.h 对齐）
    static constexpr size_t kRingCapacity = 48000u * 4u; // 预分配环形缓冲（支持 48 kHz 下缓冲 4 秒）

    static int32_t on_mic_data(AAudioStream *stream, void *user_data, void *audio_data, int32_t num_frames);
    static void on_mic_error(AAudioStream *stream, void *user_data, int32_t error);

    size_t ring_write_mono(const int16_t *samples, size_t count);
    size_t ring_write_i16_interleaved(const int16_t *samples, size_t num_frames, int32_t channels);
    size_t ring_write_f32_interleaved(const float *samples, size_t num_frames, int32_t channels);
    size_t ring_read(int16_t *out, size_t count);
    void sender_main();

    pf_session *session_ = nullptr;
    AAudioStream *stream_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> disconnected_{false};
    std::atomic<uint64_t> total_samples_sent_{0};
    std::atomic<int32_t> peak_abs_sample_{0};

    uint32_t actual_rate_ = kTargetSampleRate;
    int32_t actual_channels_ = 1;
    int32_t actual_format_ = 1; // AAUDIO_FORMAT_PCM_I16

    std::vector<int16_t> ring_;
    std::atomic<size_t> head_{0}; // consumer read index
    std::atomic<size_t> tail_{0}; // producer write index

    std::mutex cv_mutex_;
    std::condition_variable cv_;
    std::thread sender_thread_;
};

} // namespace pf::app
