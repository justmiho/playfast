// 参考帧失效的端到端编解码一致性测试。
//
// 靠网络模拟只能数"收到了多少帧"，看不出画面花没花：编码器要是悄悄参考了一张对面没收到的帧，
// 解码器不会报错，只会无声地花屏。这个测试把产品里的三个部件直接串起来验证：
//   1. 编码器（create_hw_encoder：Intel VPL / NVIDIA NVENC / AMD AMF，默认参考帧窗口）
//   2. 重组器（net::FrameAssembler，按包里的参考距离决定哪些帧解得了）
//   3. 两个独立的硬解（create_hw_decoder：AMD AMF / D3D11VA）：A 每帧必收，B 模拟丢帧并用恢复帧接续
//
// 验证两件事：
//   - 画面一致性：B 解出来的每一帧（亮度 Y 和色度 UV）都和 A 的同一帧逐字节一模一样，且解码器不报错。
//   - 编码器契约：独立维护一份参考帧账本，逐帧核对关键帧 / 恢复帧的距离、边界（恰好 W 与 W + 1）、
//     以及"作废的帧永久不再被参考"的不变量。
//
// 没有可用的硬件编解码器、或者这台机器不支持参考帧失效时返回 77（ctest 记为跳过）。

#include "playfast/core.h"

#include "encoder.h"
#include "net/media_packet.h"
#include "win/d3d11_util.h"
#include "win/hw_decoder.h"
#include "win/hw_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using pf::win::ComPtr;

namespace {

struct Options {
    std::string codec = "both"; // hevc | h264 | both
    int adapter_index = -1;     // -1 = 默认显示输出适配器
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t window = 0; // 0 = 用 EncoderConfig 默认值
    uint32_t seed = 1;
    uint32_t random_frames = 240;
    bool verbose = false;
};

bool parse_size(const char *text, uint32_t &width, uint32_t &height)
{
    char *end = nullptr;
    const long w = std::strtol(text, &end, 10);
    if (end == text || *end != 'x') {
        return false;
    }
    const char *rest = end + 1;
    const long h = std::strtol(rest, &end, 10);
    if (end == rest || *end != '\0' || w < 64 || h < 64 || w > 4096 || h > 4096 || (w & 1) != 0 || (h & 1) != 0) {
        return false;
    }
    width = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
    return true;
}

bool parse_options(int argc, char *argv[], Options &options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--verbose") {
            options.verbose = true;
            continue;
        }
        if (arg == "--help" || arg == "-h") {
            std::printf("reference_invalidation_test [--codec hevc|h264|both] [--adapter N] [--size WxH] [--window N]\n"
                        "                            [--seed N] [--random-frames N] [--verbose]\n");
            return false;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "missing value for %s\n", argv[i]);
            return false;
        }
        const std::string_view value = argv[++i];
        if (arg == "--codec") {
            if (value != "hevc" && value != "h264" && value != "both") {
                std::fprintf(stderr, "bad --codec: %s\n", argv[i]);
                return false;
            }
            options.codec = std::string(value);
        } else if (arg == "--adapter") {
            options.adapter_index = std::atoi(argv[i]);
            if (options.adapter_index < 0) {
                std::fprintf(stderr, "bad --adapter: %s\n", argv[i]);
                return false;
            }
        } else if (arg == "--size") {
            if (!parse_size(argv[i], options.width, options.height)) {
                std::fprintf(stderr, "bad --size: %s\n", argv[i]);
                return false;
            }
        } else if (arg == "--window") {
            options.window = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10));
        } else if (arg == "--seed") {
            options.seed = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10));
        } else if (arg == "--random-frames") {
            options.random_frames = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10));
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i - 1]);
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- 日志捕获

std::mutex g_log_mutex;
std::vector<std::string> g_errors;
std::vector<std::string> g_warnings;
bool g_verbose_log = false;

void on_core_log(pf_log_level level, const char *message, void *)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (level >= PF_LOG_ERROR) {
        g_errors.emplace_back(message);
    } else if (level >= PF_LOG_WARNING) {
        g_warnings.emplace_back(message);
    }
    if (g_verbose_log || level >= PF_LOG_ERROR) {
        std::fprintf(stderr, "[core %d] %s\n", static_cast<int>(level), message);
    }
}

void clear_captured_logs()
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_errors.clear();
    g_warnings.clear();
}

// ---------------------------------------------------------------- 合成 NV12 画面

// 预计算一块周期 256 的 16x16 渐变色块纹理，每帧平移整块纹理并叠加三个移动的彩色方块。
// 亮度和色度都随帧显著变化：无论是 Y 还是 UV 参考错了帧，A/B 之间都会立刻出现明显差异。
class FrameGenerator {
public:
    FrameGenerator(uint32_t width, uint32_t height) : width_(width), height_(height)
    {
        const size_t stride = kPeriod + width_;
        y_tile_.resize(static_cast<size_t>(kPeriod) * stride);
        uv_tile_.resize(static_cast<size_t>(kPeriod / 2) * stride);
        for (uint32_t y = 0; y < kPeriod; ++y) {
            uint8_t *row = y_tile_.data() + static_cast<size_t>(y) * stride;
            for (uint32_t x = 0; x < stride; ++x) {
                row[x] = texture_at(x & (kPeriod - 1), y);
            }
        }
        for (uint32_t y = 0; y < kPeriod / 2; ++y) {
            uint8_t *row = uv_tile_.data() + static_cast<size_t>(y) * stride;
            for (uint32_t x = 0; x < stride / 2; ++x) {
                const uint8_t t = texture_at((2 * x) & (kPeriod - 1), 2 * y);
                row[2 * x] = static_cast<uint8_t>(96 + (t >> 2));
                row[2 * x + 1] = static_cast<uint8_t>(160 - (t >> 2));
            }
        }
        luma_.resize(static_cast<size_t>(width_) * height_);
        chroma_.resize(static_cast<size_t>(width_) * (height_ / 2));
    }

    void draw(uint32_t n)
    {
        const size_t stride = kPeriod + width_;
        // 4*n 和 2*n 都是偶数，NV12 的 UV 子采样偏移正好对齐。
        const uint32_t ox = (4 * n) & (kPeriod - 1);
        const uint32_t oy = (2 * n) & (kPeriod - 1);
        for (uint32_t y = 0; y < height_; ++y) {
            const uint32_t sy = (y + oy) & (kPeriod - 1);
            std::memcpy(luma_.data() + static_cast<size_t>(y) * width_,
                        y_tile_.data() + static_cast<size_t>(sy) * stride + ox, width_);
        }
        for (uint32_t y = 0; y < height_ / 2; ++y) {
            const uint32_t sy = (y + oy / 2) & (kPeriod / 2 - 1);
            std::memcpy(chroma_.data() + static_cast<size_t>(y) * width_,
                        uv_tile_.data() + static_cast<size_t>(sy) * stride + ox, width_);
        }

        const auto box = [&](uint32_t left, uint32_t top, uint32_t size, uint8_t yv, uint8_t uv_u, uint8_t uv_v) {
            left &= ~1u;
            top &= ~1u;
            size &= ~1u;
            const uint32_t x0 = std::min(left, width_);
            const uint32_t x1 = std::min(left + size, width_);
            const uint32_t y0 = std::min(top, height_);
            const uint32_t y1 = std::min(top + size, height_);
            for (uint32_t y = y0; y < y1; ++y) {
                std::memset(luma_.data() + static_cast<size_t>(y) * width_ + x0, yv, x1 - x0);
            }
            for (uint32_t y = y0 / 2; y < y1 / 2; ++y) {
                uint8_t *row = chroma_.data() + static_cast<size_t>(y) * width_;
                for (uint32_t x = x0; x + 1 < x1; x += 2) {
                    row[x] = uv_u;
                    row[x + 1] = uv_v;
                }
            }
        };

        const uint32_t span_x1 = width_ > 200 ? width_ - 200 : 16;
        const uint32_t span_x2 = width_ > 400 ? width_ - 400 : 16;
        const uint32_t span_y = height_ > 150 ? height_ - 150 : 16;
        box((n * 24) % span_x1, height_ / 7, 140, 235, 64, 212);
        box(width_ - 220 - (n * 18) % span_x2, height_ / 2, 160, 20, 208, 60);
        box(width_ / 2 - 60, (n * 14) % span_y, 120, 200, 192, 196);
    }

    const std::vector<uint8_t> &luma() const { return luma_; }
    const std::vector<uint8_t> &chroma() const { return chroma_; }

private:
    static constexpr uint32_t kPeriod = 256;

    static uint8_t texture_at(uint32_t x, uint32_t y)
    {
        uint32_t h = (x >> 4) * 0x9e3779b1u ^ (y >> 4) * 0x85ebca77u;
        h ^= h >> 15;
        h *= 0x2c1b3c6du;
        h ^= h >> 12;
        return static_cast<uint8_t>(40 + (h & 0x7f) + (x & 15) + (y & 15));
    }

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    std::vector<uint8_t> y_tile_;
    std::vector<uint8_t> uv_tile_;
    std::vector<uint8_t> luma_;
    std::vector<uint8_t> chroma_;
};

double psnr(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    if (a.size() != b.size() || a.empty()) {
        return 0.0;
    }
    uint64_t sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        const int d = static_cast<int>(a[i]) - static_cast<int>(b[i]);
        sum += static_cast<uint64_t>(d * d);
    }
    if (sum == 0) {
        return 999.0;
    }
    const double mse = static_cast<double>(sum) / static_cast<double>(a.size());
    return 10.0 * std::log10(255.0 * 255.0 / mse);
}

int max_abs_diff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    int worst = 0;
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        worst = std::max(worst, std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
    }
    return worst;
}

// ---------------------------------------------------------------- GPU 上传与回读

class Nv12Uploader {
public:
    bool upload(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *target, uint32_t width,
                uint32_t height, const std::vector<uint8_t> &luma, const std::vector<uint8_t> &chroma,
                std::string &error)
    {
        D3D11_TEXTURE2D_DESC desc{};
        target->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_NV12) {
            error = "encoder input texture is not NV12";
            return false;
        }
        if (!staging_ || desc.Width != staging_width_ || desc.Height != staging_height_) {
            D3D11_TEXTURE2D_DESC stage = desc;
            stage.ArraySize = 1;
            stage.BindFlags = 0;
            stage.MiscFlags = 0;
            stage.Usage = D3D11_USAGE_STAGING;
            stage.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            staging_.Reset();
            const HRESULT hr = device->CreateTexture2D(&stage, nullptr, &staging_);
            if (FAILED(hr)) {
                error = "CreateTexture2D(upload staging): " + pf::win::hresult_string(hr);
                return false;
            }
            staging_width_ = desc.Width;
            staging_height_ = desc.Height;
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(staging_.Get(), 0, D3D11_MAP_WRITE, 0, &mapped);
        if (FAILED(hr)) {
            error = "Map(upload staging): " + pf::win::hresult_string(hr);
            return false;
        }
        auto *base = static_cast<uint8_t *>(mapped.pData);
        for (uint32_t y = 0; y < staging_height_; ++y) {
            uint8_t *dst = base + static_cast<size_t>(y) * mapped.RowPitch;
            if (y < height) {
                std::memcpy(dst, luma.data() + static_cast<size_t>(y) * width, width);
                if (staging_width_ > width) {
                    std::memset(dst + width, 0, staging_width_ - width);
                }
            } else {
                std::memset(dst, 0, staging_width_);
            }
        }
        uint8_t *uv_base = base + static_cast<size_t>(staging_height_) * mapped.RowPitch;
        for (uint32_t y = 0; y < staging_height_ / 2; ++y) {
            uint8_t *dst = uv_base + static_cast<size_t>(y) * mapped.RowPitch;
            if (y < height / 2) {
                std::memcpy(dst, chroma.data() + static_cast<size_t>(y) * width, width);
                if (staging_width_ > width) {
                    std::memset(dst + width, 128, staging_width_ - width);
                }
            } else {
                std::memset(dst, 128, staging_width_);
            }
        }
        context->Unmap(staging_.Get(), 0);
        context->CopySubresourceRegion(target, 0, 0, 0, 0, staging_.Get(), 0, nullptr);
        return true;
    }

private:
    ComPtr<ID3D11Texture2D> staging_;
    uint32_t staging_width_ = 0;
    uint32_t staging_height_ = 0;
};

struct DecoderProbe {
    std::unique_ptr<pf::VideoDecoder> impl;
    ComPtr<ID3D11Texture2D> staging;
    uint32_t staging_width = 0;
    uint32_t staging_height = 0;
    std::vector<uint8_t> luma;
    std::vector<uint8_t> chroma;

    bool decode_and_read(ID3D11Device *device, ID3D11DeviceContext *context, const uint8_t *data, size_t size,
                         int64_t tag, uint32_t width, uint32_t height, std::string &error)
    {
        pf::DecodedFrame frame{};
        bool got = false;
        if (!impl->decode(data, size, tag, frame, got, error)) {
            return false;
        }
        if (!got) {
            error = "decoder produced no output for frame " + std::to_string(tag);
            return false;
        }
        if (frame.tag != tag) {
            error = "decoder returned tag " + std::to_string(frame.tag) + ", expected " + std::to_string(tag);
            return false;
        }

        auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_NV12) {
            error = "decoded texture is not NV12";
            return false;
        }
        if (!staging || desc.Width != staging_width || desc.Height != staging_height) {
            D3D11_TEXTURE2D_DESC stage = desc;
            stage.ArraySize = 1;
            stage.BindFlags = 0;
            stage.MiscFlags = 0;
            stage.Usage = D3D11_USAGE_STAGING;
            stage.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            staging.Reset();
            const HRESULT hr = device->CreateTexture2D(&stage, nullptr, &staging);
            if (FAILED(hr)) {
                error = "CreateTexture2D(readback staging): " + pf::win::hresult_string(hr);
                return false;
            }
            staging_width = desc.Width;
            staging_height = desc.Height;
        }

        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, frame.array_index, nullptr);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr)) {
            error = "Map(readback staging): " + pf::win::hresult_string(hr);
            return false;
        }
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        luma.resize(static_cast<size_t>(width) * height);
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(luma.data() + static_cast<size_t>(y) * width, base + static_cast<size_t>(y) * mapped.RowPitch,
                        width);
        }
        const uint8_t *uv_base = base + static_cast<size_t>(staging_height) * mapped.RowPitch;
        chroma.resize(static_cast<size_t>(width) * (height / 2));
        for (uint32_t y = 0; y < height / 2; ++y) {
            std::memcpy(chroma.data() + static_cast<size_t>(y) * width,
                        uv_base + static_cast<size_t>(y) * mapped.RowPitch, width);
        }
        context->Unmap(staging.Get(), 0);
        return true;
    }
};

// ---------------------------------------------------------------- 编码器契约裁判

// 独立模拟 encoder.h 约定的参考帧窗口和作废语义，用来逐帧核对产品编码器有没有违约。
class ContractOracle {
public:
    explicit ContractOracle(uint32_t window) : window_(window) {}

    struct Expectation {
        bool expect_keyframe = false;
        uint32_t expected_base = 0; // !expect_keyframe 时有效
        bool recover_out_of_window = false;
    };

    Expectation preview(const pf::FrameRequest &req) const
    {
        Expectation exp;
        if (req.keyframe || slots_.empty()) {
            exp.expect_keyframe = true;
            return exp;
        }
        if (req.recover) {
            const size_t keep = find_anchor(req.last_good);
            if (keep == slots_.size()) {
                exp.expect_keyframe = true;
                exp.recover_out_of_window = true;
                return exp;
            }
            exp.expected_base = slots_[keep].id;
            return exp;
        }
        for (size_t i = slots_.size(); i-- > 0;) {
            if (slots_[i].valid) {
                exp.expected_base = slots_[i].id;
                return exp;
            }
        }
        exp.expect_keyframe = true;
        return exp;
    }

    bool verify_and_commit(const pf::FrameRequest &req, const pf::EncodedFrame &out, std::string &error)
    {
        const Expectation exp = preview(req);

        if (exp.expect_keyframe) {
            if (!out.keyframe) {
                error = "frame " + std::to_string(req.id) + ": expected keyframe (keyframe="
                    + std::to_string(req.keyframe) + " recover=" + std::to_string(req.recover)
                    + " last_good=" + std::to_string(req.last_good) + "), got P-frame referencing "
                    + std::to_string(out.base);
                return false;
            }
            if (out.base != req.id) {
                error = "frame " + std::to_string(req.id) + ": keyframe base is " + std::to_string(out.base)
                    + ", expected its own id";
                return false;
            }
            slots_.clear();
            invalidated_since_idr_.clear();
            slots_.push_back({req.id, true});
            return true;
        }

        // 应该是非关键帧，并且 base 恰好是预期的锚点。
        if (out.keyframe) {
            error = "frame " + std::to_string(req.id) + ": expected P-frame referencing "
                + std::to_string(exp.expected_base) + ", got unexpected keyframe";
            return false;
        }
        const uint32_t dist = req.id - out.base;
        if (dist < 1 || dist > window_) {
            error = "frame " + std::to_string(req.id) + ": ref distance " + std::to_string(dist) + " outside [1, "
                + std::to_string(window_) + "]";
            return false;
        }
        if (out.base != exp.expected_base) {
            error = "frame " + std::to_string(req.id) + ": referenced " + std::to_string(out.base) + ", expected "
                + std::to_string(exp.expected_base);
            return false;
        }
        if (std::find(invalidated_since_idr_.begin(), invalidated_since_idr_.end(), out.base)
            != invalidated_since_idr_.end()) {
            error = "frame " + std::to_string(req.id) + ": referenced permanently invalidated frame "
                + std::to_string(out.base);
            return false;
        }

        // 如果这次执行了 recover，把 (expected_base, req.id) 里的帧永久作废。
        if (req.recover) {
            const size_t keep = find_anchor(req.last_good);
            for (size_t i = keep + 1; i < slots_.size(); ++i) {
                if (slots_[i].valid) {
                    slots_[i].valid = false;
                    invalidated_since_idr_.push_back(slots_[i].id);
                }
            }
        }

        slots_.push_back({req.id, true});
        if (slots_.size() > window_) {
            slots_.erase(slots_.begin());
        }
        return true;
    }

private:
    struct Slot {
        uint32_t id = 0;
        bool valid = true;
    };

    size_t find_anchor(uint32_t last_good) const
    {
        for (size_t i = slots_.size(); i-- > 0;) {
            if (slots_[i].valid && static_cast<int32_t>(last_good - slots_[i].id) >= 0) {
                return i;
            }
        }
        return slots_.size();
    }

    uint32_t window_ = 1;
    std::vector<Slot> slots_;
    std::vector<uint32_t> invalidated_since_idr_;
};

// ---------------------------------------------------------------- 单编解码器测试执行器

struct Stats {
    uint32_t encoded = 0;
    uint32_t dropped = 0;
    uint32_t b_decoded = 0;
    uint32_t recovery_frames = 0;
    uint32_t idr_total = 0;
    uint32_t idr_from_out_of_window = 0;
    uint32_t idr_from_keyframe_req = 0;
    double worst_a_psnr = 999.0;
};

struct StepResult {
    uint32_t id = 0;
    bool keyframe = false;
    uint32_t base = 0;
    bool b_delivered = false;
};

class Harness {
public:
    Harness(ID3D11Device *device, ID3D11DeviceContext *context, std::unique_ptr<pf::VideoEncoder> encoder,
            DecoderProbe decoder_a, DecoderProbe decoder_b, uint32_t width, uint32_t height, bool verbose)
        : device_(device)
        , context_(context)
        , encoder_(std::move(encoder))
        , decoder_a_(std::move(decoder_a))
        , decoder_b_(std::move(decoder_b))
        , generator_(width, height)
        , oracle_(encoder_->reference_window())
        , width_(width)
        , height_(height)
        , verbose_(verbose)
    {
        assembler_.set_max_wait_us(0);
    }

    uint32_t window() const { return encoder_->reference_window(); }
    uint32_t next_id() const { return next_id_; }
    pf::net::FrameAssembler &assembler() { return assembler_; }
    const Stats &stats() const { return stats_; }

    bool step(bool keyframe, bool recover, uint32_t last_good, bool drop_for_b, StepResult &result,
              const char *tag, std::string &error)
    {
        result = {};
        const uint32_t id = next_id_++;
        result.id = id;

        generator_.draw(id);
        ID3D11Texture2D *target = nullptr;
        if (!encoder_->begin_frame(target, error)) {
            error = "frame " + std::to_string(id) + " begin_frame: " + error;
            return false;
        }
        if (!uploader_.upload(device_, context_, target, width_, height_, generator_.luma(), generator_.chroma(),
                              error)) {
            error = "frame " + std::to_string(id) + " upload: " + error;
            return false;
        }

        pf::FrameRequest req;
        req.id = id;
        req.keyframe = keyframe;
        req.recover = recover;
        req.last_good = last_good;

        const ContractOracle::Expectation exp = oracle_.preview(req);

        pf::EncodedFrame encoded;
        if (!encoder_->end_frame(req, encoded, error)) {
            error = "frame " + std::to_string(id) + " end_frame: " + error;
            return false;
        }
        if (encoded.data.empty()) {
            error = "frame " + std::to_string(id) + ": encoder returned empty bitstream";
            return false;
        }
        if (!encoder_->can_recover()) {
            error = "frame " + std::to_string(id) + ": encoder disabled reference invalidation mid-stream";
            return false;
        }
        if (!oracle_.verify_and_commit(req, encoded, error)) {
            return false;
        }

        ++stats_.encoded;
        if (encoded.keyframe) {
            ++stats_.idr_total;
            if (exp.recover_out_of_window) {
                ++stats_.idr_from_out_of_window;
            } else if (keyframe) {
                ++stats_.idr_from_keyframe_req;
            }
        } else if (id - encoded.base > 1) {
            ++stats_.recovery_frames;
        }

        result.keyframe = encoded.keyframe;
        result.base = encoded.base;

        // 解码器 A：每帧必收，并检查编码质量下限。
        if (!decoder_a_.decode_and_read(device_, context_, encoded.data.data(), encoded.data.size(), id, width_,
                                        height_, error)) {
            error = "frame " + std::to_string(id) + " decoder A: " + error;
            return false;
        }
        const double a_psnr = psnr(decoder_a_.luma, generator_.luma());
        stats_.worst_a_psnr = std::min(stats_.worst_a_psnr, a_psnr);
        if (a_psnr < 22.0) {
            error = "frame " + std::to_string(id) + ": decoder A PSNR vs source too low (" + std::to_string(a_psnr)
                + " dB)";
            return false;
        }

        // 解码器 B：经过真实的 FrameAssembler。
        const uint16_t dist = encoded.keyframe ? 0 : static_cast<uint16_t>(id - encoded.base);
        const int64_t now_us = static_cast<int64_t>(id) * 16667;
        if (drop_for_b) {
            ++stats_.dropped;
        } else {
            const bool ok = pf::net::packetize_video(
                id, dist, encoded.data.data(), encoded.data.size(),
                [&](uint8_t *datagram, size_t size) { assembler_.add(datagram, size, now_us); });
            if (!ok) {
                error = "frame " + std::to_string(id) + ": packetize_video failed";
                return false;
            }
            pf::net::AssembledFrame delivered;
            while (assembler_.poll(now_us, delivered)) {
                if (delivered.index != id) {
                    error = "frame " + std::to_string(id) + ": assembler delivered unexpected index "
                        + std::to_string(delivered.index);
                    return false;
                }
                if (delivered.data != encoded.data) {
                    error = "frame " + std::to_string(id) + ": reassembled bytes differ from encoded bitstream";
                    return false;
                }
                if (!decoder_b_.decode_and_read(device_, context_, delivered.data.data(), delivered.data.size(),
                                                delivered.index, width_, height_, error)) {
                    error = "frame " + std::to_string(id) + " decoder B: " + error;
                    return false;
                }
                if (decoder_b_.luma != decoder_a_.luma || decoder_b_.chroma != decoder_a_.chroma) {
                    const double y_psnr = psnr(decoder_b_.luma, decoder_a_.luma);
                    const double uv_psnr = psnr(decoder_b_.chroma, decoder_a_.chroma);
                    const int y_max = max_abs_diff(decoder_b_.luma, decoder_a_.luma);
                    const int uv_max = max_abs_diff(decoder_b_.chroma, decoder_a_.chroma);
                    error = "frame " + std::to_string(id) + " (" + (tag ? tag : "")
                        + "): decoder B differs from decoder A! dist=" + std::to_string(dist)
                        + " base=" + std::to_string(encoded.base) + " key=" + std::to_string(encoded.keyframe)
                        + " Y_PSNR=" + std::to_string(y_psnr) + " (max_diff=" + std::to_string(y_max) + ")"
                        + " UV_PSNR=" + std::to_string(uv_psnr) + " (max_diff=" + std::to_string(uv_max) + ")";
                    return false;
                }
                result.b_delivered = true;
                ++stats_.b_decoded;
            }
        }

        // 检查 core 日志中不能有 error。
        {
            std::lock_guard<std::mutex> lock(g_log_mutex);
            if (!g_errors.empty()) {
                error = "frame " + std::to_string(id) + ": core logged error: " + g_errors.front();
                return false;
            }
        }

        if (verbose_) {
            std::printf("  #%03u %-12s %s base=%u dist=%u %s%s (A %.1f dB, B %s)\n", id, tag ? tag : "",
                        encoded.keyframe ? "IDR" : "P  ", encoded.base, dist,
                        keyframe ? "[req:IDR] " : (recover ? ("[req:rec@" + std::to_string(last_good) + "] ").c_str() : ""),
                        drop_for_b ? "DROP" : "sent", a_psnr,
                        result.b_delivered ? "MATCH" : (drop_for_b ? "lost" : "skipped"));
        }
        return true;
    }

    bool clean_run(uint32_t count, const char *tag, std::string &error)
    {
        for (uint32_t i = 0; i < count; ++i) {
            StepResult res;
            if (!step(false, false, 0, false, res, tag, error)) {
                return false;
            }
            if (!res.b_delivered) {
                error = std::string(tag) + ": clean frame " + std::to_string(res.id) + " was not delivered to B";
                return false;
            }
            if (assembler_.needs_refresh()) {
                error = std::string(tag) + ": needs_refresh still true after clean frame " + std::to_string(res.id);
                return false;
            }
        }
        return true;
    }

    const char *encoder_name() const { return encoder_->name(); }
    const char *decoder_name() const { return decoder_a_.impl ? decoder_a_.impl->name() : ""; }

private:
    ID3D11Device *device_ = nullptr;
    ID3D11DeviceContext *context_ = nullptr;
    std::unique_ptr<pf::VideoEncoder> encoder_;
    DecoderProbe decoder_a_;
    DecoderProbe decoder_b_;
    FrameGenerator generator_;
    Nv12Uploader uploader_;
    ContractOracle oracle_;
    pf::net::FrameAssembler assembler_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t next_id_ = 0;
    bool verbose_ = false;
    Stats stats_;
};

// 返回码：0 = 通过，77 = 硬件/能力不支持（跳过），1 = 失败。
int run_codec(ID3D11Device *device, ID3D11DeviceContext *context, pf_codec codec, const Options &options)
{
    const char *codec_name = codec == PF_CODEC_HEVC ? "HEVC" : "H.264";
    clear_captured_logs();

    pf::EncoderConfig config;
    config.codec = codec;
    config.width = options.width;
    config.height = options.height;
    config.fps_num = 60;
    config.fps_den = 1;
    config.bitrate_kbps = options.width >= 1920 ? 20000 : 12000;
    if (options.window > 0) {
        config.reference_window = options.window;
    }

    bool unsupported = false;
    std::string error;
    auto encoder = pf::win::create_hw_encoder(device, config, unsupported, error);
    if (!encoder) {
        std::printf("[%s] encoder unavailable: %s\n", codec_name, error.c_str());
        return unsupported ? 77 : 1;
    }
    if (!encoder->can_recover()) {
        std::printf("[%s] encoder does not support reference invalidation (window=%u); skipping\n", codec_name,
                    encoder->reference_window());
        return 77;
    }
    const uint32_t W = encoder->reference_window();
    if (W < 6) {
        std::printf("[%s] reference window %u is too small for boundary scenarios (need >= 6); skipping\n",
                    codec_name, W);
        return 77;
    }

    DecoderProbe a;
    DecoderProbe b;
    a.impl = pf::win::create_hw_decoder(device, codec, false, W, unsupported, error);
    if (!a.impl) {
        std::printf("[%s] decoder A unavailable: %s\n", codec_name, error.c_str());
        return unsupported ? 77 : 1;
    }
    b.impl = pf::win::create_hw_decoder(device, codec, false, W, unsupported, error);
    if (!b.impl) {
        std::printf("[%s] decoder B unavailable: %s\n", codec_name, error.c_str());
        return unsupported ? 77 : 1;
    }

    const int64_t started_us = pf::win::now_us();
    Harness h(device, context, std::move(encoder), std::move(a), std::move(b), options.width, options.height,
              options.verbose);

    const auto fail = [&](const std::string &why) {
        std::fprintf(stderr, "[%s] FAILED: %s\n", codec_name, why.c_str());
        return 1;
    };

    const auto check_last_good = [&](uint32_t expected, const char *where) -> bool {
        uint32_t lg = 0;
        if (!h.assembler().last_good(lg) || lg != expected) {
            error = std::string(where) + ": last_good is " + std::to_string(lg) + ", expected "
                + std::to_string(expected);
            return false;
        }
        return true;
    };

    // 预热：送满一个参考窗口 + 4 帧，确认基础通路正常。
    if (!h.clean_run(W + 4, "warmup", error)) {
        return fail(error);
    }

    StepResult res;
    const uint32_t settle = W + 2;

    // ---- E1：丢 1 帧，延迟 2 帧后发恢复请求（距离 = 4） ----
    {
        const uint32_t g = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E1:drop", error)) {
            return fail(error);
        }
        for (int i = 0; i < 2; ++i) {
            if (!h.step(false, false, 0, false, res, "E1:gap", error)) {
                return fail(error);
            }
            if (res.b_delivered) {
                return fail("E1: frame depending on lost frame was delivered");
            }
        }
        if (!h.assembler().needs_refresh() || !check_last_good(g, "E1")) {
            return fail(error.empty() ? "E1: expected needs_refresh" : error);
        }
        if (!h.step(false, true, g, false, res, "E1:recover", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g || !res.b_delivered || h.assembler().needs_refresh()) {
            return fail("E1: recovery frame did not cleanly reconnect B");
        }
        if (!h.clean_run(settle, "E1:settle", error)) {
            return fail(error);
        }
    }

    // ---- E2：边界距离正好等于 W（必须是恢复帧，不能是 IDR） ----
    {
        const uint32_t g = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E2:drop", error)) {
            return fail(error);
        }
        // 再送 W - 2 帧：窗口里刚编完的是 [g, g+1, ..., g+W-1]，下一帧 g+W 距 g 正好 W。
        for (uint32_t i = 0; i < W - 2; ++i) {
            if (!h.step(false, false, 0, false, res, "E2:gap", error)) {
                return fail(error);
            }
            if (res.b_delivered) {
                return fail("E2: frame depending on lost frame was delivered");
            }
        }
        if (!h.assembler().needs_refresh() || !check_last_good(g, "E2")) {
            return fail(error.empty() ? "E2: expected needs_refresh" : error);
        }
        if (!h.step(false, true, g, false, res, "E2:recover@W", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g || res.id - res.base != W || !res.b_delivered) {
            return fail("E2: distance == W did not produce a valid recovery frame");
        }
        if (!h.clean_run(settle, "E2:settle", error)) {
            return fail(error);
        }
    }

    // ---- E3：越界距离正好等于 W + 1（必须退回 IDR） ----
    {
        const uint32_t g = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E3:drop", error)) {
            return fail(error);
        }
        // 再送 W - 1 帧：g 刚刚滑出窗口（窗口里是 g+1..g+W），下一帧 g+W+1 距 g 为 W+1。
        for (uint32_t i = 0; i < W - 1; ++i) {
            if (!h.step(false, false, 0, false, res, "E3:gap", error)) {
                return fail(error);
            }
            if (res.b_delivered) {
                return fail("E3: frame depending on lost frame was delivered");
            }
        }
        if (!h.assembler().needs_refresh() || !check_last_good(g, "E3")) {
            return fail(error.empty() ? "E3: expected needs_refresh" : error);
        }
        if (!h.step(false, true, g, false, res, "E3:idr@W+1", error)) {
            return fail(error);
        }
        if (!res.keyframe || !res.b_delivered || h.assembler().needs_refresh()) {
            return fail("E3: distance == W + 1 did not fall back to IDR");
        }
        if (!h.clean_run(settle, "E3:settle", error)) {
            return fail(error);
        }
    }

    // ---- E4：恢复帧之后紧接着又丢一帧 ----
    {
        const uint32_t g1 = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E4:drop1", error)) {
            return fail(error);
        }
        if (!h.step(false, false, 0, false, res, "E4:gap1", error)) {
            return fail(error);
        }
        if (!h.step(false, true, g1, false, res, "E4:rec1", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g1 || !res.b_delivered) {
            return fail("E4: first recovery failed");
        }
        const uint32_t g2 = res.id;
        // 紧接着就丢掉恢复帧的下一帧！
        if (!h.step(false, false, 0, true, res, "E4:drop2", error)) {
            return fail(error);
        }
        if (!h.step(false, false, 0, false, res, "E4:gap2", error)) {
            return fail(error);
        }
        if (!h.assembler().needs_refresh() || !check_last_good(g2, "E4")) {
            return fail(error.empty() ? "E4: expected needs_refresh after second drop" : error);
        }
        if (!h.step(false, true, g2, false, res, "E4:rec2", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g2 || !res.b_delivered) {
            return fail("E4: second recovery failed");
        }
        if (!h.clean_run(settle, "E4:settle", error)) {
            return fail(error);
        }
    }

    // ---- E5：恢复帧自己也丢了 → 超时重试 ----
    {
        const uint32_t g = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E5:drop", error)) {
            return fail(error);
        }
        if (!h.step(false, false, 0, false, res, "E5:gap1", error)) {
            return fail(error);
        }
        // 第一次恢复帧自己丢了！
        if (!h.step(false, true, g, true, res, "E5:rec1_drop", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g) {
            return fail("E5: first recovery frame was not referencing g");
        }
        // 接着又来了两帧，都依赖丢掉的恢复帧，B 解不了，last_good 仍是 g。
        for (int i = 0; i < 2; ++i) {
            if (!h.step(false, false, 0, false, res, "E5:gap2", error)) {
                return fail(error);
            }
            if (res.b_delivered) {
                return fail("E5: frame after lost recovery frame was delivered");
            }
        }
        if (!h.assembler().needs_refresh() || !check_last_good(g, "E5")) {
            return fail(error.empty() ? "E5: expected needs_refresh" : error);
        }
        // 第二次重试（距离 6 <= W）：仍然参考 g，不参考丢掉的 rec1。
        if (!h.step(false, true, g, false, res, "E5:rec2", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g || !res.b_delivered) {
            return fail("E5: second recovery attempt failed");
        }
        if (!h.clean_run(settle, "E5:settle", error)) {
            return fail(error);
        }
    }

    // ---- E6：没丢帧也求救 + 答复丢了 + 再求救时 last_good 落在已作废的帧上 ----
    // 编码器应该退回到更早的、未作废的锚点 g，而不是去参考已经作废的 g+2。
    {
        const uint32_t g = h.next_id() - 1;
        // g+1, g+2 正常到达 B（模拟重传抢先补齐了，B 的 last_good 推进到了 g+2）。
        if (!h.clean_run(2, "E6:normal", error)) {
            return fail(error);
        }
        const uint32_t g2 = h.next_id() - 1;
        if (!check_last_good(g2, "E6:before")) {
            return fail(error);
        }
        // 迟到的白求救 recover(g) 到达编码器，作废了 g+1, g+2，编出的恢复帧 R1 = g+3 却丢了。
        if (!h.step(false, true, g, true, res, "E6:spurious", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g) {
            return fail("E6: spurious recovery did not reference g");
        }
        // g+4 到达 B，它依赖丢掉的 g+3，B 解不了，报出 last_good = g+2（在编码器那已经作废了）。
        if (!h.step(false, false, 0, false, res, "E6:gap", error)) {
            return fail(error);
        }
        if (res.b_delivered || !h.assembler().needs_refresh() || !check_last_good(g2, "E6:after_gap")) {
            return fail(error.empty() ? "E6: expected gap with last_good == g+2" : error);
        }
        // B 带着已作废的 g+2 求救：编码器应自动退回到 g（距离 5 <= W），B 手里有 g 所以能直接接上。
        if (!h.step(false, true, g2, false, res, "E6:fallback", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g || !res.b_delivered || h.assembler().needs_refresh()) {
            return fail("E6: encoder did not fall back to earlier un-invalidated anchor g");
        }
        if (!h.clean_run(settle, "E6:settle", error)) {
            return fail(error);
        }
    }

    // ---- E7：require_keyframe() → 关键帧 → IDR 后再验证一次恢复，确认账本清干净了 ----
    {
        h.assembler().require_keyframe();
        uint32_t dummy = 0;
        if (!h.assembler().needs_refresh() || h.assembler().last_good(dummy)) {
            return fail("E7: require_keyframe did not clear last_good");
        }
        // 未等来关键帧之前，普通帧都不该交付给 B。
        for (int i = 0; i < 2; ++i) {
            if (!h.step(false, false, 0, false, res, "E7:wait_idr", error)) {
                return fail(error);
            }
            if (res.b_delivered) {
                return fail("E7: non-keyframe delivered while waiting for keyframe");
            }
        }
        if (!h.step(true, false, 0, false, res, "E7:idr", error)) {
            return fail(error);
        }
        if (!res.keyframe || !res.b_delivered || h.assembler().needs_refresh()) {
            return fail("E7: keyframe did not reconnect B");
        }
        if (!h.clean_run(4, "E7:post_idr", error)) {
            return fail(error);
        }
        // IDR 之后再做一次短恢复，确认账本没有残留旧状态。
        const uint32_t g = h.next_id() - 1;
        if (!h.step(false, false, 0, true, res, "E7:drop", error)) {
            return fail(error);
        }
        if (!h.step(false, false, 0, false, res, "E7:gap", error)) {
            return fail(error);
        }
        if (!h.step(false, true, g, false, res, "E7:recover", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != g || !res.b_delivered) {
            return fail("E7: post-IDR recovery failed");
        }
        if (!h.clean_run(settle, "E7:settle", error)) {
            return fail(error);
        }
    }

    // ---- E8：紧接 IDR 立刻丢帧，恢复直接锚定 IDR（POC 0，覆盖 0 号 DMV 槽位边界） ----
    {
        if (!h.step(true, false, 0, false, res, "E8:idr", error)) {
            return fail(error);
        }
        if (!res.keyframe || !res.b_delivered) {
            return fail("E8: keyframe was not delivered");
        }
        const uint32_t idr_id = res.id;
        // 立刻丢掉 IDR 后紧挨着的 3 帧，再发 1 帧被跳过的普通帧，最后直接恢复到 IDR 本身（距离 5 <= W）。
        for (int i = 0; i < 3; ++i) {
            if (!h.step(false, false, 0, true, res, "E8:drop", error)) {
                return fail(error);
            }
        }
        if (!h.step(false, false, 0, false, res, "E8:gap", error)) {
            return fail(error);
        }
        if (res.b_delivered || !h.assembler().needs_refresh() || !check_last_good(idr_id, "E8")) {
            return fail(error.empty() ? "E8: expected needs_refresh anchored at IDR" : error);
        }
        if (!h.step(false, true, idr_id, false, res, "E8:rec@idr", error)) {
            return fail(error);
        }
        if (res.keyframe || res.base != idr_id || !res.b_delivered || h.assembler().needs_refresh()) {
            return fail("E8: recovery anchored at IDR failed");
        }
        if (!h.clean_run(settle, "E8:settle", error)) {
            return fail(error);
        }
    }

    // ---- 随机压测阶段 ----
    // 模拟真实链路里的随机突发丢帧、延迟到达的求救、超时重试、白求救与偶发解码重置。
    {
        std::mt19937 rng(options.seed ^ (codec == PF_CODEC_HEVC ? 0x51a7u : 0xa3c1u));
        std::uniform_int_distribution<int> pct(0, 99);
        std::uniform_int_distribution<int> burst_len(1, 5);
        std::uniform_int_distribution<int> req_delay(1, 7);

        struct ScheduledRequest {
            uint32_t arrive_at = 0;
            bool keyframe = false;
            bool recover = false;
            uint32_t last_good = 0;
        };
        std::vector<ScheduledRequest> in_flight;

        int drop_remaining = 0;
        bool ask_pending = false;
        uint32_t ask_sent_at = 0;
        int ask_attempts = 0;
        bool ask_was_keyframe = false;
        const uint32_t retry_gap = std::max<uint32_t>(6, W / 2 + 2);

        for (uint32_t step_i = 0; step_i < options.random_frames; ++step_i) {
            const uint32_t id = h.next_id();

            // 末尾留一段干净帧，把最后一次求救走完。
            const bool winding_down = step_i + settle >= options.random_frames;

            // 偶发解码器重置（1%）。
            if (!winding_down && !h.assembler().needs_refresh() && pct(rng) == 0) {
                h.assembler().require_keyframe();
            }

            // 决定这一帧给编码器带什么请求（扫全表取出所有到点的请求并合并：keyframe 优先，否则最新一条 recover）。
            bool send_key = false;
            bool send_rec = false;
            uint32_t send_lg = 0;
            size_t kept = 0;
            for (size_t i = 0; i < in_flight.size(); ++i) {
                const ScheduledRequest &r = in_flight[i];
                if (r.arrive_at <= id) {
                    if (r.keyframe) {
                        send_key = true;
                        send_rec = false;
                    } else if (r.recover && !send_key) {
                        send_rec = true;
                        send_lg = r.last_good;
                    }
                } else {
                    if (kept != i) {
                        in_flight[kept] = r;
                    }
                    ++kept;
                }
            }
            in_flight.resize(kept);

            // 决定 B 丢不丢这一帧。
            bool drop = false;
            if (!winding_down) {
                if (drop_remaining > 0) {
                    drop = true;
                    --drop_remaining;
                } else if (pct(rng) < 8) {
                    drop = true;
                    drop_remaining = burst_len(rng) - 1;
                }
            }

            if (!h.step(send_key, send_rec, send_lg, drop, res, "rand", error)) {
                return fail(error);
            }

            // 如果答复到了（B 交付了一帧恢复帧或关键帧），或者超时且现在不需要刷新，了结上一次求救。
            const bool answered = res.b_delivered && (res.keyframe || res.id - res.base > 1);
            const bool timed_out = ask_pending && id - ask_sent_at >= retry_gap;
            if (answered || (timed_out && !h.assembler().needs_refresh())) {
                ask_pending = false;
                ask_attempts = 0;
                ask_was_keyframe = false;
            }

            // 需要求救：没求过、或者上次求的已经超时、或者要的东西变了（比如刚被 require_keyframe）。
            if (h.assembler().needs_refresh()) {
                uint32_t lg = 0;
                const bool have_lg = h.assembler().last_good(lg);
                const bool want_key = !have_lg || (ask_pending && timed_out && ask_attempts >= 3);
                const bool changed = ask_pending && want_key && !ask_was_keyframe;
                if (!ask_pending || timed_out || changed) {
                    ScheduledRequest r;
                    r.arrive_at = id + static_cast<uint32_t>(req_delay(rng));
                    r.keyframe = want_key;
                    r.recover = !want_key;
                    r.last_good = lg;
                    in_flight.push_back(r);
                    ask_pending = true;
                    ask_sent_at = id;
                    ask_was_keyframe = want_key;
                    if (!want_key) {
                        ++ask_attempts;
                    }
                }
            } else if (!winding_down && !ask_pending && pct(rng) < 4) {
                // 偶尔注入“没丢帧也求救”（模拟提前求救但重传抢先补齐）。
                uint32_t lg = 0;
                if (h.assembler().last_good(lg)) {
                    ScheduledRequest r;
                    r.arrive_at = id + static_cast<uint32_t>(std::min(req_delay(rng), 4));
                    r.recover = true;
                    r.last_good = lg;
                    in_flight.push_back(r);
                    ask_pending = true;
                    ask_sent_at = id;
                    ask_was_keyframe = false;
                    ask_attempts = 1;
                }
            }
        }

        if (!h.clean_run(settle, "rand:end", error)) {
            return fail(error);
        }
    }

    // 防止空转：每个关键路径都必须真的跑过。
    const Stats &st = h.stats();
    if (st.recovery_frames < 8 || st.idr_from_out_of_window < 1 || st.idr_from_keyframe_req < 1 || st.dropped < 10
        || st.b_decoded < 100) {
        return fail("coverage too low: recovery=" + std::to_string(st.recovery_frames)
                    + " oow_idr=" + std::to_string(st.idr_from_out_of_window)
                    + " req_idr=" + std::to_string(st.idr_from_keyframe_req)
                    + " dropped=" + std::to_string(st.dropped) + " b_decoded=" + std::to_string(st.b_decoded));
    }

    const double elapsed_s = static_cast<double>(pf::win::now_us() - started_us) / 1e6;
    std::string gpu_name;
    pf::win::get_d3d11_device_vendor_id(device, &gpu_name);
    std::printf("[%s / %s -> %s on %s] PASSED (%ux%u, W=%u, seed=%u, %.2f s): %u encoded, %u dropped, %u matched "
                "bit-for-bit on B (Y+UV), %u recovery frames, %u IDR (%u out-of-window, %u keyframe req), worst A PSNR "
                "%.1f dB\n",
                codec_name, h.encoder_name(), h.decoder_name(), gpu_name.c_str(), options.width, options.height, W,
                options.seed, elapsed_s, st.encoded, st.dropped, st.b_decoded, st.recovery_frames, st.idr_total,
                st.idr_from_out_of_window, st.idr_from_keyframe_req, st.worst_a_psnr);
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    SetConsoleOutputCP(CP_UTF8);
    Options options;
    if (!parse_options(argc, argv, options)) {
        return 2;
    }
    g_verbose_log = options.verbose;
    pf_set_log_callback(on_core_log, nullptr);

    std::vector<pf_codec> codecs;
    if (options.codec == "hevc" || options.codec == "both") {
        codecs.push_back(PF_CODEC_HEVC);
    }
    if (options.codec == "h264" || options.codec == "both") {
        codecs.push_back(PF_CODEC_H264);
    }

    // 收集要验证的硬件显卡设备：指定了 --adapter N 时只跑该卡；默认自动枚举本机所有不同厂商的硬件视频显卡（例如混合双显卡本上的 AMD 核显 + NVIDIA 独显），
    // 确保无论屏幕当前是否休眠或由哪张卡点亮，每家硬件编解码器的参考帧失效都被完整实测。
    struct GpuTarget {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
    };
    std::vector<GpuTarget> targets;

    ComPtr<IDXGIFactory1> dxgi;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&dxgi)))) {
        if (options.adapter_index >= 0) {
            ComPtr<IDXGIAdapter1> chosen;
            if (dxgi->EnumAdapters1(static_cast<UINT>(options.adapter_index), &chosen) != S_OK) {
                std::fprintf(stderr, "DXGI adapter %d not found\n", options.adapter_index);
                return 77;
            }
            GpuTarget t;
            if (SUCCEEDED(pf::win::create_device(chosen.Get(), t.device, t.context))) {
                targets.push_back(std::move(t));
            }
        } else {
            std::vector<std::pair<UINT, UINT>> seen_ids;
            auto try_add = [&](IDXGIAdapter1 *ad) {
                if (ad == nullptr) {
                    return;
                }
                DXGI_ADAPTER_DESC1 desc{};
                if (FAILED(ad->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                    return;
                }
                const std::pair<UINT, UINT> key{desc.VendorId, desc.DeviceId};
                if (std::find(seen_ids.begin(), seen_ids.end(), key) != seen_ids.end()) {
                    return;
                }
                GpuTarget t;
                if (FAILED(pf::win::create_device(ad, t.device, t.context))) {
                    return;
                }
                if (pf::win::probe_hw_encoder_codecs(t.device, options.width, options.height) == 0) {
                    return;
                }
                seen_ids.push_back(key);
                targets.push_back(std::move(t));
            };

            pf::win::DesktopOutput output;
            if (pf::win::find_desktop_output(0, output) && output.adapter) {
                try_add(output.adapter.Get());
            }
            for (UINT idx = 0;; ++idx) {
                ComPtr<IDXGIAdapter1> cand;
                if (dxgi->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                try_add(cand.Get());
            }
        }
    }

    if (targets.empty()) {
        std::fprintf(stderr, "no hardware D3D11 video adapter available\n");
        return 77;
    }

    int ran = 0;
    int skipped = 0;
    for (const GpuTarget &target : targets) {
        for (const pf_codec codec : codecs) {
            const int rc = run_codec(target.device.Get(), target.context.Get(), codec, options);
            if (rc == 77) {
                ++skipped;
            } else if (rc != 0) {
                return rc;
            } else {
                ++ran;
            }
        }
    }
    if (ran == 0 && skipped > 0) {
        return 77;
    }
    return 0;
}
