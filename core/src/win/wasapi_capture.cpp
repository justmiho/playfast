#include "wasapi_capture.h"

#include "../log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pf::win {

namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kTargetRate = pf::net::kAudioSampleRate;
constexpr uint32_t kTargetChannels = pf::net::kAudioChannels;
constexpr uint32_t kTargetFrameSamples = pf::net::kAudioFrameSamples;
constexpr uint32_t kTargetFrameFloats = pf::net::kAudioFrameFloats;
constexpr int64_t kDeviceCheckIntervalUs = 1'000'000; // 每 1 秒检查一次默认输出设备是否切换
constexpr int64_t kRetryOpenIntervalUs = 2'000'000;   // 无设备时每 2 秒尝试重连一次
constexpr float kSilenceThreshold = 1e-5f;            // 约 -100 dBFS，视为纯静音

enum class SampleEncoding {
    unknown,
    float32,
    pcm16,
    pcm24_packed,
    pcm32,
};

struct SourceFormat {
    SampleEncoding encoding = SampleEncoding::unknown;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t block_align = 0;
};

std::string hr_hex(HRESULT hr)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

bool parse_wave_format(const WAVEFORMATEX *wf, SourceFormat &out)
{
    if (wf == nullptr || wf->nSamplesPerSec == 0 || wf->nChannels == 0 || wf->nBlockAlign == 0) {
        return false;
    }
    out = {};
    out.sample_rate = wf->nSamplesPerSec;
    out.channels = wf->nChannels;
    out.block_align = wf->nBlockAlign;

    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) {
        out.encoding = SampleEncoding::float32;
        return true;
    }
    if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        if (wf->wBitsPerSample == 16) {
            out.encoding = SampleEncoding::pcm16;
            return true;
        }
        if (wf->wBitsPerSample == 24) {
            out.encoding = SampleEncoding::pcm24_packed;
            return true;
        }
        if (wf->wBitsPerSample == 32) {
            out.encoding = SampleEncoding::pcm32;
            return true;
        }
        return false;
    }
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto *ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(wf);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) && wf->wBitsPerSample == 32) {
            out.encoding = SampleEncoding::float32;
            return true;
        }
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            if (wf->wBitsPerSample == 16) {
                out.encoding = SampleEncoding::pcm16;
                return true;
            }
            if (wf->wBitsPerSample == 24) {
                out.encoding = SampleEncoding::pcm24_packed;
                return true;
            }
            if (wf->wBitsPerSample == 32) {
                // Windows WASAPI 24-in-32 PCM 是左对齐高位有效的有符号 32 位整数，按 int32 缩放到 [-1, 1] 恰好准确。
                out.encoding = SampleEncoding::pcm32;
                return true;
            }
        }
    }
    return false;
}

float read_sample(const uint8_t *base, uint32_t channel, SampleEncoding encoding)
{
    switch (encoding) {
    case SampleEncoding::float32: {
        float v = 0.0f;
        std::memcpy(&v, base + static_cast<size_t>(channel) * 4u, sizeof(float));
        return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
    }
    case SampleEncoding::pcm16: {
        int16_t v = 0;
        std::memcpy(&v, base + static_cast<size_t>(channel) * 2u, sizeof(int16_t));
        return static_cast<float>(v) / 32768.0f;
    }
    case SampleEncoding::pcm24_packed: {
        const uint8_t *p = base + static_cast<size_t>(channel) * 3u;
        int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8)
            | (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16);
        return static_cast<float>(v) / 8388608.0f;
    }
    case SampleEncoding::pcm32: {
        int32_t v = 0;
        std::memcpy(&v, base + static_cast<size_t>(channel) * 4u, sizeof(int32_t));
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    default:
        return 0.0f;
    }
}

void downmix_frame_to_stereo(const uint8_t *frame_ptr, const SourceFormat &fmt, float &out_l, float &out_r)
{
    const uint32_t ch = fmt.channels;
    if (ch == 1) {
        const float m = read_sample(frame_ptr, 0, fmt.encoding);
        out_l = m;
        out_r = m;
        return;
    }
    if (ch == 2) {
        out_l = read_sample(frame_ptr, 0, fmt.encoding);
        out_r = read_sample(frame_ptr, 1, fmt.encoding);
        return;
    }
    // 标准 Windows 多声道布局（FL, FR, FC, LFE, BL, BR, SL, SR）。
    constexpr float kCenterWeight = 0.70710678f;
    constexpr float kSurroundWeight = 0.70710678f;
    const float fl = read_sample(frame_ptr, 0, fmt.encoding);
    const float fr = read_sample(frame_ptr, 1, fmt.encoding);
    if (ch == 4) {
        const float bl = read_sample(frame_ptr, 2, fmt.encoding);
        const float br = read_sample(frame_ptr, 3, fmt.encoding);
        out_l = std::clamp((fl + bl * kSurroundWeight) * 0.7f, -1.0f, 1.0f);
        out_r = std::clamp((fr + br * kSurroundWeight) * 0.7f, -1.0f, 1.0f);
        return;
    }
    if (ch == 6) {
        const float fc = read_sample(frame_ptr, 2, fmt.encoding);
        const float bl = read_sample(frame_ptr, 4, fmt.encoding);
        const float br = read_sample(frame_ptr, 5, fmt.encoding);
        out_l = std::clamp((fl + fc * kCenterWeight + bl * kSurroundWeight) * 0.6f, -1.0f, 1.0f);
        out_r = std::clamp((fr + fc * kCenterWeight + br * kSurroundWeight) * 0.6f, -1.0f, 1.0f);
        return;
    }
    if (ch >= 8) {
        const float fc = read_sample(frame_ptr, 2, fmt.encoding);
        const float bl = read_sample(frame_ptr, 4, fmt.encoding);
        const float br = read_sample(frame_ptr, 5, fmt.encoding);
        const float sl = read_sample(frame_ptr, 6, fmt.encoding);
        const float sr = read_sample(frame_ptr, 7, fmt.encoding);
        out_l = std::clamp((fl + fc * kCenterWeight + (bl + sl) * 0.5f * kSurroundWeight) * 0.6f, -1.0f, 1.0f);
        out_r = std::clamp((fr + fc * kCenterWeight + (br + sr) * 0.5f * kSurroundWeight) * 0.6f, -1.0f, 1.0f);
        return;
    }
    out_l = fl;
    out_r = fr;
}

bool is_frame_silent(const float *pcm)
{
    float peak = 0.0f;
    for (uint32_t i = 0; i < kTargetFrameFloats; ++i) {
        const float a = std::fabs(pcm[i]);
        if (a > peak) {
            peak = a;
        }
    }
    return peak < kSilenceThreshold;
}

WAVEFORMATEXTENSIBLE make_target_format()
{
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = static_cast<WORD>(kTargetChannels);
    wf.Format.nSamplesPerSec = kTargetRate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = static_cast<WORD>(wf.Format.nChannels * (wf.Format.wBitsPerSample / 8));
    wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

} // namespace

struct WasapiLoopbackCapture::Impl {
    bool com_initialized = false;
    bool com_owned = false;

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audio_client;
    ComPtr<IAudioCaptureClient> capture_client;
    std::wstring device_id;
    SourceFormat source_fmt{};
    bool active = false;

    int64_t last_device_check_us = 0;
    int64_t last_open_attempt_us = 0;

    // 线性重采样状态（仅 source_fmt.sample_rate != 48000 时使用）。
    bool have_prev_sample = false;
    float prev_l = 0.0f;
    float prev_r = 0.0f;
    double resample_pos = 0.0;

    // 已转成 48 kHz Stereo Float32 的输出 FIFO（每次凑满 480 帧吐出）。
    std::vector<float> fifo;
    size_t fifo_read_floats = 0;
    std::vector<float> scratch_stereo;

    bool ensure_com(std::string &error)
    {
        if (com_initialized) {
            return true;
        }
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            com_initialized = true;
            com_owned = true;
            return true;
        }
        if (hr == RPC_E_CHANGED_MODE) {
            // 调用线程已按其他套间模式初始化过 COM，直接使用，析构时不 CoUninitialize。
            com_initialized = true;
            com_owned = false;
            return true;
        }
        error = "CoInitializeEx failed: " + hr_hex(hr);
        return false;
    }

    void close_stream()
    {
        if (audio_client) {
            audio_client->Stop();
        }
        capture_client.Reset();
        audio_client.Reset();
        device.Reset();
        device_id.clear();
        source_fmt = {};
        active = false;
        have_prev_sample = false;
        prev_l = 0.0f;
        prev_r = 0.0f;
        resample_pos = 0.0;
        std::vector<float>().swap(fifo);
        std::vector<float>().swap(scratch_stereo);
        fifo_read_floats = 0;
    }

    bool query_default_device_id(std::wstring &out_id)
    {
        if (!enumerator) {
            return false;
        }
        ComPtr<IMMDevice> dev;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) || !dev) {
            return false;
        }
        LPWSTR raw_id = nullptr;
        if (FAILED(dev->GetId(&raw_id)) || raw_id == nullptr) {
            return false;
        }
        out_id.assign(raw_id);
        CoTaskMemFree(raw_id);
        return true;
    }

    bool open_stream(std::string &error)
    {
        close_stream();
        if (!ensure_com(error)) {
            return false;
        }
        if (!enumerator) {
            const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                                IID_PPV_ARGS(&enumerator));
            if (FAILED(hr)) {
                error = "CoCreateInstance(MMDeviceEnumerator) failed: " + hr_hex(hr);
                return false;
            }
        }

        HRESULT hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr) || !device) {
            error = "GetDefaultAudioEndpoint(eRender) failed: " + hr_hex(hr);
            return false;
        }
        LPWSTR raw_id = nullptr;
        if (SUCCEEDED(device->GetId(&raw_id)) && raw_id != nullptr) {
            device_id.assign(raw_id);
            CoTaskMemFree(raw_id);
        }

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(audio_client.GetAddressOf()));
        if (FAILED(hr) || !audio_client) {
            error = "IMMDevice::Activate(IAudioClient) failed: " + hr_hex(hr);
            close_stream();
            return false;
        }

        constexpr REFERENCE_TIME kBufferDuration100ns = 1'000'000; // 100 ms
        WAVEFORMATEXTENSIBLE target_wf = make_target_format();

        // 优先让 Windows WASAPI 引擎用 AUTOCONVERTPCM 直接输出 48 kHz 立体声 Float32；
        // 若驱动/系统版本不支持该组合，则自动回退到系统 MixFormat + 内置转换重采样。
        const DWORD auto_flags =
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, auto_flags, kBufferDuration100ns, 0,
                                      &target_wf.Format, nullptr);
        if (SUCCEEDED(hr)) {
            source_fmt.encoding = SampleEncoding::float32;
            source_fmt.sample_rate = kTargetRate;
            source_fmt.channels = kTargetChannels;
            source_fmt.block_align = target_wf.Format.nBlockAlign;
        } else {
            // Initialize 失败后需重新激活 IAudioClient（部分实现不允许在同一实例上重复 Initialize）。
            audio_client.Reset();
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void **>(audio_client.GetAddressOf()));
            if (FAILED(hr) || !audio_client) {
                error = "IMMDevice::Activate(IAudioClient fallback) failed: " + hr_hex(hr);
                close_stream();
                return false;
            }
            WAVEFORMATEX *mix_wf = nullptr;
            hr = audio_client->GetMixFormat(&mix_wf);
            if (FAILED(hr) || mix_wf == nullptr) {
                error = "IAudioClient::GetMixFormat failed: " + hr_hex(hr);
                close_stream();
                return false;
            }
            SourceFormat parsed{};
            const bool ok_fmt = parse_wave_format(mix_wf, parsed);
            hr = ok_fmt ? audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                                   kBufferDuration100ns, 0, mix_wf, nullptr)
                        : AUDCLNT_E_UNSUPPORTED_FORMAT;
            CoTaskMemFree(mix_wf);
            if (!ok_fmt || FAILED(hr)) {
                error = "IAudioClient::Initialize(loopback) failed: " + hr_hex(hr);
                close_stream();
                return false;
            }
            source_fmt = parsed;
        }

        hr = audio_client->GetService(IID_PPV_ARGS(&capture_client));
        if (FAILED(hr) || !capture_client) {
            error = "IAudioClient::GetService(IAudioCaptureClient) failed: " + hr_hex(hr);
            close_stream();
            return false;
        }

        hr = audio_client->Start();
        if (FAILED(hr)) {
            error = "IAudioClient::Start failed: " + hr_hex(hr);
            close_stream();
            return false;
        }

        active = true;
        pf::log(PF_LOG_INFO, "wasapi: loopback started (%u Hz, %u ch)", source_fmt.sample_rate, source_fmt.channels);
        return true;
    }

    void push_source_frames(const uint8_t *data, uint32_t frame_count, bool force_silent)
    {
        if (frame_count == 0) {
            return;
        }

        // 先转换成源采样率下的 stereo float。
        scratch_stereo.resize(static_cast<size_t>(frame_count) * kTargetChannels);
        if (force_silent || data == nullptr) {
            std::memset(scratch_stereo.data(), 0, scratch_stereo.size() * sizeof(float));
        } else if (source_fmt.encoding == SampleEncoding::float32 && source_fmt.channels == kTargetChannels) {
            std::memcpy(scratch_stereo.data(), data, scratch_stereo.size() * sizeof(float));
        } else {
            for (uint32_t i = 0; i < frame_count; ++i) {
                const uint8_t *fp = data + static_cast<size_t>(i) * source_fmt.block_align;
                float l = 0.0f;
                float r = 0.0f;
                downmix_frame_to_stereo(fp, source_fmt, l, r);
                scratch_stereo[static_cast<size_t>(i) * 2u] = l;
                scratch_stereo[static_cast<size_t>(i) * 2u + 1u] = r;
            }
        }

        if (source_fmt.sample_rate == kTargetRate) {
            fifo.insert(fifo.end(), scratch_stereo.begin(), scratch_stereo.end());
            return;
        }

        // 连续相位线性重采样：source_rate -> 48000 Hz。
        const double step = static_cast<double>(source_fmt.sample_rate) / static_cast<double>(kTargetRate);
        if (!have_prev_sample) {
            prev_l = scratch_stereo[0];
            prev_r = scratch_stereo[1];
            have_prev_sample = true;
            resample_pos = 0.0;
        }

        // 约定：位置 -1 对应 prev，位置 0..frame_count-1 对应本次 scratch_stereo。
        const double limit = static_cast<double>(frame_count) - 1.0;
        while (resample_pos < limit) {
            const int64_t idx = static_cast<int64_t>(std::floor(resample_pos));
            const double frac = resample_pos - static_cast<double>(idx);
            float l0 = 0.0f;
            float r0 = 0.0f;
            if (idx < 0) {
                l0 = prev_l;
                r0 = prev_r;
            } else {
                const auto u = static_cast<size_t>(idx);
                l0 = scratch_stereo[u * 2u];
                r0 = scratch_stereo[u * 2u + 1u];
            }
            const auto u1 = static_cast<size_t>(idx + 1);
            const float l1 = scratch_stereo[u1 * 2u];
            const float r1 = scratch_stereo[u1 * 2u + 1u];
            fifo.push_back(static_cast<float>(l0 + (l1 - l0) * frac));
            fifo.push_back(static_cast<float>(r0 + (r1 - r0) * frac));
            resample_pos += step;
        }
        prev_l = scratch_stereo[(static_cast<size_t>(frame_count) - 1u) * 2u];
        prev_r = scratch_stereo[(static_cast<size_t>(frame_count) - 1u) * 2u + 1u];
        resample_pos -= static_cast<double>(frame_count);
    }

    void compact_fifo()
    {
        if (fifo_read_floats == 0) {
            return;
        }
        if (fifo_read_floats >= fifo.size()) {
            fifo.clear();
            fifo_read_floats = 0;
            return;
        }
        if (fifo_read_floats >= kTargetFrameFloats * 8u) {
            const size_t remaining = fifo.size() - fifo_read_floats;
            std::memmove(fifo.data(), fifo.data() + fifo_read_floats, remaining * sizeof(float));
            fifo.resize(remaining);
            fifo_read_floats = 0;
        }
    }
};

WasapiLoopbackCapture::WasapiLoopbackCapture()
    : impl_(std::make_unique<Impl>())
{
}

WasapiLoopbackCapture::~WasapiLoopbackCapture()
{
    close();
}

bool WasapiLoopbackCapture::open(std::string &error)
{
    return impl_->open_stream(error);
}

void WasapiLoopbackCapture::close()
{
    if (!impl_) {
        return;
    }
    impl_->close_stream();
    impl_->enumerator.Reset();
    if (impl_->com_initialized && impl_->com_owned) {
        CoUninitialize();
    }
    impl_->com_initialized = false;
    impl_->com_owned = false;
}

WasapiLoopbackCapture::PollStatus WasapiLoopbackCapture::poll(int64_t now_us, const FrameCallback &on_frame,
                                                              std::string &error)
{
    if (!impl_->active) {
        if (now_us - impl_->last_open_attempt_us >= kRetryOpenIntervalUs) {
            impl_->last_open_attempt_us = now_us;
            std::string open_err;
            if (impl_->open_stream(open_err)) {
                impl_->last_device_check_us = now_us;
                return PollStatus::device_changed;
            }
        }
        return PollStatus::no_device;
    }

    // 定期检查系统默认播放设备是否已切换（例如插入耳机、切换扬声器）。
    if (now_us - impl_->last_device_check_us >= kDeviceCheckIntervalUs) {
        impl_->last_device_check_us = now_us;
        std::wstring current_default_id;
        if (impl_->query_default_device_id(current_default_id) && !current_default_id.empty()
            && current_default_id != impl_->device_id) {
            pf::log(PF_LOG_INFO, "wasapi: default render device changed, reopening loopback");
            std::string reopen_err;
            if (impl_->open_stream(reopen_err)) {
                return PollStatus::device_changed;
            }
            pf::log(PF_LOG_WARNING, "wasapi: reopen after device switch failed: %s", reopen_err.c_str());
            return PollStatus::no_device;
        }
    }

    for (;;) {
        UINT32 packet_frames = 0;
        HRESULT hr = impl_->capture_client->GetNextPacketSize(&packet_frames);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            pf::log(PF_LOG_INFO, "wasapi: audio device invalidated (%s), reopening", hr_hex(hr).c_str());
            std::string reopen_err;
            if (impl_->open_stream(reopen_err)) {
                impl_->last_device_check_us = now_us;
                return PollStatus::device_changed;
            }
            impl_->close_stream();
            impl_->last_open_attempt_us = now_us;
            return PollStatus::no_device;
        }
        if (FAILED(hr)) {
            error = "IAudioCaptureClient::GetNextPacketSize failed: " + hr_hex(hr);
            impl_->close_stream();
            impl_->last_open_attempt_us = now_us;
            return PollStatus::error;
        }
        if (packet_frames == 0) {
            break;
        }

        BYTE *data = nullptr;
        UINT32 num_frames = 0;
        DWORD flags = 0;
        hr = impl_->capture_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            pf::log(PF_LOG_INFO, "wasapi: GetBuffer invalidated (%s), reopening", hr_hex(hr).c_str());
            std::string reopen_err;
            if (impl_->open_stream(reopen_err)) {
                impl_->last_device_check_us = now_us;
                return PollStatus::device_changed;
            }
            impl_->close_stream();
            impl_->last_open_attempt_us = now_us;
            return PollStatus::no_device;
        }
        if (FAILED(hr)) {
            error = "IAudioCaptureClient::GetBuffer failed: " + hr_hex(hr);
            impl_->close_stream();
            impl_->last_open_attempt_us = now_us;
            return PollStatus::error;
        }

        const bool buffer_silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        impl_->push_source_frames(data, num_frames, buffer_silent);
        impl_->capture_client->ReleaseBuffer(num_frames);

        while (impl_->fifo.size() - impl_->fifo_read_floats >= kTargetFrameFloats) {
            const float *frame_pcm = impl_->fifo.data() + impl_->fifo_read_floats;
            const bool silent = is_frame_silent(frame_pcm);
            if (on_frame) {
                on_frame(frame_pcm, now_us, silent);
            }
            impl_->fifo_read_floats += kTargetFrameFloats;
        }
        impl_->compact_fifo();
    }

    return PollStatus::ok;
}

bool WasapiLoopbackCapture::active() const
{
    return impl_ && impl_->active;
}

uint32_t WasapiLoopbackCapture::source_sample_rate() const
{
    return impl_ ? impl_->source_fmt.sample_rate : 0;
}

uint32_t WasapiLoopbackCapture::source_channels() const
{
    return impl_ ? impl_->source_fmt.channels : 0;
}

} // namespace pf::win
