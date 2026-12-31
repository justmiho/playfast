package com.playfast.android.ui.components

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.playfast.android.R
import java.util.Locale

private const val WORDMARK_VIEWBOX_W = 1019.94f
private const val WORDMARK_VIEWBOX_H = 98.53f

// Exact single-path vector wordmark synced from desktop app/CustomTitleBar.qml:107
private const val WORDMARK_SVG_PATH =
    "M0 0.07 H72.93 C98.84 0.07 107.99 17.65 107.99 33.3 C107.99 48.94 98.84 66.52 72.93 66.52 " +
        "H20.48 V98.53 H0 V47.69 H73.73 C82.98 47.69 88.08 42.07 88.08 33.24 C88.08 24.41 82.98 " +
        "18.79 73.73 18.79 H0 Z M140.56 0.07 H161.59 V79.62 H233.36 L219.95 98.53 H140.56 Z " +
        "M248.08 98.53 L300.17 9.22 C302.84 4.63 306.25 0 315.13 0 C324.01 0 327.41 4.63 330.09 " +
        "9.22 L382.18 98.53 H359.05 L315.13 22.58 L271.21 98.53 Z M306.18 69.01 H324.08 L333.61 " +
        "84.77 H296.65 Z M374.45 0.07 H400.38 L436.49 42.65 L472.59 0.07 H498.7 L446.91 60.74 " +
        "V98.53 H426.43 V60.74 Z M530.45 0.07 H631.98 L618.3 18.93 H530.45 Z M530.45 45.56 " +
        "H618.47 L605.4 63.97 H550.96 V98.53 H530.45 Z M634.91 98.53 L687 9.22 C689.68 4.63 " +
        "693.08 0 701.96 0 C710.84 0 714.25 4.63 716.92 9.22 L769.01 98.53 H745.88 L701.96 " +
        "22.58 L658.04 98.53 Z M693.01 69.01 H710.91 L720.44 84.77 H683.48 Z M891.91 0.07 " +
        "L878.69 18.82 H817.15 C809.62 18.82 806 23.85 806 29.56 C806 35.26 809.62 40.3 817.15 " +
        "40.3 H863.21 C883.88 40.3 895.01 53.52 895.01 69.42 C895.01 85.31 883.88 98.53 863.21 " +
        "98.53 H785.88 L799.62 79.64 H865.09 C870.8 79.64 875.25 75.07 875.25 69.33 C875.25 " +
        "63.6 870.8 59.02 865.09 59.02 H817.52 C797.11 59.02 786.12 45.08 786.12 29.55 C786.12 " +
        "14.01 797.11 0.07 817.52 0.07 Z M910.06 0.07 H1019.94 L1006.81 18.93 H974.03 V98.53 " +
        "H953.52 V18.93 H910.06 Z"

// Exact 24x24 platform icon paths synced from desktop app/HomeIcon.qml:105-128
private const val PATH_WINDOWS =
    "M3.5 3.5H11.2V11.2H3.5Z M12.8 3.5H20.5V11.2H12.8Z M3.5 12.8H11.2V20.5H3.5Z M12.8 12.8H20.5V20.5H12.8Z"
private const val PATH_MACOS =
    "M17.05 12.56C17.02 10.46 18.77 9.44 18.85 9.39C17.86 7.95 16.33 7.75 15.79 7.72C14.51 7.59 " +
        "13.27 8.48 12.62 8.48C11.95 8.48 10.95 7.73 9.86 7.76C8.45 7.78 7.14 8.59 6.42 9.85C4.94 " +
        "12.42 6.04 16.22 7.47 18.30C8.18 19.32 9.01 20.47 10.11 20.43C11.18 20.38 11.58 19.74 " +
        "12.87 19.74C14.15 19.74 14.52 20.43 15.63 20.41C16.78 20.39 17.50 19.37 18.19 18.35C19.01 " +
        "17.16 19.34 15.99 19.36 15.93C19.33 15.92 17.08 15.05 17.05 12.56Z M14.95 6.08C15.53 5.37 " +
        "15.93 4.39 15.82 3.40C14.97 3.44 13.92 3.97 13.32 4.67C12.78 5.29 12.31 6.29 12.44 " +
        "7.26C13.39 7.33 14.36 6.78 14.95 6.08Z"
private const val PATH_ANDROID = "M3.5 17.8A8.5 8.0 0 0 1 20.5 17.8Z M7.9 10.8L5.8 7.1 M16.1 10.8L18.2 7.1"
private const val PATH_ANDROID_EYES =
    "M9.95 14.5A1.15 1.15 0 1 0 7.65 14.5A1.15 1.15 0 1 0 9.95 14.5Z " +
        "M16.35 14.5A1.15 1.15 0 1 0 14.05 14.5A1.15 1.15 0 1 0 16.35 14.5Z"
private const val PATH_IOS =
    "M8.8 2.5H15.2A2.6 2.6 0 0 1 17.8 5.1V18.9A2.6 2.6 0 0 1 15.2 21.5H8.8A2.6 2.6 0 0 1 " +
        "6.2 18.9V5.1A2.6 2.6 0 0 1 8.8 2.5Z M10.4 5.6H13.6 M10.0 18.4H14.0"
private const val PATH_DEVICE =
    "M5 4H19A2 2 0 0 1 21 6V15A2 2 0 0 1 19 17H5A2 2 0 0 1 3 15V6A2 2 0 0 1 5 4Z M12 17V20.5 M8 20.5H16"

/**
 * 归一化设备平台标识（严格对齐桌面 app/HomeIcon.qml:8-19）。
 */
fun normalizePlatformKey(platform: String): String {
    return when (platform.trim().lowercase(Locale.ROOT)) {
        "windows", "win", "win32" -> "windows"
        "macos", "mac", "osx", "darwin" -> "macos"
        "android" -> "android"
        "ios", "ipados", "iphoneos" -> "ios"
        else -> "device"
    }
}

@Composable
fun PlayfastLogoMark(
    size: Dp = 26.dp,
    modifier: Modifier = Modifier,
) {
    Image(
        painter = painterResource(id = R.drawable.playfast_logo),
        contentDescription = "Playfast",
        contentScale = ContentScale.Crop,
        modifier = modifier
            .size(size)
            .clip(RoundedCornerShape(size * 0.24f)),
    )
}

@Composable
fun PlayfastWordmark(
    color: Color,
    height: Dp = 13.dp,
    modifier: Modifier = Modifier,
) {
    val width = height * (WORDMARK_VIEWBOX_W / WORDMARK_VIEWBOX_H)
    val path = remember { PathParser().parsePathString(WORDMARK_SVG_PATH).toPath() }
    Canvas(modifier = modifier.size(width = width, height = height)) {
        val sx = size.width / WORDMARK_VIEWBOX_W
        val sy = size.height / WORDMARK_VIEWBOX_H
        scale(scaleX = sx, scaleY = sy, pivot = androidx.compose.ui.geometry.Offset.Zero) {
            drawPath(path = path, color = color)
        }
    }
}

@Composable
fun PlatformGlyphIcon(
    platform: String,
    tint: Color,
    modifier: Modifier = Modifier.size(20.dp),
) {
    val key = remember(platform) { normalizePlatformKey(platform) }
    val filled = key == "windows" || key == "macos"
    val primaryPath = remember(key) {
        val svg = when (key) {
            "windows" -> PATH_WINDOWS
            "macos" -> PATH_MACOS
            "android" -> PATH_ANDROID
            "ios" -> PATH_IOS
            else -> PATH_DEVICE
        }
        PathParser().parsePathString(svg).toPath()
    }
    val androidEyesPath = remember(key) {
        if (key == "android") PathParser().parsePathString(PATH_ANDROID_EYES).toPath() else null
    }
    Canvas(modifier = modifier) {
        val s = minOf(size.width, size.height) / 24f
        scale(scaleX = s, scaleY = s, pivot = androidx.compose.ui.geometry.Offset.Zero) {
            if (filled) {
                drawPath(path = primaryPath, color = tint)
            } else {
                drawPath(
                    path = primaryPath,
                    color = tint,
                    style = Stroke(width = 1.8f, cap = StrokeCap.Round, join = StrokeJoin.Round),
                )
            }
            if (androidEyesPath != null) {
                drawPath(path = androidEyesPath, color = tint)
            }
        }
    }
}
