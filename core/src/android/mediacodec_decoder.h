// Android 纯 NDK 硬件视频解码器后端（<media/NdkMediaCodec.h>）。
// 约束：严禁引入 <jni.h> / JVM / Qt / SDL3 / FFmpeg；只接受真实硬件解码器，严禁软件解码回退。
#pragma once

#include "../decoder.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::android {

// 由上层（通过 Android MediaCodecList 精确校验 isHardwareAccelerated && !isSoftwareOnly）注入真实硬件解码器组件名。
// 传 nullptr 或空串表示该格式无可用硬件解码器（覆盖时直接忽略软解器名称）。
void set_verified_hw_decoder_names(const char *h264_name, const char *hevc_name, const char *av1_name);

// 返回本机 Android 设备可用纯硬件 4:2:0 解码格式位掩码（PF_FORMAT_BIT_H264 | PF_FORMAT_BIT_HEVC | PF_FORMAT_BIT_AV1 子集）。
// 绝不上报 *_444 位；无可用硬件解码器时返回 0。
uint32_t probe_mediacodec_hw_codecs();

// 创建绑定到 native_window (ANativeWindow*) 的纯硬件 MediaCodec 解码器，零拷贝直出 SurfaceView。
std::unique_ptr<VideoDecoder> create_mediacodec_decoder(void *native_window, pf_codec codec, bool chroma_444,
                                                        uint32_t reference_window, bool &unsupported,
                                                        std::string &error);

} // namespace pf::android
