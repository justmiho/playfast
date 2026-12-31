package com.playfast.android.nativebridge

import android.media.MediaCodecList
import java.util.Locale

data class HardwareCodecReport(
    val h264Decoder: String = "",
    val hevcDecoder: String = "",
    val av1Decoder: String = "",
) {
    val labels: List<String>
        get() = buildList {
            if (av1Decoder.isNotEmpty()) add("AV1")
            if (hevcDecoder.isNotEmpty()) add("HEVC")
            if (h264Decoder.isNotEmpty()) add("H.264")
        }
}

/**
 * 严格遵循 docs/android-architecture.md §1：
 * 仅接受 isHardwareAccelerated && !isSoftwareOnly 且非 c2.android.* / OMX.google.* 的真实硬件解码器。
 */
object CodecProber {
    private fun isDisallowedSoftwareName(name: String): Boolean {
        val lower = name.lowercase(Locale.ROOT)
        return lower.startsWith("c2.android.") ||
            lower.startsWith("omx.google.") ||
            lower.startsWith("omx.ffmpeg.") ||
            lower.startsWith("c2.goldfish.") ||
            lower.contains(".sw.") ||
            lower.contains("software")
    }

    fun probeAndRegister(): HardwareCodecReport {
        val report = probe()
        PlayfastNative.nativeRegisterHardwareDecoders(
            report.h264Decoder,
            report.hevcDecoder,
            report.av1Decoder,
        )
        return report
    }

    fun probe(): HardwareCodecReport {
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
        var h264 = ""
        var hevc = ""
        var av1 = ""
        for (info in list.codecInfos) {
            if (info.isEncoder) continue
            if (!info.isHardwareAccelerated || info.isSoftwareOnly) continue
            if (isDisallowedSoftwareName(info.name)) continue
            for (type in info.supportedTypes) {
                when (type.lowercase(Locale.ROOT)) {
                    "video/avc" -> if (h264.isEmpty()) h264 = info.name
                    "video/hevc" -> if (hevc.isEmpty()) hevc = info.name
                    "video/av01" -> if (av1.isEmpty()) av1 = info.name
                }
            }
        }
        return HardwareCodecReport(h264Decoder = h264, hevcDecoder = hevc, av1Decoder = av1)
    }
}
