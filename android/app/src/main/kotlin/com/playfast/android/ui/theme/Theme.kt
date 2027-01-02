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
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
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
 * 桌面端与 Android 端基础 Design Tokens（唯一真源：docs/ui-contract.json -> tokens，由 Tokens.kt 自动注入，零手写裸色值）。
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

private fun PlayfastBasePaletteTokens.toPlayfastPalette(): PlayfastPalette = PlayfastPalette(
    bg = bg,
    sidebarBg = sidebarBg,
    panel = panel,
    inset = inset,
    well = well,
    line = line,
    ink = ink,
    muted = muted,
    accent = accent,
    onAccent = onAccent,
    success = success,
    caution = caution,
    warning = warning,
    dangerFill = dangerFill,
    dangerInk = dangerInk,
    isDark = isDark,
)

val DarkPlayfastPalette: PlayfastPalette = DarkBasePaletteTokens.toPlayfastPalette()
val LightPlayfastPalette: PlayfastPalette = LightBasePaletteTokens.toPlayfastPalette()

/**
 * 液态玻璃圆角规范（唯一真源：docs/ui-contract.json -> liquid_glass.radii）。
 */
@Immutable
data class PlayfastRadii(
    val pill: Dp = PfRadii.Pill,
    val sheet: Dp = 40.dp,
    val cardLg: Dp = PfRadii.Dlg,
    val glass: Dp = PfRadii.Glass,
    val card: Dp = PfRadii.Sc,
    val cardSm: Dp = PfRadii.Hcard,
    val dialog: Dp = PfRadii.Dlg,
    val menu: Dp = PfRadii.Menu,
    val banner: Dp = PfRadii.Banner,
    val input: Dp = PfRadii.Input,
    val task: Dp = PfRadii.Task,
    val tile: Dp = PfRadii.Gly,
    val option: Dp = PfRadii.Opt,
    val glyphSm: Dp = PfRadii.Sm,
    val badgeSm: Dp = 10.dp,
)

/**
 * 液态玻璃字号层级（对齐 playfast_c_full_prototype.html）。
 */
@Immutable
data class PlayfastTypeScale(
    val pageTitle: TextUnit = 30.sp,
    val sheetTitle: TextUnit = 24.sp,
    val subPageTitle: TextUnit = 22.sp,
    val dialogTitle: TextUnit = 19.sp,
    val brandTitle: TextUnit = 18.sp,
    val emptyTitle: TextUnit = 17.sp,
    val accountTitle: TextUnit = 16.sp,
    val inputText: TextUnit = 15.sp,
    val subtitleLg: TextUnit = 14.5.sp,
    val rowTitle: TextUnit = 14.sp,
    val panelTitle: TextUnit = 13.5.sp,
    val body: TextUnit = 13.sp,
    val meta: TextUnit = 12.5.sp,
    val label: TextUnit = 12.sp,
    val caption: TextUnit = 11.5.sp,
    val micro: TextUnit = 11.sp,
    val count: TextUnit = 10.5.sp,
)

@Immutable
data class WallpaperBlobSpec(
    val xFraction: Float,
    val yFraction: Float,
    val baseDiameterDp: Float,
    val color: Color,
    val durationMs: Int,
)

private fun WallpaperBlobToken.toSpec(): WallpaperBlobSpec = WallpaperBlobSpec(
    xFraction = xFraction,
    yFraction = yFraction,
    baseDiameterDp = baseDiameterDp,
    color = color,
    durationMs = durationMs,
)

/**
 * C 方案液态玻璃 v2 设计令牌（唯一真源：docs/ui-contract.json -> liquid_glass，全量引用 Tokens.kt，零裸色值）。
 */
@Immutable
data class PlayfastGlassTokens(
    val isDark: Boolean,
    val page: Color,
    val wall: Color,
    val ink: Color,
    val muted: Color,
    val faint: Color,
    val g1: Color,
    val g2: Color,
    val gs1: Color,
    val gs2: Color,
    val sheen: Color,
    val field: Color,
    val fieldFocus: Color,
    val rimA: Color,
    val rimB: Color,
    val rimC: Color,
    val hi: Color,
    val shadowTint: Color,
    val accent: Color,
    val accent2: Color,
    val onAccent: Color,
    val onSecondary: Color,
    val ok: Color,
    val warn: Color,
    val err: Color,
    val errFill: Color,
    val info: Color,
    val hair: Color,
    val ring: Color,
    val scrim: Color,
    val menuA: Color,
    val menuB: Color,
    val menuBg: Color,
    val crA: Color,
    val crB: Color,
    val crSmoke: Color,
    val crInk: Color,
    val blobOpacity: Float,
    val blobs: List<WallpaperBlobSpec>,
    // Session overlay tokens (方案 1 乘法减光纯折射 + API < 31 兜底)
    val sessionOrbA: Color,
    val sessionOrbB: Color,
    val sessionPanelA: Color,
    val sessionPanelB: Color,
    val overlayFallbackA: Color,
    val overlayFallbackB: Color,
    val sessionInk: Color,
    val overlayTextShadow: Color,
    val activeHighlightInk: Color,
    val sessionTileBg: Color,
    val sessionTileBorder: Color,
    val sessionTileActiveBg: Color,
    val sessionTileActiveBorder: Color,
    val sessionTileActiveInk: Color,
    val sessionTileDangerBg: Color,
    val sessionTileDangerBorder: Color,
    val sessionTileDangerInk: Color,
    val sessionChipBg: Color,
    val sessionChipBorder: Color,
    val sessionPillActiveBg: Color,
    val sessionPillActiveBorder: Color,
    val sessionPillIdleBg: Color,
    val sessionPillIdleBorder: Color,
    val lockBarA: Color,
    val lockBarB: Color,
    val lockBarInk: Color,
    val goalCyan: Color,
    val goalAmber: Color,
    val slowBrainTint: Color,
    val avatarStart: Color,
    val avatarEnd: Color,
    val brandSparkTop: Color,
    val toastInfoBg: Color,
    val toastInfoBorder: Color,
    val toastOkBg: Color,
    val toastOkBorder: Color,
    val toastWarnBg: Color,
    val toastWarnBorder: Color,
    // AI floating orb, cursor & dual-color subtitle tokens
    val aiCursorRipple: Color,
    val aiCursorRing: Color,
    val aiCursorBadgeA: Color,
    val aiCursorBadgeB: Color,
    val aiCursorBadgeInk: Color,
    val aiOrbRecBg: Color,
    val aiOrbGoalRunBg: Color,
    val aiOrbGoalPausedBg: Color,
    val aiOrbRecAccent: Color,
    val aiOrbBusyInk: Color,
    val aiOrbCometMid: Color,
    val aiStopFill: Color,
    val aiStateOff: Color,
    val aiStateAsr: Color,
    val aiStateExec: Color,
    val aiStateListen: Color,
    val aiStateIdle: Color,
    val captionUserInk: Color,
    val captionUserPrevInk: Color,
    val captionUserDot: Color,
    val captionAiInk: Color,
    val captionAiDot: Color,
    val captionWarnInk: Color,
    val captionWarnDot: Color,
    val captionShadowCore: Color,
    val captionShadowAmbient: Color,
    // Theme preview card tokens
    val themeThumbLightA: Color,
    val themeThumbLightB: Color,
    val themeThumbLightC: Color,
    val themeThumbDarkA: Color,
    val themeThumbDarkB: Color,
    val themeThumbDarkC: Color,
    val radii: PlayfastRadii = PlayfastRadii(),
    val type: PlayfastTypeScale = PlayfastTypeScale(),
)

private fun LiquidGlassPalette.toGlassTokens(
    blobOpacity: Float,
    blobs: List<WallpaperBlobToken>,
): PlayfastGlassTokens = PlayfastGlassTokens(
    isDark = isDark,
    page = page,
    wall = wall,
    ink = ink,
    muted = muted,
    faint = faint,
    g1 = g1,
    g2 = g2,
    gs1 = gs1,
    gs2 = gs2,
    sheen = sheen,
    field = field,
    fieldFocus = fieldFocus,
    rimA = rimA,
    rimB = rimB,
    rimC = rimC,
    hi = hi,
    shadowTint = shadowTint,
    accent = accent,
    accent2 = accent2,
    onAccent = onAccent,
    onSecondary = onSecondary,
    ok = ok,
    warn = warn,
    err = err,
    errFill = errFill,
    info = info,
    hair = hair,
    ring = ring,
    scrim = scrim,
    menuA = menuA,
    menuB = menuB,
    menuBg = menuBg,
    crA = crystalA,
    crB = crystalB,
    crSmoke = crystalSmoke,
    crInk = crystalInk,
    blobOpacity = blobOpacity,
    blobs = blobs.map { it.toSpec() },
    sessionOrbA = overlayA,
    sessionOrbB = overlayB,
    sessionPanelA = overlayA,
    sessionPanelB = overlayB,
    overlayFallbackA = overlayFallbackA,
    overlayFallbackB = overlayFallbackB,
    sessionInk = overlayInk,
    overlayTextShadow = overlayTextShadow,
    activeHighlightInk = activeHighlightInk,
    sessionTileBg = sessionTileBg,
    sessionTileBorder = sessionTileBorder,
    sessionTileActiveBg = sessionTileActiveBg,
    sessionTileActiveBorder = sessionTileActiveBorder,
    sessionTileActiveInk = sessionTileActiveInk,
    sessionTileDangerBg = sessionTileDangerBg,
    sessionTileDangerBorder = sessionTileDangerBorder,
    sessionTileDangerInk = sessionTileDangerInk,
    sessionChipBg = sessionChipBg,
    sessionChipBorder = sessionChipBorder,
    sessionPillActiveBg = sessionPillActiveBg,
    sessionPillActiveBorder = sessionPillActiveBorder,
    sessionPillIdleBg = sessionPillIdleBg,
    sessionPillIdleBorder = sessionPillIdleBorder,
    lockBarA = lockbarA,
    lockBarB = lockbarB,
    lockBarInk = lockbarInk,
    goalCyan = goalCyan,
    goalAmber = goalAmber,
    slowBrainTint = brainPurple,
    avatarStart = avatarStart,
    avatarEnd = avatarEnd,
    brandSparkTop = brandSparkTop,
    toastInfoBg = toastInfoBg,
    toastInfoBorder = toastInfoBorder,
    toastOkBg = toastOkBg,
    toastOkBorder = toastOkBorder,
    toastWarnBg = toastWarnBg,
    toastWarnBorder = toastWarnBorder,
    aiCursorRipple = aiCursorRipple,
    aiCursorRing = aiCursorRing,
    aiCursorBadgeA = aiCursorBadgeA,
    aiCursorBadgeB = aiCursorBadgeB,
    aiCursorBadgeInk = aiCursorBadgeInk,
    aiOrbRecBg = aiOrbRecBg,
    aiOrbGoalRunBg = aiOrbGoalRunBg,
    aiOrbGoalPausedBg = aiOrbGoalPausedBg,
    aiOrbRecAccent = aiOrbRecAccent,
    aiOrbBusyInk = aiOrbBusyInk,
    aiOrbCometMid = aiOrbCometMid,
    aiStopFill = aiStopFill,
    aiStateOff = aiStateOff,
    aiStateAsr = aiStateAsr,
    aiStateExec = aiStateExec,
    aiStateListen = aiStateListen,
    aiStateIdle = aiStateIdle,
    captionUserInk = PfCaptionTokens.UserInk,
    captionUserPrevInk = PfCaptionTokens.UserPrevInk,
    captionUserDot = PfCaptionTokens.UserDot,
    captionAiInk = PfCaptionTokens.AiInk,
    captionAiDot = PfCaptionTokens.AiDot,
    captionWarnInk = PfCaptionTokens.WarnInk,
    captionWarnDot = PfCaptionTokens.WarnDot,
    captionShadowCore = PfCaptionTokens.ShadowCore,
    captionShadowAmbient = PfCaptionTokens.ShadowAmbient,
    themeThumbLightA = themeThumbLightA,
    themeThumbLightB = themeThumbLightB,
    themeThumbLightC = themeThumbLightC,
    themeThumbDarkA = themeThumbDarkA,
    themeThumbDarkB = themeThumbDarkB,
    themeThumbDarkC = themeThumbDarkC,
)

val DarkGlassTokens: PlayfastGlassTokens = DarkLiquidGlassPalette.toGlassTokens(
    blobOpacity = PfWallpaperTokens.DarkBlobOpacity,
    blobs = PfWallpaperTokens.DarkBlobs,
)

val LightGlassTokens: PlayfastGlassTokens = LightLiquidGlassPalette.toGlassTokens(
    blobOpacity = PfWallpaperTokens.LightBlobOpacity,
    blobs = PfWallpaperTokens.LightBlobs,
)

val LocalPlayfastPalette = staticCompositionLocalOf { DarkPlayfastPalette }
val LocalPlayfastGlass = staticCompositionLocalOf { DarkGlassTokens }

/**
 * 等宽数字特性（docs/design-system.md §1：所有控制码、IP、端口、延迟、码率、百分比、倒计时启用 tabular figures）。
 */
fun TextStyle.tabular(): TextStyle = copy(fontFeatureSettings = "tnum")

/**
 * 延迟圆点三色分级（严格对齐 docs/ui-contract.json thresholds: <30ms 绿 / 30–79ms 黄 / >=80ms 红）。
 */
fun latencyTierColor(rttMs: Long, palette: PlayfastPalette): Color = when {
    rttMs < 0L -> palette.muted
    rttMs < 30L -> palette.success
    rttMs < 80L -> palette.caution
    else -> palette.dangerInk
}

fun glassLatencyTierColor(rttMs: Long, glass: PlayfastGlassTokens): Color = when {
    rttMs < 0L -> glass.faint
    rttMs < 30L -> glass.ok
    rttMs < 80L -> glass.warn
    else -> glass.err
}

// Legacy aliases retained for compatibility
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

private fun buildColorScheme(p: PlayfastPalette, g: PlayfastGlassTokens) = if (p.isDark) {
    darkColorScheme(
        primary = p.accent,
        onPrimary = p.onAccent,
        secondary = p.success,
        onSecondary = g.onSecondary,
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
        onSecondary = g.onSecondary,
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

private fun buildTypography(g: PlayfastGlassTokens) = Typography(
    headlineSmall = TextStyle(
        fontSize = g.type.subPageTitle,
        fontWeight = FontWeight.Bold,
        letterSpacing = (-0.3).sp,
        color = g.ink,
    ),
    titleMedium = TextStyle(
        fontSize = g.type.accountTitle,
        fontWeight = FontWeight.SemiBold,
        color = g.ink,
    ),
    bodyMedium = TextStyle(
        fontSize = g.type.rowTitle,
        color = g.ink,
    ),
    bodySmall = TextStyle(
        fontSize = g.type.label,
        color = g.muted,
    ),
    labelMedium = TextStyle(
        fontSize = g.type.label,
        fontWeight = FontWeight.Medium,
        fontFamily = FontFamily.Monospace,
        fontFeatureSettings = "tnum",
        color = g.ink,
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
    val glass = if (isDark) DarkGlassTokens else LightGlassTokens
    CompositionLocalProvider(
        LocalPlayfastPalette provides palette,
        LocalPlayfastGlass provides glass,
    ) {
        MaterialTheme(
            colorScheme = buildColorScheme(palette, glass),
            typography = buildTypography(glass),
            content = content,
        )
    }
}
