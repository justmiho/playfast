#include "aaudio_mic_capture.h"

#include "playfast/agent.h"

#include <aaudio/AAudio.h>
#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pf::app {

namespace {

constexpr const char *kTag = "PlayfastAAudioMic";

int16_t clamp_i16(int32_t v)
{
    return static_cast<int16_t>(std::clamp(v, -32768, 32767));
}

int16_t float_to_i16(float f)
{
    const float clamped = std::clamp(f, -1.0f, 1.0f);
    return static_cast<int16_t>(std::lrintf(clamped * 32767.0f));
}

struct OpenAttempt {
    int32_t sample_rate;
    int32_t channels;
    aaudio_performance_mode_t perf_mode;
    aaudio_input_preset_t preset;
    const char *label;
};

} // namespace

AAudioMicCapture::AAudioMicCapture()
    : ring_(kRingCapacity, 0)
{
}

AAudioMicCapture::~AAudioMicCapture()
{
    stop();
}

size_t AAudioMicCapture::ring_write_mono(const int16_t *samples, size_t count)
{
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t used = tail - head;
    const size_t avail = kRingCapacity - used;
    const size_t to_write = std::min(count, avail);
    for (size_t i = 0; i < to_write; ++i) {
        ring_[(tail + i) % kRingCapacity] = samples[i];
    }
    tail_.store(tail + to_write, std::memory_order_release);
    return to_write;
}

size_t AAudioMicCapture::ring_write_i16_interleaved(const int16_t *samples, size_t num_frames, int32_t channels)
{
    if (channels <= 1) {
        return ring_write_mono(samples, num_frames);
    }
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t used = tail - head;
    const size_t avail = kRingCapacity - used;
    const size_t to_write = std::min(num_frames, avail);
    const int32_t ch = std::max(1, channels);
    for (size_t i = 0; i < to_write; ++i) {
        int32_t sum = 0;
        const size_t base = i * static_cast<size_t>(ch);
        for (int32_t c = 0; c < ch; ++c) {
            sum += samples[base + static_cast<size_t>(c)];
        }
        ring_[(tail + i) % kRingCapacity] = clamp_i16(sum / ch);
    }
    tail_.store(tail + to_write, std::memory_order_release);
    return to_write;
}

size_t AAudioMicCapture::ring_write_f32_interleaved(const float *samples, size_t num_frames, int32_t channels)
{
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t used = tail - head;
    const size_t avail = kRingCapacity - used;
    const size_t to_write = std::min(num_frames, avail);
    const int32_t ch = std::max(1, channels);
    for (size_t i = 0; i < to_write; ++i) {
        float sum = 0.0f;
        const size_t base = i * static_cast<size_t>(ch);
        for (int32_t c = 0; c < ch; ++c) {
            sum += samples[base + static_cast<size_t>(c)];
        }
        ring_[(tail + i) % kRingCapacity] = float_to_i16(sum / static_cast<float>(ch));
    }
    tail_.store(tail + to_write, std::memory_order_release);
    return to_write;
}

size_t AAudioMicCapture::ring_read(int16_t *out, size_t count)
{
    const size_t head = head_.load(std::memory_order_relaxed);
    const size_t tail = tail_.load(std::memory_order_acquire);
    const size_t avail = tail - head;
    const size_t to_read = std::min(count, avail);
    for (size_t i = 0; i < to_read; ++i) {
        out[i] = ring_[(head + i) % kRingCapacity];
    }
    head_.store(head + to_read, std::memory_order_release);
    return to_read;
}

bool AAudioMicCapture::start(pf_session *session)
{
    stop();
    if (session == nullptr) {
        return false;
    }
    session_ = session;
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    disconnected_.store(false, std::memory_order_release);
    total_samples_sent_.store(0, std::memory_order_release);
    peak_abs_sample_.store(0, std::memory_order_release);

    const OpenAttempt attempts[] = {
        {static_cast<int32_t>(kTargetSampleRate), 1, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY,
         AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION, "24k/mono/low-latency/voice"},
        {static_cast<int32_t>(kTargetSampleRate), 1, AAUDIO_PERFORMANCE_MODE_NONE,
         AAUDIO_INPUT_PRESET_GENERIC, "24k/mono/none/generic"},
        {AAUDIO_UNSPECIFIED, AAUDIO_UNSPECIFIED, AAUDIO_PERFORMANCE_MODE_NONE,
         AAUDIO_INPUT_PRESET_GENERIC, "native/auto/none/generic"},
    };

    AAudioStream *stream = nullptr;
    const char *chosen_label = nullptr;
    aaudio_result_t last_res = AAUDIO_OK;

    for (const auto &attempt : attempts) {
        AAudioStreamBuilder *builder = nullptr;
        last_res = AAudio_createStreamBuilder(&builder);
        if (last_res != AAUDIO_OK || builder == nullptr) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudio_createStreamBuilder failed: %s",
                                AAudio_convertResultToText(last_res));
            session_ = nullptr;
            return false;
        }
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_INPUT);
        AAudioStreamBuilder_setPerformanceMode(builder, attempt.perf_mode);
        AAudioStreamBuilder_setInputPreset(builder, attempt.preset);
        if (attempt.sample_rate != AAUDIO_UNSPECIFIED) {
            AAudioStreamBuilder_setSampleRate(builder, attempt.sample_rate);
        }
        if (attempt.channels != AAUDIO_UNSPECIFIED) {
            AAudioStreamBuilder_setChannelCount(builder, attempt.channels);
        }
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setDataCallback(builder, &AAudioMicCapture::on_mic_data, this);
        AAudioStreamBuilder_setErrorCallback(builder, &AAudioMicCapture::on_mic_error, this);

        AAudioStream *candidate = nullptr;
        last_res = AAudioStreamBuilder_openStream(builder, &candidate);
        AAudioStreamBuilder_delete(builder);

        if (last_res == AAUDIO_OK && candidate != nullptr) {
            const aaudio_format_t fmt = AAudioStream_getFormat(candidate);
            if (fmt == AAUDIO_FORMAT_PCM_I16 || fmt == AAUDIO_FORMAT_PCM_FLOAT) {
                stream = candidate;
                chosen_label = attempt.label;
                actual_rate_ = static_cast<uint32_t>(std::max(8000, AAudioStream_getSampleRate(candidate)));
                actual_channels_ = std::max(1, AAudioStream_getChannelCount(candidate));
                actual_format_ = static_cast<int32_t>(fmt);
                break;
            }
            __android_log_print(ANDROID_LOG_WARN, kTag, "mic attempt %s opened unsupported format=%d",
                                attempt.label, static_cast<int>(fmt));
            AAudioStream_close(candidate);
        } else {
            __android_log_print(ANDROID_LOG_WARN, kTag, "mic attempt %s failed: %s",
                                attempt.label, AAudio_convertResultToText(last_res));
        }
    }

    if (stream == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "all AAudio mic open attempts failed (last=%s)",
                            AAudio_convertResultToText(last_res));
        session_ = nullptr;
        return false;
    }

    running_.store(true, std::memory_order_release);
    last_res = AAudioStream_requestStart(stream);
    if (last_res != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "start mic stream (%s) failed: %s",
                            chosen_label, AAudio_convertResultToText(last_res));
        running_.store(false, std::memory_order_release);
        AAudioStream_close(stream);
        session_ = nullptr;
        return false;
    }
    stream_ = stream;
    sender_thread_ = std::thread([this] { sender_main(); });
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "AAudio mic capture started [%s] rate=%u ch=%d fmt=%d -> 24000 Hz mono PCM16",
                        chosen_label, actual_rate_, actual_channels_, actual_format_);
    return true;
}

void AAudioMicCapture::stop()
{
    // 先停并关闭硬件流，确保 on_mic_data 回调不再向 ring_ 写入。
    if (stream_ != nullptr) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
    // 再通知发送线程退出并排空环形缓冲与重采样尾音，保证尾部 PCM 早于 input.audio.end 发出。
    running_.store(false, std::memory_order_release);
    cv_.notify_all();
    if (sender_thread_.joinable()) {
        sender_thread_.join();
    }
    session_ = nullptr;
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "AAudio mic capture stopped: samples=%llu peak=%d",
                        static_cast<unsigned long long>(total_samples_sent_.load(std::memory_order_acquire)),
                        peak_abs_sample_.load(std::memory_order_acquire));
}

void AAudioMicCapture::sender_main()
{
    constexpr size_t kReadBatch = 1024u;
    std::vector<int16_t> raw_batch(kReadBatch);
    std::vector<int16_t> input_buf;
    std::vector<int16_t> out_accum;
    input_buf.reserve(kReadBatch * 4u);
    out_accum.reserve(kFrameSamples * 2u);

    const bool need_resample = (actual_rate_ != kTargetSampleRate);
    const double step = static_cast<double>(actual_rate_) / static_cast<double>(kTargetSampleRate);
    double phase = 0.0;

    auto process_batch = [&](size_t got) {
        if (!need_resample) {
            out_accum.insert(out_accum.end(), raw_batch.begin(), raw_batch.begin() + static_cast<ptrdiff_t>(got));
        } else {
            input_buf.insert(input_buf.end(), raw_batch.begin(), raw_batch.begin() + static_cast<ptrdiff_t>(got));
            while (phase + 1.0 < static_cast<double>(input_buf.size())) {
                const auto idx = static_cast<size_t>(phase);
                const double frac = phase - static_cast<double>(idx);
                const double s0 = static_cast<double>(input_buf[idx]);
                const double s1 = static_cast<double>(input_buf[idx + 1]);
                const auto interp = static_cast<int32_t>(std::lrint(s0 + (s1 - s0) * frac));
                out_accum.push_back(clamp_i16(interp));
                phase += step;
            }
            const auto consumed = static_cast<size_t>(phase);
            if (consumed > 0 && consumed <= input_buf.size()) {
                input_buf.erase(input_buf.begin(), input_buf.begin() + static_cast<ptrdiff_t>(consumed));
                phase -= static_cast<double>(consumed);
            }
        }
    };

    auto record_peak_and_send = [&](const int16_t *samples, size_t count) {
        int32_t local_peak = 0;
        for (size_t i = 0; i < count; ++i) {
            const int32_t v = static_cast<int32_t>(samples[i]);
            const int32_t a = v < 0 ? -v : v;
            if (a > local_peak) {
                local_peak = a;
            }
        }
        int32_t prev_peak = peak_abs_sample_.load(std::memory_order_relaxed);
        while (local_peak > prev_peak
               && !peak_abs_sample_.compare_exchange_weak(prev_peak, local_peak, std::memory_order_release,
                                                          std::memory_order_relaxed)) {
        }
        total_samples_sent_.fetch_add(static_cast<uint64_t>(count), std::memory_order_release);
        pf_session_agent_send(session_, PF_AGENT_MSG_WS_AUDIO,
                              reinterpret_cast<const uint8_t *>(samples),
                              count * sizeof(int16_t));
    };

    auto flush_full_frames = [&](bool check_running) {
        size_t offset = 0;
        while (out_accum.size() - offset >= kFrameSamples &&
               (!check_running || running_.load(std::memory_order_acquire))) {
            record_peak_and_send(out_accum.data() + offset, kFrameSamples);
            offset += kFrameSamples;
        }
        if (offset > 0) {
            out_accum.erase(out_accum.begin(), out_accum.begin() + static_cast<ptrdiff_t>(offset));
        }
    };

    while (running_.load(std::memory_order_acquire)) {
        if (disconnected_.load(std::memory_order_acquire)) {
            __android_log_print(ANDROID_LOG_WARN, kTag, "mic stream disconnected; stopping capture thread");
            break;
        }
        const size_t got = ring_read(raw_batch.data(), kReadBatch);
        if (got == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        process_batch(got);
        flush_full_frames(true);
    }

    // 硬件流已关闭，安全排空剩余样本（包括不足一整帧的尾音）。
    if (!disconnected_.load(std::memory_order_acquire) && session_ != nullptr) {
        while (true) {
            const size_t got = ring_read(raw_batch.data(), kReadBatch);
            if (got == 0) {
                break;
            }
            process_batch(got);
            flush_full_frames(false);
        }
        if (!out_accum.empty()) {
            record_peak_and_send(out_accum.data(), out_accum.size());
            out_accum.clear();
        }
    }
}

int32_t AAudioMicCapture::on_mic_data(AAudioStream *, void *user_data, void *audio_data, int32_t num_frames)
{
    auto *self = static_cast<AAudioMicCapture *>(user_data);
    if (self == nullptr || !self->running_.load(std::memory_order_acquire) || audio_data == nullptr
        || num_frames <= 0) {
        return AAUDIO_CALLBACK_RESULT_STOP;
    }
    if (self->actual_format_ == AAUDIO_FORMAT_PCM_FLOAT) {
        self->ring_write_f32_interleaved(static_cast<const float *>(audio_data),
                                         static_cast<size_t>(num_frames),
                                         self->actual_channels_);
    } else {
        self->ring_write_i16_interleaved(static_cast<const int16_t *>(audio_data),
                                         static_cast<size_t>(num_frames),
                                         self->actual_channels_);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AAudioMicCapture::on_mic_error(AAudioStream *, void *user_data, int32_t error)
{
    auto *self = static_cast<AAudioMicCapture *>(user_data);
    if (self == nullptr) {
        return;
    }
    if (error == AAUDIO_ERROR_DISCONNECTED) {
        self->disconnected_.store(true, std::memory_order_release);
        self->cv_.notify_all();
    }
    __android_log_print(ANDROID_LOG_WARN, kTag, "AAudio mic error: %s", AAudio_convertResultToText(error));
}

} // namespace pf::app
