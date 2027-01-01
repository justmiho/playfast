// M5 动态码率自适应（ABR）单元测试 + 真实 GPU 硬件编码器零 IDR 在线改码率实测。

#include "encoder.h"
#include "net/abr_controller.h"
#include "net/media_packet.h"

#if defined(_WIN32)
#  include "win/d3d11_util.h"
#  include "win/hw_decoder.h"
#  include "win/hw_encoder.h"
#  include "win/video_converter.h"
#  include <dxgi1_2.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <vector>

using namespace pf;
using namespace pf::net;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

void test_client_report_ext_roundtrip()
{
    ClientReport r{};
    r.client_id = 0x12345678u;
    r.refresh_request = 3;
    r.have_last_good = true;
    r.last_good = 99;
    r.client_time_us = 123456789;
    r.loss_permille = 42;
    r.has_abr_telemetry = true;
    r.relay_active = true;
    r.nack_disabled = true;
    r.standing_queue_us = 28500;
    r.rx_rate_kbps = 7400;
    r.max_link_kbps = 12000;

    uint8_t buf[kClientReportExtSize];
    const size_t n = write_client_report_ext(r, buf);
    CHECK(n == kClientReportExtSize);

    ClientReport out{};
    CHECK(parse_client_report(buf, n, out));
    CHECK(out.has_abr_telemetry && out.relay_active && out.nack_disabled);
    CHECK(out.standing_queue_us == 28500 && out.rx_rate_kbps == 7400 && out.max_link_kbps == 12000);
    CHECK(out.have_last_good && out.last_good == 99);

    // 截断的带 ABR 标志包必须拒收。
    CHECK(!parse_client_report(buf, kClientReportSize, out));
}

void test_arrival_delay_tracker_clock_offset_immunity()
{
    ArrivalDelayTracker tracker;
    // 模拟两端静态时钟差高达 +500 秒，首包到达排队从 0 -> 45 ms -> 0 ms。
    const int64_t offset = 500'000'000ll;
    int64_t host_t = 1'000'000ll;
    for (int i = 0; i < 30; ++i) {
        tracker.on_frame_sample(host_t, host_t + offset + 12000); // 12 ms 固定传播延迟
        tracker.on_packet(static_cast<uint16_t>(i), 1200, host_t + offset + 12000);
        host_t += 16667;
    }
    ReceiverAbrMetrics m = tracker.snapshot(host_t + offset);
    CHECK(m.valid && m.standing_queue_us < 2000);

    // 注入 50 ms 路由排队膨胀
    for (int i = 30; i < 40; ++i) {
        tracker.on_frame_sample(host_t, host_t + offset + 62000);
        host_t += 16667;
    }
    m = tracker.snapshot(host_t + offset);
    CHECK(m.standing_queue_us >= 40000 && m.standing_queue_us <= 55000);
}

void test_abr_anti_collapse_and_congestion_response()
{
    AbrController abr;
    AbrConfig cfg{};
    cfg.enabled = true;
    cfg.min_bitrate_kbps = 1500;
    cfg.max_bitrate_kbps = 20000;
    cfg.initial_bitrate_kbps = 20000;
    abr.reset(cfg, 0);

    // 1. 静态桌面场景（App-Limited）：10 秒内实际码率只有 300 kbps，无排队无丢包 -> 目标码率绝不坍塌！
    int64_t t = 0;
    for (int i = 0; i < 100; ++i) {
        t += 100000;
        abr.on_frame_encoded(3500, t);
        AbrFeedback fb{};
        fb.has_abr_telemetry = true;
        fb.standing_queue_us = 1000;
        fb.rx_rate_kbps = 280;
        fb.loss_permille = 0;
        fb.rtt_us = 15000;
        abr.on_feedback(fb, t);
    }
    CHECK(abr.target_bitrate_kbps() == 20000);

    // 2. 拥塞发生：满载发包 + 排队膨胀到 45 ms + 实收仅 6000 kbps -> 快速降码率
    for (int i = 0; i < 10; ++i) {
        t += 100000;
        abr.on_frame_encoded(40000, t); // ~19 Mbps 发送压力
        AbrFeedback fb{};
        fb.has_abr_telemetry = true;
        fb.standing_queue_us = 45000;
        fb.rx_rate_kbps = 6000;
        fb.loss_permille = 30;
        fb.rtt_us = 60000;
        abr.on_feedback(fb, t);
    }
    CHECK(abr.target_bitrate_kbps() <= 6000 && abr.target_bitrate_kbps() >= 1500);
    uint32_t applied = 0;
    CHECK(abr.take_pending_bitrate(t, applied) && applied <= 6000);

    // 3. 中继服务端下发硬限速 5000 kbps -> 立即封顶至 5000
    t += 300000;
    {
        AbrFeedback fb{};
        fb.has_abr_telemetry = true;
        fb.relay_active = true;
        fb.standing_queue_us = 2000;
        fb.max_link_kbps = 5000;
        abr.on_feedback(fb, t);
    }
    CHECK(abr.target_bitrate_kbps() <= 5000);

    // 4. 解除中继限速（热升级回 P2P，max_link_kbps=0），网络恢复健康 -> 平滑爬升回 20000 kbps
    for (int i = 0; i < 80; ++i) {
        t += 100000;
        AbrFeedback fb{};
        fb.has_abr_telemetry = true;
        fb.standing_queue_us = 1000;
        fb.loss_permille = 0;
        fb.max_link_kbps = 0;
        abr.on_feedback(fb, t);
    }
    CHECK(abr.target_bitrate_kbps() == 20000);
}

void test_abr_resolution_ceiling_scaling()
{
    AbrController abr;
    AbrConfig cfg{};
    cfg.enabled = true;
    cfg.min_bitrate_kbps = 1500;
    cfg.max_bitrate_kbps = 20000;
    cfg.initial_bitrate_kbps = 20000;
    abr.reset(cfg, 0);

    // 1. 网络健康处于旧上限 20000 kbps 时：窗口缩小使上限降为 7000 kbps -> 目标码率随之降至 7000，
    //    随后窗口最大化使上限恢复 20000 kbps -> 目标码率直接跟随恢复到 20000（无需漫长慢启动）。
    CHECK(abr.update_max_bitrate_kbps(7000, true) == 7000);
    CHECK(abr.target_bitrate_kbps() == 7000);
    uint32_t pending = 0;
    CHECK(!abr.take_pending_bitrate(300000, pending));
    CHECK(abr.update_max_bitrate_kbps(20000, true) == 20000);
    CHECK(abr.target_bitrate_kbps() == 20000);

    // 2. 网络处于拥塞退避状态（例如实测带宽仅 ~5000 kbps）时：调整窗口尺寸更新上限不得丢失既有拥塞退避状态！
    int64_t t = 0;
    for (int i = 0; i < 10; ++i) {
        t += 100000;
        abr.on_frame_encoded(40000, t);
        AbrFeedback fb{};
        fb.has_abr_telemetry = true;
        fb.standing_queue_us = 45000;
        fb.rx_rate_kbps = 5000;
        fb.loss_permille = 35;
        fb.rtt_us = 60000;
        abr.on_feedback(fb, t);
    }
    const uint32_t congested_kbps = abr.target_bitrate_kbps();
    CHECK(congested_kbps <= 5000 && congested_kbps >= 1500);

    // 上限从 20000 改到 12000（仍高于当前拥塞码率）：必须保持 congested_kbps，不能盲目跳到 12000
    CHECK(abr.update_max_bitrate_kbps(12000, true) == congested_kbps);
    CHECK(abr.target_bitrate_kbps() == congested_kbps);

    // 上限进一步因小窗口降到 2200（低于当前码率或封顶）：目标码率被新上限安全封顶
    const uint32_t clamped = abr.update_max_bitrate_kbps(2200, true);
    CHECK(clamped <= 2200 && clamped >= 1500);
}

void test_abr_runtime_reconfigure_mode_and_bitrate()
{
    AbrController abr;
    AbrConfig cfg{};
    cfg.enabled = true;
    cfg.min_bitrate_kbps = 1500;
    cfg.max_bitrate_kbps = 20000;
    cfg.initial_bitrate_kbps = 20000;
    abr.reset(cfg, 0);

    // 切换到固定码率 35 Mbps：应立刻更新目标码率并在拥塞反馈下仍锁定 35 Mbps
    CHECK(abr.reconfigure(false, 35000, false) == 35000);
    CHECK(!abr.enabled());
    uint32_t applied = 0;
    CHECK(abr.take_pending_bitrate(200000, applied) && applied == 35000);

    AbrFeedback fb{};
    fb.has_abr_telemetry = true;
    fb.standing_queue_us = 60000;
    fb.loss_permille = 120;
    abr.on_feedback(fb, 400000);
    CHECK(abr.target_bitrate_kbps() == 35000);

    // 中继限速 12 Mbps 仍然封顶保护
    fb.relay_active = true;
    fb.max_link_kbps = 12000;
    abr.on_feedback(fb, 600000);
    CHECK(abr.target_bitrate_kbps() == 12000);

    // 切回 ABR 自适应上限 50 Mbps（解除中继后）
    fb.relay_active = false;
    fb.max_link_kbps = 0;
    fb.standing_queue_us = 0;
    fb.loss_permille = 0;
    abr.on_feedback(fb, 800000);
    CHECK(abr.reconfigure(true, 50000, false) == 50000);
    CHECK(abr.enabled());
    CHECK(abr.take_pending_bitrate(1100000, applied) && applied == 50000);
}

void test_abr_lan_burst_scroll_jitter_immunity()
{
    AbrController abr;
    AbrConfig cfg{};
    cfg.enabled = true;
    cfg.min_bitrate_kbps = 1500;
    cfg.max_bitrate_kbps = 50000;
    cfg.initial_bitrate_kbps = 50000;
    abr.reset(cfg, 0);

    // 模拟本机/局域网 50 Mbps 下间歇滚动：偶发 1..2 次 20~28 ms 调度抖动、零丢包、半满载突波，
    // ABR 绝不能把 50 Mbps 误砍到 19 Mbps。
    int64_t t = 0;
    for (int burst = 0; burst < 6; ++burst) {
        for (int i = 0; i < 2; ++i) {
            t += 100000;
            abr.on_frame_encoded(140000, t); // 约 ~24 Mbps 间歇滚屏突波（<70% 满载）
            AbrFeedback fb{};
            fb.has_abr_telemetry = true;
            fb.standing_queue_us = 26000; // 26 ms 瞬态 VM 调度抖动
            fb.rx_rate_kbps = 21000;
            fb.loss_permille = 0;
            fb.rtt_us = 1000;
            abr.on_feedback(fb, t);
        }
        t += 100000;
        AbrFeedback calm{};
        calm.has_abr_telemetry = true;
        calm.standing_queue_us = 2000;
        calm.rx_rate_kbps = 18000;
        calm.loss_permille = 0;
        calm.rtt_us = 1000;
        abr.on_feedback(calm, t);
    }
    CHECK(abr.target_bitrate_kbps() == 50000);
}

#if defined(_WIN32)
void test_real_hw_encoders_zero_idr_dynamic_bitrate()
{
    using namespace pf::win;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return;
    }

    std::set<uint32_t> tested_vendors;
    UINT tested_encoders = 0;

    for (UINT idx = 0;; ++idx) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(idx, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }
        if (desc.VendorId != 0x1002 && desc.VendorId != 0x10de && desc.VendorId != 0x8086) {
            continue;
        }
        if (!tested_vendors.insert(desc.VendorId).second) {
            continue;
        }

        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        if (FAILED(create_device(adapter.Get(), dev, ctx))) {
            continue;
        }

        constexpr uint32_t kW = 1280;
        constexpr uint32_t kH = 720;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kW;
        td.Height = kH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        ComPtr<ID3D11Texture2D> bgra;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &bgra))) {
            continue;
        }
        std::vector<uint8_t> pixels(kW * kH * 4);

        for (pf_codec codec : {PF_CODEC_HEVC, PF_CODEC_H264}) {
            EncoderConfig ecfg{};
            ecfg.codec = codec;
            ecfg.width = kW;
            ecfg.height = kH;
            ecfg.fps_num = 60;
            ecfg.fps_den = 1;
            ecfg.bitrate_kbps = 16000;
            ecfg.reference_window = 7;

            bool unsup = false;
            std::string err;
            auto enc = create_hw_encoder(dev, ecfg, unsup, err);
            if (!enc) {
                continue;
            }
            auto conv = VideoConverter::create(dev, kW, kH, 60, 1, err, enc->input_format());
            auto dec = create_hw_decoder(dev, codec, false, enc->reference_window(), unsup, err);
            if (!conv || !dec) {
                continue;
            }

            const uint32_t steps[] = {16000, 8000, 2000, 12000, 20000};
            uint32_t unexpected_idrs = 0;
            size_t bytes_at_2m = 0;
            size_t bytes_at_20m = 0;

            for (uint32_t f = 0; f < 40; ++f) {
                if (f > 0 && f % 8 == 0) {
                    const uint32_t next_kbps = steps[f / 8];
                    CHECK(enc->set_bitrate_kbps(next_kbps));
                }
                // 生成动态纹理让 VBR 真正响应目标码率变化
                for (uint32_t y = 0; y < kH; y += 2) {
                    uint8_t *row = pixels.data() + static_cast<size_t>(y) * kW * 4;
                    for (uint32_t x = 0; x < kW; ++x) {
                        const uint8_t v = static_cast<uint8_t>(((x * 7 + y * 5 + f * 31) ^ (x >> 2)) & 0xFFu);
                        row[x * 4 + 0] = v;
                        row[x * 4 + 1] = static_cast<uint8_t>(v ^ 0x55u);
                        row[x * 4 + 2] = static_cast<uint8_t>((v + f * 17) & 0xFFu);
                        row[x * 4 + 3] = 255;
                    }
                    std::memcpy(pixels.data() + static_cast<size_t>(y + 1) * kW * 4, row, kW * 4);
                }
                ctx->UpdateSubresource(bgra.Get(), 0, nullptr, pixels.data(), kW * 4, 0);

                ID3D11Texture2D *in_tex = nullptr;
                CHECK(enc->begin_frame(in_tex, err));
                CHECK(conv->convert(bgra.Get(), in_tex, err));
                FrameRequest req{};
                req.id = f;
                req.keyframe = (f == 0);
                EncodedFrame ef{};
                CHECK(enc->end_frame(req, ef, err));
                CHECK(!ef.data.empty());
                if (f > 0 && ef.keyframe) {
                    ++unexpected_idrs;
                }
                if (f >= 18 && f < 24) {
                    bytes_at_2m += ef.data.size();
                }
                if (f >= 34 && f < 40) {
                    bytes_at_20m += ef.data.size();
                }
                DecodedFrame df{};
                bool got_frame = false;
                CHECK(dec->decode(ef.data.data(), ef.data.size(), static_cast<int64_t>(f), df, got_frame, err));
                CHECK(got_frame);
            }
            std::printf("  [ABR HW] %s (%s): 40 frames across 5 bitrate steps -> unexpected_idrs=%u, "
                        "avg_2Mbps=%.1f KB, avg_20Mbps=%.1f KB\n",
                        enc->name(), codec == PF_CODEC_HEVC ? "HEVC" : "H.264", unexpected_idrs,
                        static_cast<double>(bytes_at_2m) / (6.0 * 1024.0),
                        static_cast<double>(bytes_at_20m) / (6.0 * 1024.0));
            CHECK(unexpected_idrs == 0);
            CHECK(bytes_at_20m > bytes_at_2m);

            // 验证零拷贝静态锐化补帧（repeat_last_frame）不会触发意外 IDR 且可正常解码。
            FrameRequest ref_req{};
            ref_req.id = 40;
            ref_req.keyframe = false;
            EncodedFrame ref_ef{};
            if (enc->repeat_last_frame(ref_req, ref_ef, err)) {
                CHECK(!ref_ef.data.empty());
                CHECK(!ref_ef.keyframe);
                DecodedFrame ref_df{};
                bool ref_got = false;
                CHECK(dec->decode(ref_ef.data.data(), ref_ef.data.size(), 40, ref_df, ref_got, err));
                CHECK(ref_got);
            }
            ++tested_encoders;
        }
    }
    CHECK(tested_encoders > 0);
}
#endif

} // namespace

int main()
{
    test_client_report_ext_roundtrip();
    test_arrival_delay_tracker_clock_offset_immunity();
    test_abr_anti_collapse_and_congestion_response();
    test_abr_resolution_ceiling_scaling();
    test_abr_runtime_reconfigure_mode_and_bitrate();
    test_abr_lan_burst_scroll_jitter_immunity();
#if defined(_WIN32)
    test_real_hw_encoders_zero_idr_dynamic_bitrate();
#endif
    if (g_failures != 0) {
        std::printf("abr_controller_test FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("abr_controller_test passed\n");
    return 0;
}
