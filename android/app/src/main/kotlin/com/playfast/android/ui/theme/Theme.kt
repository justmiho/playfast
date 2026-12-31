package com.playfast.android.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

enum class ThemeMode(val id: String, val label: String) {
    SYSTEM("system", "跟随系统"),
    LIGHT("light", "浅色"),
    DARK("dark", "深色");

    companion object {
        fun fromId(raw: String): ThemeMode = when (raw.trim().lowercase()) {
            "light" -> LIGHT
            "dark" -> DARK
            else -> SYSTEM
        }
    }
}

/**
 * 桌面端与 Android 端统一 Design Tokens（严格对齐 app/HomePage.qml & app/SettingsPage.qml）。
 */
@Immutable
data class PlayfastPalette(
    val bg: Color,
    val sidebarBg: Color,
    val panel: Color,
    val inset: Color,
    val well: Color,
    val line: Color,
    val ink: Color,
    val muted: Color,
    val accent: Color,
    val onAccent: Color,
    val success: Color,
    val caution: Color,
    val warning: Color,
    val dangerFill: Color,
    val dangerInk: Color,
    val isDark: Boolean,
)

val DarkPlayfastPalette = PlayfastPalette(
    bg = Color(0xFF0A0A0C),
    sidebarBg = Color(0xFF0A0A0C),
    panel = Color(0xFF19191C),
    inset = Color(0xFF202024),
    well = Color(0xFF131315),
    line = Color(0xFF303036),
    ink = Color(0xFFF2F3F6),
    muted = Color(0xFFA7A9B4),
    accent = Color(0xFF0A84FF),
    onAccent = Color(0xFFFFFFFF),
    success = Color(0xFF67DA96),
    caution = Color(0xFFF5C542),
    warning = Color(0xFFFFAB9B),
    dangerFill = Color(0xFFCF3D32),
    dangerInk = Color(0xFFFF7B72),
    isDark = true,
)

val LightPlayfastPalette = PlayfastPalette(
    bg = Color(0xFFF5F6F8),
    sidebarBg = Color(0xFFEFEFF4),
    panel = Color(0xFFFFFFFF),
    inset = Color(0xFFF6F7FA),
    well = Color(0xFFF1F3F7),
    line = Color(0xFFDCE0E6),
    ink = Color(0xFF20252D),
    muted = Color(0xFF5D6572),
    accent = Color(0xFF007AFF),
    onAccent = Color(0xFFFFFFFF),
    success = Color(0xFF167642),
    caution = Color(0xFF9A6700),
    warning = Color(0xFFAC392D),
    dangerFill = Color(0xFFC9372C),
    dangerInk = Color(0xFFC6372C),
    isDark = false,
)

val LocalPlayfastPalette = staticCompositionLocalOf { DarkPlayfastPalette }

/**
 * 延迟圆点三色分级（严格对齐桌面 app/RemoteToolbar.qml:98-106）。
 */
fun latencyTierColor(rttMs: Long, palette: PlayfastPalette): Color = when {
    rttMs < 0L -> palette.muted
    rttMs < 30L -> palette.success
    rttMs < 80L -> palette.caution
    else -> palette.dangerInk
}

// Legacy aliases aligned to Desktop neutral graphite + Apple blue #0A84FF
val BgObsidian = DarkPlayfastPalette.bg
val SurfaceCard = DarkPlayfastPalette.panel
val SurfaceElevated = DarkPlayfastPalette.inset
val BorderSubtle = DarkPlayfastPalette.line
val AccentCyan = DarkPlayfastPalette.accent
val AccentEmerald = DarkPlayfastPalette.success
val AccentAmber = DarkPlayfastPalette.caution
val AccentRose = DarkPlayfastPalette.dangerInk
val TextPrimary = DarkPlayfastPalette.ink
val TextSecondary = DarkPlayfastPalette.muted

private fun buildColorScheme(p: PlayfastPalette) = if (p.isDark) {
    darkColorScheme(
        primary = p.accent,
        onPrimary = p.onAccent,
        secondary = p.success,
        onSecondary = Color(0xFF0A1F14),
        tertiary = p.caution,
        background = p.bg,
        onBackground = p.ink,
        surface = p.panel,
        onSurface = p.ink,
        surfaceVariant = p.inset,
        onSurfaceVariant = p.muted,
        outline = p.line,
        error = p.dangerFill,
        onError = Color.White,
    )
} else {
    lightColorScheme(
        primary = p.accent,
        onPrimary = p.onAccent,
        secondary = p.success,
        onSecondary = Color.White,
        tertiary = p.caution,
        background = p.bg,
        onBackground = p.ink,
        surface = p.panel,
        onSurface = p.ink,
        surfaceVariant = p.inset,
        onSurfaceVariant = p.muted,
        outline = p.line,
        error = p.dangerFill,
        onError = Color.White,
    )
}

private fun buildTypography(p: PlayfastPalette) = Typography(
    headlineSmall = TextStyle(
        fontSize = 22.sp,
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.3).sp,
        color = p.ink,
    ),
    titleMedium = TextStyle(
        fontSize = 16.sp,
        fontWeight = FontWeight.SemiBold,
        color = p.ink,
    ),
    bodyMedium = TextStyle(
        fontSize = 14.sp,
        color = p.ink,
    ),
    bodySmall = TextStyle(
        fontSize = 12.sp,
        color = p.muted,
    ),
    labelMedium = TextStyle(
        fontSize = 12.sp,
        fontWeight = FontWeight.Medium,
        fontFamily = FontFamily.Monospace,
        color = p.ink,
    ),
)

@Composable
fun PlayfastTheme(
    themeMode: ThemeMode = ThemeMode.SYSTEM,
    content: @Composable () -> Unit,
) {
    val isDark = when (themeMode) {
        ThemeMode.SYSTEM -> isSystemInDarkTheme()
        ThemeMode.LIGHT -> false
        ThemeMode.DARK -> true
    }
    val palette = if (isDark) DarkPlayfastPalette else LightPlayfastPalette
    CompositionLocalProvider(LocalPlayfastPalette provides palette) {
        MaterialTheme(
            colorScheme = buildColorScheme(palette),
            typography = buildTypography(palette),
            content = content,
        )
    }
}
