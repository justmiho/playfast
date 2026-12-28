#include "vpl_encoder.h"

#include "../log.h"
#include "../net/control_protocol.h"

#include <vpl/mfx.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <initializer_list>
#include <vector>

namespace pf::win {

namespace {

std::string status_string(const char *what, mfxStatus status)
{
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "%s: mfxStatus %d", what, static_cast<int>(status));
    return buffer;
}

// mfx 的 CodecLevel 换成看得懂的写法：两种 codec 都是 level × 10；HEVC 另外用 0x100 那一位表示 High tier。
std::string level_string(bool hevc, mfxU16 level)
{
    const unsigned number = hevc ? level & 0xffu : level;
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%u.%u%s", number / 10, number % 10,
                  hevc && (level & MFX_TIER_HEVC_HIGH) != 0 ? " (High tier)" : "");
    return buffer;
}

void set_filter_u32(mfxLoader loader, const char *name, mfxU32 value)
{
    mfxConfig config = MFXCreateConfig(loader);
    mfxVariant variant{};
    variant.Version.Version = MFX_VARIANT_VERSION;
    variant.Type = MFX_VARIANT_TYPE_U32;
    variant.Data.U32 = value;
    MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8 *>(name), variant);
}

mfxU16 align16(uint32_t value)
{
    return static_cast<mfxU16>((value + 15u) & ~15u);
}

// 自己建的输入纹理最多几张。一帧进一帧出、每帧都等编完，正常只用得到一张；
// 多出来的名额只在编码器还攥着上一张不放时才用。
constexpr size_t kMaxInputTextures = 4;

class VplEncoder final : public VideoEncoder {
public:
    ~VplEncoder() override { close(); }

    bool init(ComPtr<ID3D11Device> device, const EncoderConfig &config, bool &unsupported, std::string &error)
    {
        device_ = std::move(device);

        // 首选：输入纹理我们自己建，颜色转换直接写进去，编码器直接读（零拷贝）。
        if (open(config, true, unsupported, error)) {
            return true;
        }
        if (!own_input_rejected_) {
            return false;
        }
        // 这个运行时不接受我们的纹理。退回让 VPL 自己分配输入纹理：
        // 那种纹理不能当颜色转换的输出，VideoConverter 会垫一张中间纹理，多一次显存内拷贝。
        const std::string direct_error = error;
        close();
        if (!open(config, false, unsupported, error)) {
            return false;
        }
        log(PF_LOG_WARNING, "VPL rejected application-owned input textures (%s); using VPL-allocated "
                            "input with one extra GPU copy per frame",
            direct_error.c_str());
        return true;
    }

    bool begin_frame(ID3D11Texture2D *&target, std::string &error) override
    {
        target = nullptr;
        input_ = nullptr;
        return own_input_ ? begin_own_frame(target, error) : begin_vpl_frame(target, error);
    }

    DXGI_FORMAT input_format() const override
    {
        return chroma_444_ ? DXGI_FORMAT_AYUV : DXGI_FORMAT_NV12;
    }

    bool end_frame(const FrameRequest &request, EncodedFrame &out, std::string &error) override
    {
        out.data.clear();
        out.keyframe = false;
        out.base = request.id;
        if (input_ == nullptr) {
            error = "end_frame without begin_frame";
            return false;
        }

        // 90 kHz 时间戳，只给码率控制用。
        input_->Data.TimeStamp = frame_index_++ * 90000ull * fps_den_ / fps_num_;
        // 运行时按"Init 以来它收下的第几帧"认帧，不看这个字段（开发机实测）；填成同一个数，两种认法都对得上。
        input_->Data.FrameOrder = order_;

        // ---- 这一帧依赖谁 ----
        bool idr = request.keyframe || resync_;
        if (!idr && request.recover) {
            idr = !invalidate_after(request.last_good);
        }
        // 要参考的那一帧：账本里还没作废的最新一帧。账本是空的 = 编码器的第一帧，它自己会编成关键帧。
        const Reference *target = nullptr;
        if (!idr && !references_.empty()) {
            for (size_t i = references_.size(); i-- > 0;) {
                if (references_[i].valid) {
                    target = &references_[i];
                    break;
                }
            }
            idr = target == nullptr;
        }

        mfxEncodeCtrl control{};
        mfxExtAVCRefListCtrl list{};
        mfxExtBuffer *control_buffers[] = {&list.Header};
        bool use_control = false;
        if (idr) {
            control.FrameType = MFX_FRAMETYPE_I | MFX_FRAMETYPE_REF | MFX_FRAMETYPE_IDR;
            use_control = true;
        } else if (target != nullptr && fill_reference_control(*target, list)) {
            control.ExtParam = control_buffers;
            control.NumExtParam = 1;
            use_control = true;
        }

        // 让编码器报出这一帧实际参考了谁，编完之后拿来和上面的打算核对（见 references_as_expected）。
        if (invalidation_) {
            const mfxU32 unknown = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
            used_ = {};
            used_.Header.BufferId = MFX_EXTBUFF_ENCODED_FRAME_INFO;
            used_.Header.BufferSz = sizeof(used_);
            used_.FrameOrder = unknown;
            for (auto &entry : used_.UsedRefListL0) {
                entry.FrameOrder = unknown;
            }
            for (auto &entry : used_.UsedRefListL1) {
                entry.FrameOrder = unknown;
            }
            used_buffers_[0] = &used_.Header;
            bitstream_.ExtParam = used_buffers_;
            bitstream_.NumExtParam = 1;
        } else {
            bitstream_.ExtParam = nullptr;
            bitstream_.NumExtParam = 0;
        }

        mfxSyncPoint sync = nullptr;
        mfxStatus status = submit(use_control ? &control : nullptr, sync);
        if (status < MFX_ERR_NONE && status != MFX_ERR_MORE_DATA && invalidation_ && order_ == 0) {
            // 第一帧就不收。可能是这个运行时不认"报出实际参考帧"的那个扩展：不带它再试一次。
            // 没有它就核对不了编码器听没听话，参考帧失效也就不能用了。
            const mfxStatus first = status;
            bitstream_.ExtParam = nullptr;
            bitstream_.NumExtParam = 0;
            status = submit(use_control ? &control : nullptr, sync);
            if (status >= MFX_ERR_NONE || status == MFX_ERR_MORE_DATA) {
                disable_invalidation("the runtime does not accept mfxExtAVCEncodedFrameInfo", first);
            }
        }
        input_ = nullptr;
        // VPL 分配的 surface：编码器自己持有一份引用，我们这份可以放了。
        release_vpl_surface();

        if (status == MFX_ERR_MORE_DATA) {
            // 编码器收下了这一帧，但没吐数据。低延迟配置下不该发生；真发生了，账本和它手里的帧就对不上了，
            // 下一帧从关键帧重新开始。
            ++order_;
            resync_ = true;
            return true;
        }
        if (status < MFX_ERR_NONE || sync == nullptr) {
            error = status_string("MFXVideoENCODE_EncodeFrameAsync", status);
            return false;
        }
        const mfxU32 order = order_++;

        status = MFXVideoCORE_SyncOperation(session_, sync, 5000);
        if (status != MFX_ERR_NONE) {
            error = status_string("MFXVideoCORE_SyncOperation", status);
            return false;
        }

        const bool keyframe = (bitstream_.FrameType & MFX_FRAMETYPE_IDR) != 0;
        resync_ = false;

        // 编出来的东西和打算的对不对得上。对不上的帧不能发：它依赖谁说不准，对面解出来可能是花的。
        const char *problem = nullptr;
        if (idr && !keyframe) {
            problem = "the encoder did not produce the keyframe it was asked for";
        } else if (!keyframe && target == nullptr) {
            problem = "the first frame of the encoder is not a keyframe";
        } else if (invalidation_ && !references_as_expected(order, keyframe ? nullptr : target, problem)) {
            disable_invalidation(problem, MFX_ERR_NONE);
            // 账本里没有作废的帧时，这一帧不管参考了窗口里的谁，对面都有，照发；否则不能冒这个险。
            const bool clean = std::all_of(references_.begin(), references_.end(),
                                           [](const Reference &reference) { return reference.valid; });
            if (keyframe || clean) {
                problem = nullptr;
            }
        }
        if (problem != nullptr) {
            log(PF_LOG_WARNING, "encoder: dropping frame %u (%s); the next frame will be a keyframe", request.id,
                problem);
            resync_ = true;
            return true;
        }

        const mfxU8 *data = bitstream_.Data + bitstream_.DataOffset;
        out.data.assign(data, data + bitstream_.DataLength);
        out.keyframe = keyframe;
        if (keyframe) {
            references_.clear(); // 关键帧之前的帧，谁也不会再参考
        } else {
            out.base = target->id;
        }
        references_.push_back({request.id, order, true});
        if (references_.size() > window_) {
            references_.erase(references_.begin());
        }
        return true;
    }

    uint32_t reference_window() const override { return window_; }

    bool can_recover() const override { return invalidation_; }

    bool set_bitrate_kbps(uint32_t bitrate_kbps) override
    {
        if (session_ == nullptr || !initialized_) {
            return false;
        }
        const uint32_t clamped = std::clamp<uint32_t>(bitrate_kbps, 500u, 800000u);
        mfxExtCodingOption opt = init_option_;
        mfxExtCodingOption3 opt3 = init_option3_;
        mfxExtVideoSignalInfo sig = init_signal_;
        mfxExtBuffer *get_bufs[] = {&opt.Header, &opt3.Header, &sig.Header};
        mfxVideoParam par{};
        par.ExtParam = get_bufs;
        par.NumExtParam = static_cast<mfxU16>(std::size(get_bufs));
        mfxStatus st = MFXVideoENCODE_GetVideoParam(session_, &par);
        if (st < MFX_ERR_NONE) {
            return false;
        }
        uint32_t mult = par.mfx.BRCParamMultiplier != 0 ? par.mfx.BRCParamMultiplier : 1u;
        while (clamped / mult > 65535u) {
            mult *= 2u;
        }
        const mfxU16 scaled = static_cast<mfxU16>(std::max<uint32_t>(clamped / mult, 1u));
        if (par.mfx.BRCParamMultiplier == static_cast<mfxU16>(mult) && par.mfx.TargetKbps == scaled
            && par.mfx.MaxKbps == scaled) {
            return true;
        }
        par.mfx.BRCParamMultiplier = static_cast<mfxU16>(mult);
        par.mfx.TargetKbps = scaled;
        par.mfx.MaxKbps = scaled;

        mfxExtEncoderResetOption reset_opt{};
        reset_opt.Header.BufferId = MFX_EXTBUFF_ENCODER_RESET_OPTION;
        reset_opt.Header.BufferSz = sizeof(reset_opt);
        reset_opt.StartNewSequence = MFX_CODINGOPTION_OFF;
        mfxExtBuffer *reset_bufs[] = {&opt.Header, &opt3.Header, &sig.Header, &reset_opt.Header};
        par.ExtParam = reset_bufs;
        par.NumExtParam = static_cast<mfxU16>(std::size(reset_bufs));

        st = MFXVideoENCODE_Reset(session_, &par);
        return st >= MFX_ERR_NONE;
    }

    const char *name() const override { return "Intel VPL"; }

    void set_frame_rate(uint32_t num, uint32_t den)
    {
        fps_num_ = num != 0 ? num : 60;
        fps_den_ = den != 0 ? den : 1;
    }

private:
    // 一张我们自己建的输入纹理，和描述它的 surface。编码器按地址记住 surface，所以它不能挪位置。
    struct InputSlot {
        ComPtr<ID3D11Texture2D> texture;
        mfxFrameSurface1 surface{};
    };

    // ---- 参考帧失效 ----
    //
    // 对面丢了帧、重传也没救回来时，不发关键帧，而是让下一帧去参考一张对面肯定有的旧帧。
    // VPL 的接口是 mfxExtAVCRefListCtrl（HEVC 也用它）：PreferredRefList 点名要参考谁，RejectedRefList 列出不许参考谁。
    //
    // 为此编码器要多留几帧（NumRefFrame = 窗口大小），我们自己记一本账：编码器手里现在有哪些帧、哪些已经作废。
    // 账本按"最近输出的 window_ 帧"来记。HEVC 下编码器的 DPB 正好就是这样（纯滑动窗口，作废的帧也要等滑出去）；
    // H.264 下作废的帧会被它提前清掉、别的帧因此留得更久，账本比实际少算几帧，偏保守。
    //
    // 开发机（驱动 32.0.101.7088，运行时 API 2.15）上用 tools/refprobe 试出来的几条规矩，下面的代码都守着：
    //   1. 只给拒绝表、不点名：编码器默认要参考的上一帧被拒绝之后，它会卡死在这一帧（SyncOperation 超时）。
    //   2. 只点名、不给拒绝表：这一帧听话，下一帧又回头去参考作废的帧。所以作废的帧滑出窗口之前每一帧都要拒绝。
    //   3. 点名要一张已经不在它手里的帧：同样卡死。所以够不着时由我们改发关键帧，不去问它。
    //   4. 它按"Init 以来收下的第几帧"认帧，不看 surface 上的 FrameOrder。
    // 每个 P 帧只参考一帧（NumRefActiveP = 1）：和不开窗口时的预测结构一样，一帧依赖谁也就能用一个数说清楚。
    struct Reference {
        uint32_t id = 0;   // 调用方的帧序号
        mfxU32 order = 0;  // 运行时认的编号
        bool valid = true; // false = 对面没有这一帧，不能再当参考
    };

    // 把一帧交给编码器。显卡忙就等一等再交；若极端复杂的关键帧超出当前码流缓冲，按需倍增扩容后重试。
    mfxStatus submit(mfxEncodeCtrl *control, mfxSyncPoint &sync)
    {
        constexpr size_t kMaxBitstreamBytes = 32u << 20;
        mfxStatus status = MFX_ERR_NONE;
        for (int grow = 0; grow < 5; ++grow) {
            bitstream_.DataOffset = 0;
            bitstream_.DataLength = 0;
            sync = nullptr;
            for (int attempt = 0; attempt < 1000; ++attempt) {
                status = MFXVideoENCODE_EncodeFrameAsync(session_, control, input_, &bitstream_, &sync);
                if (status != MFX_WRN_DEVICE_BUSY) {
                    break;
                }
                Sleep(1);
            }
            if (status != MFX_ERR_NOT_ENOUGH_BUFFER || buffer_.size() >= kMaxBitstreamBytes) {
                break;
            }
            const size_t next_size = std::min(buffer_.size() * 2, kMaxBitstreamBytes);
            buffer_.resize(next_size);
            bitstream_.Data = buffer_.data();
            bitstream_.MaxLength = static_cast<mfxU32>(buffer_.size());
        }
        return status;
    }

    // 对面说它手里最新的好帧是 last_good：它之后的帧都作废。
    // 窗口里已经没有"不晚于 last_good、还没作废"的帧时返回 false，调用方改发关键帧。
    //
    // 找的是"不晚于"而不是"正好是"：last_good 自己可能已经作废了（上一次求救之后，对面靠重传补齐了
    // 那几帧，可我们已经不拿它们当参考了）。这时退到更早的那一帧是安全的：对面只有在收到一个"越过去"的帧
    // （关键帧，或者参考更早的帧的恢复帧）时才会跳过中间的帧，而被越过去的帧在那一刻就已经全部作废了。
    // 所以没作废、又不晚于 last_good 的帧，对面一定有。
    bool invalidate_after(uint32_t last_good)
    {
        if (!invalidation_) {
            return false;
        }
        size_t keep = references_.size();
        for (size_t i = references_.size(); i-- > 0;) {
            if (references_[i].valid && static_cast<int32_t>(last_good - references_[i].id) >= 0) {
                keep = i;
                break;
            }
        }
        if (keep == references_.size()) {
            return false;
        }
        for (size_t i = keep + 1; i < references_.size(); ++i) {
            references_[i].valid = false;
        }
        return true;
    }

    // 填这一帧的参考帧控制。不需要控制（没有作废的帧）时返回 false。
    bool fill_reference_control(const Reference &target, mfxExtAVCRefListCtrl &list) const
    {
        const mfxU32 unknown = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
        list = {};
        list.Header.BufferId = MFX_EXTBUFF_AVC_REFLIST_CTRL;
        list.Header.BufferSz = sizeof(list);
        for (auto &entry : list.PreferredRefList) {
            entry.FrameOrder = unknown;
        }
        for (auto &entry : list.RejectedRefList) {
            entry.FrameOrder = unknown;
        }
        for (auto &entry : list.LongTermRefList) {
            entry.FrameOrder = unknown;
        }

        size_t rejected = 0;
        for (const Reference &reference : references_) {
            if (!reference.valid && rejected < std::size(list.RejectedRefList)) {
                list.RejectedRefList[rejected].FrameOrder = reference.order;
                list.RejectedRefList[rejected].PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
                ++rejected;
            }
        }
        // 要参考的不是最新的那一帧（比它新的都作废了）：点名。是最新的那一帧时编码器本来就会参考它。
        const bool named = &target != &references_.back();
        if (named) {
            list.PreferredRefList[0].FrameOrder = target.order;
            list.PreferredRefList[0].PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
            list.NumRefIdxL0Active = 1;
            list.NumRefIdxL1Active = 1;
        }
        return named || rejected != 0;
    }

    // 编码器报出来的"这一帧实际参考了谁"，和我们的打算（只参考 target；关键帧时 target 为空）一样不一样。
    // 不一样时 problem 说明哪里不一样。
    bool references_as_expected(mfxU32 order, const Reference *target, const char *&problem) const
    {
        const mfxU32 unknown = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
        if (used_.FrameOrder == unknown) {
            problem = "the runtime does not report which frames a frame references";
            return false;
        }
        if (used_.FrameOrder != order) {
            problem = "the runtime numbers frames differently than expected";
            return false;
        }
        if (target == nullptr) {
            return true;
        }
        bool any = false;
        for (const auto *used : {used_.UsedRefListL0, used_.UsedRefListL1}) {
            for (size_t i = 0; i < std::size(used_.UsedRefListL0); ++i) {
                if (used[i].FrameOrder == unknown) {
                    continue;
                }
                if (used[i].FrameOrder != target->order) {
                    problem = "the encoder referenced a frame other than the one it was told to";
                    return false;
                }
                any = true;
            }
        }
        if (!any) {
            problem = "the encoder reported no reference for a non-keyframe";
            return false;
        }
        return true;
    }

    void disable_invalidation(const char *why, mfxStatus status)
    {
        if (!invalidation_) {
            return;
        }
        invalidation_ = false;
        log(PF_LOG_WARNING,
            "encoder: reference frame invalidation is off for this stream: %s (mfxStatus %d). Frames lost on the way "
            "will be repaired with keyframes instead.",
            why, static_cast<int>(status));
    }

    void release_vpl_surface()
    {
        if (vpl_surface_ != nullptr) {
            vpl_surface_->FrameInterface->Release(vpl_surface_);
            vpl_surface_ = nullptr;
        }
    }

    void close()
    {
        input_ = nullptr;
        release_vpl_surface();
        if (session_ != nullptr) {
            if (initialized_) {
                MFXVideoENCODE_Close(session_);
            }
            MFXClose(session_);
            session_ = nullptr;
        }
        initialized_ = false;
        if (loader_ != nullptr) {
            MFXUnload(loader_);
            loader_ = nullptr;
        }
        // 编码器关掉之后才能放纹理。
        for (InputSlot &slot : slots_) {
            slot = {};
        }
        slot_count_ = 0;
        own_input_ = false;
    }

    // ---- 外部分配器（VPL 的"应用自己管显存"模型）----
    //
    // 我们只用它做一件事：让编码器接受我们建的输入纹理。输入 surface 的 Data.MemId 就是
    // ID3D11Texture2D*，编码器通过 GetHDL 把它换成纹理句柄。
    //
    // 为什么不用更新的 mfxMemoryInterface::ImportFrameSurface：2026-11-27 在开发机（驱动 32.0.101.7088，
    // 运行时 API 2.15）上实测，shared 方式的 import 只接受 DECODER | VIDEO_ENCODER | SHADER_RESOURCE
    // + MISC_SHARED 的纹理，带 RENDER_TARGET 的一律 MFX_ERR_MEMORY_ALLOC；而颜色转换的输出必须带
    // RENDER_TARGET，两个条件凑不到一张纹理上。
    static mfxStatus MFX_CDECL allocator_alloc(mfxHDL, mfxFrameAllocRequest *request, mfxFrameAllocResponse *)
    {
        // 开发机上的运行时不会走到这里：它内部用的帧（重建帧）自己分配。
        // 哪个运行时要是真来要，Init 会失败，init() 会退回 VPL 分配输入的路径。
        log(PF_LOG_WARNING, "VPL asked the application to allocate frames (type 0x%x, %u frames); not supported",
            request->Type, request->NumFrameSuggested);
        return MFX_ERR_UNSUPPORTED;
    }

    static mfxStatus MFX_CDECL allocator_lock(mfxHDL, mfxMemId, mfxFrameData *)
    {
        return MFX_ERR_UNSUPPORTED; // 画面只在显存里，不提供映射到内存的办法
    }

    static mfxStatus MFX_CDECL allocator_unlock(mfxHDL, mfxMemId, mfxFrameData *) { return MFX_ERR_UNSUPPORTED; }

    static mfxStatus MFX_CDECL allocator_get_hdl(mfxHDL, mfxMemId mid, mfxHDL *handle)
    {
        // D3D11 下返回的是 mfxHDLPair：{纹理, 数组切片}。
        // 不 AddRef：头文件的注释说"COM 接口要加引用，库用完会释放"，但实测这个运行时不会释放
        // （每帧调一次 GetHDL，几百帧后纹理的引用计数仍然是 1），Intel 自己的示例分配器也不加。
        auto *pair = reinterpret_cast<mfxHDLPair *>(handle);
        pair->first = mid;
        pair->second = nullptr;
        return MFX_ERR_NONE;
    }

    static mfxStatus MFX_CDECL allocator_free(mfxHDL, mfxFrameAllocResponse *) { return MFX_ERR_NONE; }

    bool open(const EncoderConfig &config, bool own_input, bool &unsupported, std::string &error)
    {
        unsupported = false;
        own_input_rejected_ = false;

        if (config.codec != PF_CODEC_H264 && config.codec != PF_CODEC_HEVC && config.codec != PF_CODEC_AV1) {
            unsupported = true;
            error = std::string("Intel VPL hardware encoder does not support ") + net::codec_name(config.codec);
            return false;
        }
        if (config.chroma_444 && config.codec != PF_CODEC_HEVC) {
            unsupported = true;
            error = "Intel VPL hardware 4:4:4 encoding is only supported with HEVC RExt";
            return false;
        }
        chroma_444_ = config.chroma_444;

        loader_ = MFXLoad();
        if (loader_ == nullptr) {
            unsupported = true;
            error = "MFXLoad failed";
            return false;
        }
        // 只要硬件实现；要 2.x 的 VPL runtime（下面用到它的内部显存分配），不要旧的 Media SDK。
        set_filter_u32(loader_, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
        set_filter_u32(loader_, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
        set_filter_u32(loader_, "mfxImplDescription.VendorID", 0x8086);
        set_filter_u32(loader_, "mfxImplDescription.ApiVersion.Version", (2u << 16) | 0u);

        mfxStatus status = MFXCreateSession(loader_, 0, &session_);
        if (status != MFX_ERR_NONE) {
            unsupported = true;
            error = status_string("no Intel VPL hardware runtime (MFXCreateSession)", status);
            return false;
        }

        // 让 VPL 用我们的设备，这样它分配的输入纹理和采集、颜色转换在同一个设备上。
        status = MFXVideoCORE_SetHandle(session_, MFX_HANDLE_D3D11_DEVICE, device_.Get());
        if (status != MFX_ERR_NONE) {
            error = status_string("MFXVideoCORE_SetHandle(D3D11 device)", status);
            return false;
        }

        if (own_input) {
            allocator_.pthis = this;
            allocator_.Alloc = allocator_alloc;
            allocator_.Lock = allocator_lock;
            allocator_.Unlock = allocator_unlock;
            allocator_.GetHDL = allocator_get_hdl;
            allocator_.Free = allocator_free;
            status = MFXVideoCORE_SetFrameAllocator(session_, &allocator_);
            if (status != MFX_ERR_NONE) {
                own_input_rejected_ = true;
                error = status_string("MFXVideoCORE_SetFrameAllocator", status);
                return false;
            }
        }

        const bool hevc = config.codec == PF_CODEC_HEVC;
        const bool av1 = config.codec == PF_CODEC_AV1;

        mfxVideoParam par{};
        par.AsyncDepth = 1; // 不攒帧
        par.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
        par.mfx.CodecId = av1 ? MFX_CODEC_AV1 : (hevc ? MFX_CODEC_HEVC : MFX_CODEC_AVC);
        par.mfx.CodecProfile = static_cast<mfxU16>(
            av1 ? MFX_PROFILE_AV1_MAIN
                : (hevc ? (config.chroma_444 ? MFX_PROFILE_HEVC_REXT : MFX_PROFILE_HEVC_MAIN) : MFX_PROFILE_AVC_HIGH));
        par.mfx.LowPower = MFX_CODINGOPTION_ON; // VDEnc
        // TU 4（balanced）。实测 TU 7 让 HEVC 每帧快约 2 ms，但同样的 QP 下码流变大（QP 32 时约 +50%），
        // 而且 VBR 下画面很轻时码率会从 ~1.7 Mbps 涨到 ~12 Mbps（原因没查清）；对 H.264 则没有提速。
        // 数据见 docs/roadmap.md。
        par.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED;
        par.mfx.GopRefDist = 1; // 不用 B 帧
        par.mfx.GopPicSize = 0xffff; // 实际上不发周期性关键帧；要关键帧时用 force_keyframe
        par.mfx.IdrInterval = hevc ? 1 : 0; // 两种 codec 下都表示"每个 I 帧都是 IDR"
        // 参考帧窗口，见上面"参考帧失效"的说明。窗口越大 level 也会跟着变高（解码端要同时留的帧多了）。
        // 开发机上 1080p：HEVC 窗口 1 时是 4.1，8 / 12 / 15 都是 5.0；H.264 窗口 1 时是 4.2，8 / 12 是 5.0，15 是 5.1。
        // 4K 的 HEVC 开到 6 以上变成 6.0。编码耗时和帧大小不随窗口变（实测，见 docs/roadmap.md）。
        const uint32_t max_win = av1 ? 7u : kMaxReferenceWindow;
        const uint32_t window = std::clamp<uint32_t>(config.reference_window, 1, max_win);
        par.mfx.NumRefFrame = static_cast<mfxU16>(window);
        // VBR + 关掉 HRD：CBR 在画面静止时会塞填充数据凑码率，白占带宽。
        par.mfx.RateControlMethod = MFX_RATECONTROL_VBR;
        par.mfx.TargetKbps = static_cast<mfxU16>(std::min<uint32_t>(config.bitrate_kbps, 65535));
        par.mfx.MaxKbps = par.mfx.TargetKbps;
        par.mfx.FrameInfo.FourCC = config.chroma_444 ? MFX_FOURCC_AYUV : MFX_FOURCC_NV12;
        par.mfx.FrameInfo.ChromaFormat =
            static_cast<mfxU16>(config.chroma_444 ? MFX_CHROMAFORMAT_YUV444 : MFX_CHROMAFORMAT_YUV420);
        par.mfx.FrameInfo.BitDepthLuma = 8;
        par.mfx.FrameInfo.BitDepthChroma = 8;
        par.mfx.FrameInfo.Width = align16(config.width);
        par.mfx.FrameInfo.Height = align16(config.height);
        par.mfx.FrameInfo.CropW = static_cast<mfxU16>(config.width);
        par.mfx.FrameInfo.CropH = static_cast<mfxU16>(config.height);
        par.mfx.FrameInfo.FrameRateExtN = config.fps_num;
        par.mfx.FrameInfo.FrameRateExtD = config.fps_den;
        par.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        par.mfx.FrameInfo.AspectRatioW = 1;
        par.mfx.FrameInfo.AspectRatioH = 1;

        mfxExtCodingOption option{};
        option.Header.BufferId = MFX_EXTBUFF_CODING_OPTION;
        option.Header.BufferSz = sizeof(option);
        option.NalHrdConformance = MFX_CODINGOPTION_OFF;
        option.VuiNalHrdParameters = MFX_CODINGOPTION_OFF;

        mfxExtCodingOption3 option3{};
        option3.Header.BufferId = MFX_EXTBUFF_CODING_OPTION3;
        option3.Header.BufferSz = sizeof(option3);
        option3.ScenarioInfo = MFX_SCENARIO_DISPLAY_REMOTING;
        // 把每一帧的大小压在目标附近，不靠后面的帧找补。实测它让每帧多花约 2.5 ms；
        // 换来的是大帧少得多（画面剧烈变化时最大帧约 115 KB，关掉后约 220–275 KB）。
        // 帧越大在网络上发得越久，所以先留着，等 M2 有了真实网络再权衡。数据见 docs/roadmap.md。
        option3.LowDelayBRC = MFX_CODINGOPTION_ON;
        if (window > 1) {
            // 窗口里留着好几帧，但每个 P 帧还是只参考一帧（不设的话 HEVC 默认参考两帧）。
            for (mfxU16 &active : option3.NumRefActiveP) {
                active = 1;
            }
        }

        // 告诉解码端 / 渲染端颜色是怎么编的：BT.709，limited range。和 VideoConverter 的输出一致。
        mfxExtVideoSignalInfo signal{};
        signal.Header.BufferId = MFX_EXTBUFF_VIDEO_SIGNAL_INFO;
        signal.Header.BufferSz = sizeof(signal);
        signal.VideoFormat = 5; // unspecified
        signal.VideoFullRange = 0;
        signal.ColourDescriptionPresent = 1;
        signal.ColourPrimaries = 1;
        signal.TransferCharacteristics = 1;
        signal.MatrixCoefficients = 1;

        mfxExtBuffer *buffers[] = {&option.Header, &option3.Header, &signal.Header};
        par.ExtParam = buffers;
        par.NumExtParam = static_cast<mfxU16>(std::size(buffers));
        init_option_ = option;
        init_option3_ = option3;
        init_signal_ = signal;

        status = MFXVideoENCODE_Init(session_, &par);
        if (status < MFX_ERR_NONE) {
            unsupported = status == MFX_ERR_UNSUPPORTED || status == MFX_ERR_INVALID_VIDEO_PARAM;
            // 带着外部分配器失败的，不带再试一次才知道是不是它的问题。
            own_input_rejected_ = own_input;
            error = status_string("MFXVideoENCODE_Init", status);
            return false;
        }
        initialized_ = true;
        own_input_ = own_input;
        if (status > MFX_ERR_NONE) {
            log(PF_LOG_WARNING, "VPL adjusted the encoder parameters (mfxStatus %d)", static_cast<int>(status));
        }

        // 读回实际生效的参数。
        mfxExtCodingOption3 actual3{};
        actual3.Header.BufferId = MFX_EXTBUFF_CODING_OPTION3;
        actual3.Header.BufferSz = sizeof(actual3);
        mfxExtBuffer *actual_buffers[] = {&actual3.Header};
        mfxVideoParam actual{};
        actual.ExtParam = actual_buffers;
        actual.NumExtParam = 1;
        status = MFXVideoENCODE_GetVideoParam(session_, &actual);
        if (status < MFX_ERR_NONE) {
            error = status_string("MFXVideoENCODE_GetVideoParam", status);
            return false;
        }

        input_info_ = actual.mfx.FrameInfo;

        // 窗口给了多少以读回来的为准：要得太多时运行时会悄悄减掉（开发机上 4K 的 H.264 要 8 帧只给 5 帧）。
        window_ = std::max<uint32_t>(actual.mfx.NumRefFrame, 1);
        references_.clear();
        order_ = 0;
        resync_ = false;
        invalidation_ = window_ > 1;
        if (invalidation_ && actual3.NumRefActiveP[0] != 1) {
            // 一帧会依赖好几帧，"它依赖谁"就没法用一个数告诉对面了。
            disable_invalidation("the runtime insists on more than one active reference per frame", MFX_ERR_NONE);
        }

        const size_t multiplier = actual.mfx.BRCParamMultiplier != 0 ? actual.mfx.BRCParamMultiplier : 1;
        const size_t suggested = static_cast<size_t>(actual.mfx.BufferSizeInKB) * multiplier * 1000;
        // 避免 4K 下按 width * height * 2 固定预占 15.8 MiB CPU 堆：初始按合理上限分配，遇到 MFX_ERR_NOT_ENOUGH_BUFFER 再按需倍增。
        const size_t min_buf =
            std::clamp<size_t>(static_cast<size_t>(config.width) * config.height / 2, 512u << 10, 4u << 20);
        buffer_.resize(std::max<size_t>(suggested, min_buf));
        bitstream_.Data = buffer_.data();
        bitstream_.MaxLength = static_cast<mfxU32>(buffer_.size());

        mfxVersion version{};
        MFXQueryVersion(session_, &version);
        const char *profile_label = av1
            ? "AV1 Main"
            : (hevc ? (config.chroma_444 ? "HEVC RExt 4:4:4" : "HEVC Main") : "H.264 High");
        log(PF_LOG_INFO,
            "encoder: Intel VPL %u.%u, %s %ux%u (surface %ux%u) @ %u/%u fps, VBR %u kbps, TU %u, LowPower=%s, "
            "LowDelayBRC=%s, level %s, reference window %u (asked for %u, invalidation %s), input textures %s",
            version.Major, version.Minor, profile_label, actual.mfx.FrameInfo.CropW,
            actual.mfx.FrameInfo.CropH, actual.mfx.FrameInfo.Width, actual.mfx.FrameInfo.Height,
            actual.mfx.FrameInfo.FrameRateExtN, actual.mfx.FrameInfo.FrameRateExtD,
            static_cast<unsigned>(actual.mfx.TargetKbps * multiplier), actual.mfx.TargetUsage,
            actual.mfx.LowPower == MFX_CODINGOPTION_ON ? "on" : "off",
            actual3.LowDelayBRC == MFX_CODINGOPTION_ON ? "on" : "off",
            level_string(hevc, actual.mfx.CodecLevel).c_str(), window_, window,
            invalidation_ ? "on" : "off", own_input_ ? "owned by us (zero-copy)" : "allocated by VPL");
        return true;
    }

    bool begin_own_frame(ID3D11Texture2D *&target, std::string &error)
    {
        // 找一张编码器已经不用的。Locked 由编码器维护：非 0 表示它还要读这张纹理。
        InputSlot *slot = nullptr;
        for (size_t i = 0; i < slot_count_; ++i) {
            if (slots_[i].surface.Data.Locked == 0) {
                slot = &slots_[i];
                break;
            }
        }
        if (slot == nullptr) {
            if (slot_count_ == slots_.size()) {
                error = "the encoder is still holding every input texture";
                return false;
            }
            slot = &slots_[slot_count_];

            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = input_info_.Width;
            desc.Height = input_info_.Height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = input_format();
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET; // 颜色转换（Video Processor / 着色器）的输出要求
            const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &slot->texture);
            if (FAILED(hr)) {
                error = "failed to create an NV12 encoder input texture: " + hresult_string(hr);
                return false;
            }
            slot->surface = {};
            slot->surface.Info = input_info_;
            slot->surface.Data.MemId = slot->texture.Get();
            ++slot_count_;
        }
        input_ = &slot->surface;
        target = slot->texture.Get();
        return true;
    }

    bool begin_vpl_frame(ID3D11Texture2D *&target, std::string &error)
    {
        release_vpl_surface();

        mfxStatus status = MFXMemory_GetSurfaceForEncode(session_, &vpl_surface_);
        if (status != MFX_ERR_NONE || vpl_surface_ == nullptr) {
            vpl_surface_ = nullptr;
            error = status_string("MFXMemory_GetSurfaceForEncode", status);
            return false;
        }

        mfxHDL handle = nullptr;
        mfxResourceType type = static_cast<mfxResourceType>(0);
        status = vpl_surface_->FrameInterface->GetNativeHandle(vpl_surface_, &handle, &type);
        if (status != MFX_ERR_NONE || type != MFX_RESOURCE_DX11_TEXTURE || handle == nullptr) {
            error = status_string("encoder surface is not a D3D11 texture (GetNativeHandle)", status);
            return false;
        }
        input_ = vpl_surface_;
        target = static_cast<ID3D11Texture2D *>(handle);
        return true;
    }

    ComPtr<ID3D11Device> device_;
    mfxLoader loader_ = nullptr;
    mfxSession session_ = nullptr;
    bool initialized_ = false;
    bool chroma_444_ = false;

    // 输入纹理的两种来源，见 init()。
    bool own_input_ = false;
    bool own_input_rejected_ = false; // open() 失败时：是不是因为带了外部分配器
    mfxFrameAllocator allocator_{};
    mfxFrameInfo input_info_{};
    std::array<InputSlot, kMaxInputTextures> slots_;
    size_t slot_count_ = 0;
    mfxFrameSurface1 *vpl_surface_ = nullptr; // VPL 分配的那种，我们持有一份引用

    mfxFrameSurface1 *input_ = nullptr; // begin_frame 选中、等 end_frame 送去编码的那张

    mfxBitstream bitstream_{};
    std::vector<uint8_t> buffer_;
    uint64_t frame_index_ = 0;
    uint64_t fps_num_ = 60;
    uint64_t fps_den_ = 1;

    // 参考帧失效，见 Reference 上面的说明。
    uint32_t window_ = 1;
    bool invalidation_ = false;          // 窗口大于 1，而且编码器确实照我们说的选参考帧
    std::vector<Reference> references_;  // 编码器手里留着的帧，从旧到新，最多 window_ 个
    mfxU32 order_ = 0;                   // 运行时收下了几帧 = 下一帧在它那里的编号
    bool resync_ = false;                // 账本对不上了，下一帧必须是关键帧
    mfxExtAVCEncodedFrameInfo used_{};   // 编码器报回来的"这一帧实际参考了谁"
    mfxExtBuffer *used_buffers_[1] = {};
    mfxExtCodingOption init_option_{};
    mfxExtCodingOption3 init_option3_{};
    mfxExtVideoSignalInfo init_signal_{};
};

} // namespace

uint32_t probe_vpl_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height)
{
    if (!device) {
        return 0;
    }
    const uint32_t probe_w = width != 0 ? width : 1920;
    const uint32_t probe_h = height != 0 ? height : 1080;

    mfxLoader loader = MFXLoad();
    if (loader == nullptr) {
        return 0;
    }
    set_filter_u32(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    set_filter_u32(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    set_filter_u32(loader, "mfxImplDescription.VendorID", 0x8086);
    set_filter_u32(loader, "mfxImplDescription.ApiVersion.Version", (2u << 16) | 0u);

    mfxSession session = nullptr;
    mfxStatus status = MFXCreateSession(loader, 0, &session);
    if (status != MFX_ERR_NONE || session == nullptr) {
        MFXUnload(loader);
        return 0;
    }
    status = MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device.Get());
    if (status != MFX_ERR_NONE) {
        MFXClose(session);
        MFXUnload(loader);
        return 0;
    }

    struct Candidate {
        uint32_t bit;
        mfxU32 codec_id;
        mfxU16 profile;
        mfxU32 fourcc;
        mfxU16 chroma;
    };
    const Candidate candidates[] = {
        {net::kCodecBitH264, MFX_CODEC_AVC, MFX_PROFILE_AVC_HIGH, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420},
        {net::kCodecBitHevc, MFX_CODEC_HEVC, MFX_PROFILE_HEVC_MAIN, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420},
        {net::kCodecBitAv1, MFX_CODEC_AV1, MFX_PROFILE_AV1_MAIN, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420},
        {net::kCodecBitHevc_444, MFX_CODEC_HEVC, MFX_PROFILE_HEVC_REXT, MFX_FOURCC_AYUV, MFX_CHROMAFORMAT_YUV444},
    };

    uint32_t mask = 0;
    for (const Candidate &c : candidates) {
        mfxVideoParam in{};
        in.AsyncDepth = 1;
        in.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
        in.mfx.CodecId = c.codec_id;
        in.mfx.CodecProfile = c.profile;
        in.mfx.LowPower = MFX_CODINGOPTION_ON;
        in.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED;
        in.mfx.GopRefDist = 1;
        in.mfx.GopPicSize = 0xffff;
        in.mfx.IdrInterval = c.codec_id == MFX_CODEC_HEVC ? 1 : 0;
        in.mfx.NumRefFrame = 1;
        in.mfx.RateControlMethod = MFX_RATECONTROL_VBR;
        in.mfx.TargetKbps = 20000;
        in.mfx.MaxKbps = 20000;
        in.mfx.FrameInfo.FourCC = c.fourcc;
        in.mfx.FrameInfo.ChromaFormat = c.chroma;
        in.mfx.FrameInfo.BitDepthLuma = 8;
        in.mfx.FrameInfo.BitDepthChroma = 8;
        in.mfx.FrameInfo.Width = align16(probe_w);
        in.mfx.FrameInfo.Height = align16(probe_h);
        in.mfx.FrameInfo.CropW = static_cast<mfxU16>(probe_w);
        in.mfx.FrameInfo.CropH = static_cast<mfxU16>(probe_h);
        in.mfx.FrameInfo.FrameRateExtN = 60;
        in.mfx.FrameInfo.FrameRateExtD = 1;
        in.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        in.mfx.FrameInfo.AspectRatioW = 1;
        in.mfx.FrameInfo.AspectRatioH = 1;

        mfxVideoParam out = in;
        if (MFXVideoENCODE_Query(session, &in, &out) >= MFX_ERR_NONE) {
            mask |= c.bit;
        }
    }

    MFXClose(session);
    MFXUnload(loader);
    return mask;
}

std::unique_ptr<VideoEncoder> create_vpl_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                 bool &unsupported, std::string &error)
{
    auto encoder = std::make_unique<VplEncoder>();
    encoder->set_frame_rate(config.fps_num, config.fps_den);
    if (!encoder->init(std::move(device), config, unsupported, error)) {
        return nullptr;
    }
    return encoder;
}

} // namespace pf::win
