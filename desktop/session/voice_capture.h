#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace pf::ui_agent {

// Live 24 kHz mono signed PCM16 LE microphone streamer matching upstream MiniSkydive.
// Opens the OS recording device only while live voice is ON and releases it immediately when paused/stopped.
class LiveVoiceCapture final {
public:
    using OnPcmFn = std::function<void(const uint8_t *data, size_t size)>;
    using OnErrorFn = std::function<void()>;

    ~LiveVoiceCapture() { stop(); }

    bool start(OnPcmFn on_pcm, OnErrorFn on_error = {})
    {
        stop();
        if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            if (on_error) on_error();
            return false;
        }
        on_pcm_ = std::move(on_pcm);
        on_error_ = std::move(on_error);
        running_.store(true, std::memory_order_release);
        thread_ = std::jthread([this](std::stop_token token) { run(token); });
        return true;
    }

    void stop()
    {
        if (thread_.joinable()) {
            thread_.request_stop();
            thread_.join();
        }
        running_.store(false, std::memory_order_release);
    }

    bool running() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    void run(std::stop_token token)
    {
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_S16LE;
        spec.channels = 1;
        spec.freq = 24000;

        std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream(
            SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr),
            SDL_DestroyAudioStream);
        if (!stream || !SDL_ResumeAudioStreamDevice(stream.get())) {
            running_.store(false, std::memory_order_release);
            if (on_error_) on_error_();
            return;
        }

        // 40 ms chunks at 24 kHz mono PCM16 = 1920 bytes (exact match to upstream miniskydive_win.py).
        constexpr size_t kChunkBytes = 1920;
        std::vector<uint8_t> buf(kChunkBytes);
        size_t filled = 0;

        while (!token.stop_requested()) {
            const int got = SDL_GetAudioStreamData(
                stream.get(), buf.data() + filled, static_cast<int>(kChunkBytes - filled));
            if (got > 0) {
                filled += static_cast<size_t>(got);
                if (filled >= kChunkBytes) {
                    if (on_pcm_) on_pcm_(buf.data(), kChunkBytes);
                    filled = 0;
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        running_.store(false, std::memory_order_release);
    }

    OnPcmFn on_pcm_;
    OnErrorFn on_error_;
    std::atomic<bool> running_{false};
    std::jthread thread_;
};

} // namespace pf::ui_agent
