#include "aaudio_player.h"

#include <aaudio/AAudio.h>
#include <android/log.h>

#include <chrono>
#include <cstring>

namespace pf::app {

namespace {
constexpr const char *kTag = "PlayfastAAudioOut";
} // namespace

AAudioPlayer::~AAudioPlayer()
{
    stop();
}

bool AAudioPlayer::start(pf_session *session)
{
    stop();
    if (session == nullptr) {
        return false;
    }
    session_ = session;
    running_.store(true, std::memory_order_release);
    need_reopen_.store(false, std::memory_order_release);
    if (!open_stream()) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "initial AAudio output open failed; will retry in watchdog");
        need_reopen_.store(true, std::memory_order_release);
    }
    watchdog_thread_ = std::thread([this] { watchdog_main(); });
    return true;
}

void AAudioPlayer::stop()
{
    running_.store(false, std::memory_order_release);
    need_reopen_.store(false, std::memory_order_release);
    cv_.notify_all();
    if (watchdog_thread_.joinable()) {
        watchdog_thread_.join();
    }
    close_stream();
    session_ = nullptr;
}

bool AAudioPlayer::open_stream()
{
    AAudioStreamBuilder *builder = nullptr;
    aaudio_result_t res = AAudio_createStreamBuilder(&builder);
    if (res != AAUDIO_OK || builder == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudio_createStreamBuilder failed: %s",
                            AAudio_convertResultToText(res));
        return false;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(PF_AUDIO_SAMPLE_RATE));
    AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(PF_AUDIO_CHANNELS));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setDataCallback(builder, &AAudioPlayer::on_audio_data, this);
    AAudioStreamBuilder_setErrorCallback(builder, &AAudioPlayer::on_audio_error, this);

    AAudioStream *stream = nullptr;
    res = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (res != AAUDIO_OK || stream == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudioStreamBuilder_openStream failed: %s",
                            AAudio_convertResultToText(res));
        return false;
    }

    res = AAudioStream_requestStart(stream);
    if (res != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudioStream_requestStart failed: %s",
                            AAudio_convertResultToText(res));
        AAudioStream_close(stream);
        return false;
    }

    const int32_t sr = AAudioStream_getSampleRate(stream);
    const int32_t burst = AAudioStream_getFramesPerBurst(stream);
    __android_log_print(ANDROID_LOG_INFO, kTag, "AAudio output started (sample_rate=%d, burst=%d)", sr, burst);

    const std::lock_guard<std::mutex> lock(mutex_);
    stream_ = stream;
    return true;
}

void AAudioPlayer::close_stream()
{
    AAudioStream *stream = nullptr;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stream = stream_;
        stream_ = nullptr;
    }
    if (stream != nullptr) {
        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
    }
}

void AAudioPlayer::watchdog_main()
{
    while (running_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(500), [this] {
            return !running_.load(std::memory_order_acquire) || need_reopen_.load(std::memory_order_acquire);
        });
        if (!running_.load(std::memory_order_acquire)) {
            break;
        }
        if (!need_reopen_.exchange(false, std::memory_order_acq_rel)) {
            continue;
        }
        lock.unlock();
        close_stream();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        if (running_.load(std::memory_order_acquire) && !open_stream()) {
            need_reopen_.store(true, std::memory_order_release);
        }
    }
}

int32_t AAudioPlayer::on_audio_data(AAudioStream *, void *user_data, void *audio_data, int32_t num_frames)
{
    auto *self = static_cast<AAudioPlayer *>(user_data);
    if (self == nullptr || audio_data == nullptr || num_frames <= 0) {
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    auto *out = static_cast<float *>(audio_data);
    const size_t total_samples = static_cast<size_t>(num_frames) * PF_AUDIO_CHANNELS;
    if (!self->running_.load(std::memory_order_acquire) || self->muted_.load(std::memory_order_acquire)
        || self->session_ == nullptr) {
        std::memset(out, 0, total_samples * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    uint32_t got = 0;
    const pf_result rv = pf_session_read_audio(self->session_, out, static_cast<uint32_t>(num_frames), &got);
    if (rv != PF_OK) {
        std::memset(out, 0, total_samples * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (got < static_cast<uint32_t>(num_frames)) {
        const size_t produced = static_cast<size_t>(got) * PF_AUDIO_CHANNELS;
        std::memset(out + produced, 0, (total_samples - produced) * sizeof(float));
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AAudioPlayer::on_audio_error(AAudioStream *, void *user_data, int32_t error)
{
    auto *self = static_cast<AAudioPlayer *>(user_data);
    if (self == nullptr || !self->running_.load(std::memory_order_acquire)) {
        return;
    }
    if (error == AAUDIO_ERROR_DISCONNECTED) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "AAudio output disconnected (route change); scheduling reopen");
        self->need_reopen_.store(true, std::memory_order_release);
        self->cv_.notify_all();
    } else {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudio output error: %s", AAudio_convertResultToText(error));
    }
}

} // namespace pf::app
