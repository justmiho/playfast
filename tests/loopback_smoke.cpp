// 本机回环的端到端测试：真的采集一块屏幕、硬编、走一遍 QUIC 控制面与 UDP 媒体面、硬解，
// 检查解出来的帧，并统计各环节耗时。
//
// 用法：loopback_smoke [--seconds <n>] [--output <n>] [--codec auto|h264|hevc|av1] [--bitrate <kbps>]
//                      [--pattern ticker|stress|none] [--connect <主机[:端口]>]
//                      [--code <8位校验码>] [--id <设备ID>] [--fingerprint <证书指纹>]
//
// --connect：不在进程里起被控端，而是连到一个已经在跑的 playfast-host（同一台机器上的另一个进程，
// 或者另一台机器），此时需通过 --code 传入 8 位校验码；--codec / --bitrate 可用于向被控端提出协商偏好。
//
// 退出码：0 通过；1 失败；77 跳过（这台机器没有可用的硬件编码器 / 解码器，或者没有可采集的桌面）。
//
// 测试期间会在被采集的屏幕上开一个不停重画的小窗口（ticker），否则屏幕静止时不会有帧。
// --pattern stress 换成一个 1600x900、不停滚动并且每 2 秒换一次画面的大窗口，看画面大幅变化时的码率和耗时。
// --pattern none 不开窗口，测屏幕静止时的情况：这时只要求连上之后拿得到一张不是空图的画面。

#include "playfast/core.h"

#include "ticker.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kSkip = 77;

bool is_dxgi_duplication_denied_by_os(ID3D11Device *device, uint32_t target_output, HRESULT &out_hr)
{
    out_hr = S_OK;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return false;
    }
    uint32_t seen = 0;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a, adapter.Reset()) {
        DXGI_ADAPTER_DESC1 ad{};
        adapter->GetDesc1(&ad);
        if ((ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o, output.Reset()) {
            DXGI_OUTPUT_DESC od{};
            if (FAILED(output->GetDesc(&od)) || !od.AttachedToDesktop) {
                continue;
            }
            if (seen++ == target_output) {
                // 在输出所属适配器上建临时设备探测 DuplicateOutput 是否被系统安全策略（锁屏/非交互会话）拒绝。
                ComPtr<ID3D11Device> probe_dev = device;
                ComPtr<ID3D11DeviceContext> probe_ctx;
                D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                  nullptr, 0, D3D11_SDK_VERSION, &probe_dev, nullptr, &probe_ctx);
                ComPtr<IDXGIOutput1> out1;
                if (probe_dev && SUCCEEDED(output.As(&out1))) {
                    ComPtr<IDXGIOutputDuplication> dup;
                    out_hr = out1->DuplicateOutput(probe_dev.Get(), &dup);
                    return out_hr == E_ACCESSDENIED || out_hr == DXGI_ERROR_SESSION_DISCONNECTED
                        || out_hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
                }
                return false;
            }
        }
    }
    return false;
}

const char *codec_label(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "H.264";
    case PF_CODEC_HEVC:
        return "HEVC";
    case PF_CODEC_AV1:
        return "AV1";
    }
    return "none";
}

struct Series {
    std::vector<int64_t> values;

    void add(int64_t value) { values.push_back(value); }

    // 数值按千分之一的单位存（微秒、字节），打印时除以 1000（毫秒、KB）。
    void print(const char *label, const char *unit = "ms")
    {
        if (values.empty()) {
            return;
        }
        std::sort(values.begin(), values.end());
        int64_t sum = 0;
        for (const int64_t value : values) {
            sum += value;
        }
        const auto at = [this](double q) {
            return values[std::min(values.size() - 1, static_cast<size_t>(q * static_cast<double>(values.size())))];
        };
        std::printf("  %-34s avg %6.2f  p50 %6.2f  p95 %6.2f  p99 %6.2f  max %6.2f %s\n", label,
                    static_cast<double>(sum) / static_cast<double>(values.size()) / 1000.0,
                    static_cast<double>(at(0.50)) / 1000.0, static_cast<double>(at(0.95)) / 1000.0,
                    static_cast<double>(at(0.99)) / 1000.0, static_cast<double>(values.back()) / 1000.0, unit);
    }
};

} // namespace

int main(int argc, char *argv[])
{
    int seconds = 3;
    pf::ticker::Options ticker_options;
    bool still = false; // 不开 ticker
    bool explicit_codec = false;
    pf_session_config config{};
    config.host = "loopback";
    config.loopback = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string_view arg = argv[i];
        const char *value = argv[i + 1];
        if (arg == "--seconds") {
            seconds = std::atoi(value);
        } else if (arg == "--output") {
            config.capture_output = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
        } else if (arg == "--bitrate") {
            config.bitrate_kbps = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
        } else if (arg == "--codec") {
            const std::string_view codec = value;
            if (codec == "auto") {
                config.codec = static_cast<pf_codec>(0);
                explicit_codec = false;
            } else if (codec == "h264") {
                config.codec = PF_CODEC_H264;
                explicit_codec = true;
            } else if (codec == "hevc") {
                config.codec = PF_CODEC_HEVC;
                explicit_codec = true;
            } else if (codec == "av1") {
                config.codec = PF_CODEC_AV1;
                explicit_codec = true;
            } else {
                std::fprintf(stderr, "invalid --codec value: %s\n", value);
                return 1;
            }
        } else if (arg == "--chroma") {
            const std::string_view ch = value;
            if (ch == "420" || ch == "4:2:0") {
                config.chroma = PF_CHROMA_420;
            } else if (ch == "444" || ch == "4:4:4") {
                config.chroma = PF_CHROMA_444;
            } else if (ch == "444-strict" || ch == "4:4:4-strict") {
                config.chroma = PF_CHROMA_444_STRICT;
            } else {
                std::fprintf(stderr, "invalid --chroma value: %s\n", value);
                return 1;
            }
        } else if (arg == "--connect") {
            config.host = value;
            config.loopback = 0;
        } else if (arg == "--code") {
            config.access_code = value;
        } else if (arg == "--id") {
            config.device_id = value;
        } else if (arg == "--fingerprint") {
            config.cert_fingerprint = value;
        } else if (arg == "--pattern") {
            ticker_options.stress = std::string_view(value) == "stress";
            still = std::string_view(value) == "none";
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    pf_output_info output{};
    const pf_result output_result = pf_get_capture_output(config.capture_output, &output);
    if (output_result != PF_OK) {
        std::printf("SKIP: capture output %u: %s\n", config.capture_output, pf_result_string(output_result));
        return kSkip;
    }
    std::printf("output %u: %s on %s, %ux%u at (%d,%d)\n", config.capture_output, output.name, output.adapter,
                output.width, output.height, output.x, output.y);

    // 这是"客户端"的设备，解码在它上面做。
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr)) {
        std::printf("SKIP: no hardware D3D11 device with video support (hr=0x%08lx)\n",
                    static_cast<unsigned long>(hr));
        return kSkip;
    }
    config.d3d11_device = device.Get();

    pf_session *session = nullptr;
    const pf_result create_result = pf_session_create(&config, &session);
    if (create_result == PF_ERR_UNSUPPORTED && config.loopback != 0 && !explicit_codec) {
        std::printf("SKIP: %s\n", pf_result_string(create_result));
        return kSkip;
    }
    if (create_result != PF_OK) {
        std::printf("FAILED: pf_session_create: %s\n", pf_result_string(create_result));
        return 1;
    }

    std::atomic<bool> stop_ticker{false};
    std::thread ticker([&] {
        if (!still) {
            pf::ticker::run(output.x + 60, output.y + 60, stop_ticker, ticker_options);
        }
    });

    Series capture_wait;
    Series convert;
    Series encode;
    Series network;
    Series queue_decode;
    Series total;
    Series frame_bytes; // 不含关键帧
    int slow_printed = 0;
    int64_t last_decoded_us = 0;
    uint64_t frames = 0;
    uint64_t keyframes = 0;
    uint64_t bytes = 0;
    uint64_t gaps = 0;
    uint64_t last_index = 0;
    bool failed = false;

    // 抽查用：把解出来的 NV12 拷到一张可以回读的纹理上。只在测试里这么做，正常路径不回读。
    ComPtr<ID3D11Texture2D> staging;
    int luma_min = 255;
    int luma_max = 0;
    int first_luma_min = 255; // 第一帧单独记：刚连上时拿到的必须是当前的桌面，不能是一张空图
    int first_luma_max = 0;

    const int64_t start = pf_clock_now_us();
    const int64_t deadline = start + static_cast<int64_t>(seconds) * 1000000;
    while (pf_clock_now_us() < deadline) {
        pf_frame frame{};
        const pf_result result = pf_session_acquire_frame(session, 100, &frame);
        if (result == PF_NO_FRAME) {
            continue;
        }
        if (result != PF_OK) {
            std::printf("FAILED: pf_session_acquire_frame: %s (%s)\n", pf_result_string(result),
                        pf_session_last_error(session));
            failed = true;
            break;
        }

        // 连别的机器时，对面的屏幕多大这里不知道，只在回环时核对尺寸。
        const bool size_ok = config.loopback == 0 ? frame.width != 0 && frame.height != 0
                                                  : frame.width == output.width && frame.height == output.height;
        const bool format_ok = (frame.format == PF_FRAME_FORMAT_D3D11_NV12)
            || (config.chroma != PF_CHROMA_420
                && (frame.format == PF_FRAME_FORMAT_D3D11_YUV444 || frame.format == PF_FRAME_FORMAT_D3D11_AYUV));
        if (!format_ok || frame.texture == nullptr || !size_ok) {
            std::printf("FAILED: unexpected frame: format=%d texture=%p %ux%u\n", static_cast<int>(frame.format),
                        frame.texture, frame.width, frame.height);
            failed = true;
            break;
        }

        auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (frames == 0) {
            std::printf("first frame: texture %ux%u dxgi_format=%d array=%u bind=0x%x, %u bytes, keyframe=%u\n",
                        desc.Width, desc.Height, static_cast<int>(desc.Format), desc.ArraySize, desc.BindFlags,
                        frame.encoded_bytes, frame.keyframe);
            const bool tex_fmt_ok = (frame.format == PF_FRAME_FORMAT_D3D11_NV12 && desc.Format == DXGI_FORMAT_NV12)
                || (frame.format == PF_FRAME_FORMAT_D3D11_YUV444 && desc.Format == DXGI_FORMAT_R8_UNORM
                    && desc.ArraySize >= 3)
                || (frame.format == PF_FRAME_FORMAT_D3D11_AYUV && desc.Format == DXGI_FORMAT_AYUV);
            if (!tex_fmt_ok || (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0 || frame.keyframe == 0) {
                std::printf("FAILED: first frame must be a valid keyframe in a shader-readable texture\n");
                failed = true;
                break;
            }
        }

        // 每隔一阵回读一帧的亮度平面，确认解出来的不是一张纯色（全黑、全绿是硬解出错时的典型样子）。
        if (frames % 30 == 0) {
            if (!staging) {
                D3D11_TEXTURE2D_DESC staging_desc = desc;
                staging_desc.ArraySize = 1;
                staging_desc.BindFlags = 0;
                staging_desc.MiscFlags = 0;
                staging_desc.Usage = D3D11_USAGE_STAGING;
                staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                device->CreateTexture2D(&staging_desc, nullptr, &staging);
            }
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (staging) {
                context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, frame.array_index, nullptr);
                if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                    const auto *base = static_cast<const uint8_t *>(mapped.pData);
                    int frame_min = 255;
                    int frame_max = 0;
                    for (uint32_t y = 0; y < frame.height; y += 8) {
                        const uint8_t *row = base + static_cast<size_t>(y) * mapped.RowPitch;
                        for (uint32_t x = 0; x < frame.width; x += 8) {
                            const int lum = (frame.format == PF_FRAME_FORMAT_D3D11_AYUV) ? row[4u * x + 2u] : row[x];
                            frame_min = std::min<int>(frame_min, lum);
                            frame_max = std::max<int>(frame_max, lum);
                        }
                    }
                    context->Unmap(staging.Get(), 0);
                    luma_min = std::min(luma_min, frame_min);
                    luma_max = std::max(luma_max, frame_max);
                    if (frames == 0) {
                        first_luma_min = frame_min;
                        first_luma_max = frame_max;
                    }
                }
            }
        }

        if (frames > 0 && frame.index != last_index + 1) {
            ++gaps;
        }
        last_index = frame.index;
        ++frames;
        keyframes += frame.keyframe;
        bytes += frame.encoded_bytes;
        if (frame.keyframe == 0) {
            frame_bytes.add(frame.encoded_bytes);
        }

        const pf_frame_timing &t = frame.timing;
        capture_wait.add(t.captured_us - t.source_present_us);
        convert.add(t.converted_us - t.captured_us);
        encode.add(t.encoded_us - t.converted_us);
        network.add(t.received_us - t.encoded_us);
        queue_decode.add(t.decoded_us - t.received_us);
        total.add(t.decoded_us - t.source_present_us);

        // 慢帧逐条列出来（最多 30 条），看尖峰出在哪个环节、离启动多久。
        const int64_t total_us = t.decoded_us - t.source_present_us;
        if (total_us > 30000 && slow_printed < 30) {
            ++slow_printed;
            std::printf("slow frame #%llu at +%lld ms (%.1f ms after the previous one)%s %u bytes: "
                        "capture %.1f + convert %.1f + encode %.1f + network %.1f + queue/decode %.1f = %.1f ms\n",
                        static_cast<unsigned long long>(frame.index),
                        static_cast<long long>((t.decoded_us - start) / 1000),
                        last_decoded_us != 0 ? static_cast<double>(t.decoded_us - last_decoded_us) / 1000.0 : 0.0,
                        frame.keyframe != 0 ? " KEY" : "", frame.encoded_bytes,
                        static_cast<double>(t.captured_us - t.source_present_us) / 1000.0,
                        static_cast<double>(t.converted_us - t.captured_us) / 1000.0,
                        static_cast<double>(t.encoded_us - t.converted_us) / 1000.0,
                        static_cast<double>(t.received_us - t.encoded_us) / 1000.0,
                        static_cast<double>(t.decoded_us - t.received_us) / 1000.0,
                        static_cast<double>(total_us) / 1000.0);
        }
        last_decoded_us = t.decoded_us;
    }
    const double elapsed = static_cast<double>(pf_clock_now_us() - start) / 1e6;

    stop_ticker.store(true);
    ticker.join();
    pf_session_stats stats{};
    pf_session_get_stats(session, &stats);
    pf_session_destroy(session);

    if (failed) {
        return 1;
    }

    std::printf("control: negotiated=%s%s, peer_device_id=%s, peer_cert=%.16s...\n",
                codec_label(stats.negotiated_codec), stats.negotiated_chroma_444 != 0 ? " 4:4:4" : "",
                stats.peer_device_id, stats.peer_cert_fingerprint);
    std::printf("%llu frames in %.1f s (%.1f fps), %llu keyframes, %llu gaps, %.0f kbps, avg %.1f KB/frame\n",
                static_cast<unsigned long long>(frames), elapsed, static_cast<double>(frames) / elapsed,
                static_cast<unsigned long long>(keyframes), static_cast<unsigned long long>(gaps),
                static_cast<double>(bytes) * 8.0 / 1000.0 / elapsed,
                frames != 0 ? static_cast<double>(bytes) / 1024.0 / static_cast<double>(frames) : 0.0);
    std::printf("transport: %llu frames received, %llu lost, %llu invalid datagrams, %llu queue overflows, "
                "%llu retransmission requests, %llu recovery requests, %llu keyframe requests, "
                "last round trip %.2f ms\n"
                "           %llu datagrams recovered by FEC, measured loss %.1f%%\n",
                static_cast<unsigned long long>(stats.frames_received),
                static_cast<unsigned long long>(stats.frames_lost),
                static_cast<unsigned long long>(stats.datagrams_invalid),
                static_cast<unsigned long long>(stats.queue_overflows),
                static_cast<unsigned long long>(stats.retransmit_requests),
                static_cast<unsigned long long>(stats.recovery_requests),
                static_cast<unsigned long long>(stats.keyframe_requests), static_cast<double>(stats.rtt_us) / 1000.0,
                static_cast<unsigned long long>(stats.packets_recovered),
                static_cast<double>(stats.loss_permille) / 10.0);
    std::printf("luma range seen in sampled frames: %d..%d (first frame alone: %d..%d)\n", luma_min, luma_max,
                first_luma_min, first_luma_max);
    frame_bytes.print("frame size (non-key)", "KB");
    std::printf("per-frame latency:\n");
    capture_wait.print("desktop present -> captured");
    convert.print("captured -> converted (submit)");
    encode.print("converted -> encoded");
    network.print("encoded -> received (network)");
    queue_decode.print("received -> decoded (queue+dec)");
    total.print("desktop present -> decoded");

    // 确认控制面协商结果完整回填。
    if (stats.negotiated_codec == 0 || stats.peer_device_id[0] == '\0' || stats.peer_cert_fingerprint[0] == '\0') {
        std::printf("FAILED: missing control-plane metadata in pf_session_stats\n");
        return 1;
    }

    // ticker 按刷新率重画，几秒钟里至少该有几十帧。
    // 若本机当前处于锁屏、UAC 或非交互会话（IDXGIOutput1::DuplicateOutput 返回 E_ACCESSDENIED 等），
    // 控制面已完成认证与硬件能力协商，而无法抓取桌面像素属于 Windows 安全边界预期行为，按头部约定返回 kSkip (77)。
    if (frames == 0 && config.loopback != 0) {
        HRESULT dup_hr = S_OK;
        if (is_dxgi_duplication_denied_by_os(device.Get(), config.capture_output, dup_hr)) {
            std::printf("SKIP: DXGI DuplicateOutput denied by OS (hr=0x%08lx, desktop locked/non-interactive); "
                        "control plane negotiated %s%s\n",
                        static_cast<unsigned long>(dup_hr), codec_label(stats.negotiated_codec),
                        stats.negotiated_chroma_444 != 0 ? " 4:4:4" : "");
            return kSkip;
        }
    }
    if (frames < (still ? 1u : 30u)) {
        std::printf("FAILED: only %llu frames arrived\n", static_cast<unsigned long long>(frames));
        return 1;
    }
    if (luma_max - luma_min < 32) {
        std::printf("FAILED: decoded picture looks flat\n");
        return 1;
    }
    // 屏幕静止时，新连上来的控制端只会收到这一帧。它要是空的，对面就一直看着一张黑图。
    if (first_luma_max - first_luma_min < 32) {
        std::printf("FAILED: the first frame looks flat (%d..%d): a client that connects to a still screen "
                    "would see nothing\n",
                    first_luma_min, first_luma_max);
        return 1;
    }
    std::printf("loopback smoke test passed\n");
    return 0;
}
