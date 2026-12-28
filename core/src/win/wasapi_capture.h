// Windows WASAPI Loopback 系统音频采集器。
// 采集当前系统默认渲染设备（扬声器/耳机）的混音输出，统一转换为 48 kHz 立体声 interleaved Float32，
// 按 10 ms（480 样本帧）为单位交给回调。支持插拔耳机或切换默认播放设备时的自动热切换。
#pragma once

#include "../net/audio_channel.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace pf::win {

class WasapiLoopbackCapture {
public:
    enum class PollStatus {
        ok,             // 正常（可能产出 0 帧或多帧）
        device_changed, // 检测到系统默认播放设备切换并已重建流（调用方应标记下一帧 discontinuous）
        no_device,      // 当前无可用播放设备（例如无头主机或音频服务不可用），已静默降级
        error,          // 不可恢复错误
    };

    // pcm 指向 480 帧立体声 interleaved Float32（长度 = 960 float）。
    // silent == true 表示本 10 ms 块全部为静音（WASAPI 标志 SILENT 或能量接近零）。
    using FrameCallback = std::function<void(const float *pcm, int64_t capture_time_us, bool silent)>;

    WasapiLoopbackCapture();
    ~WasapiLoopbackCapture();

    WasapiLoopbackCapture(const WasapiLoopbackCapture &) = delete;
    WasapiLoopbackCapture &operator=(const WasapiLoopbackCapture &) = delete;

    // 必须在固定的采集线程上调用 open / poll / close（COM 线程亲和性）。
    // 返回 true 表示采集流已启动；若系统没有播放设备则返回 false 并在 error 给出原因（之后 poll 会自动重试）。
    bool open(std::string &error);
    void close();

    // 非阻塞排干 WASAPI 采集队列，每凑齐 10 ms（480 帧）调用一次 on_frame。
    PollStatus poll(int64_t now_us, const FrameCallback &on_frame, std::string &error);

    bool active() const;
    uint32_t source_sample_rate() const;
    uint32_t source_channels() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pf::win
