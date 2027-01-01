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
 * 桌面端与 Android 端基础 Design Tokens（严格对齐 docs/ui-contract.json -> tokens）。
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

/**
 * 液态玻璃圆角规范（唯一真源：docs/ui-contract.json -> liquid_glass.radii_dp）。
 */
@Immutable
data class PlayfastRadii(
    val pill: Dp = 999.dp,
    val sheet: Dp = 40.dp,
    val cardLg: Dp = 28.dp,
    val glass: Dp = 26.dp,
    val card: Dp = 24.dp,
    val cardSm: Dp = 22.dp,
    val dialog: Dp = 28.dp,
    val menu: Dp = 18.dp,
    val banner: Dp = 16.dp,
    val input: Dp = 15.dp,
    val task: Dp = 14.dp,
    val tile: Dp = 13.dp,
    val option: Dp = 12.dp,
    val glyphSm: Dp = 11.dp,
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

/**
 * C 方案液态玻璃设计令牌（严格 1:1 对齐 docs/ui-contract.json -> liquid_glass 与 playfast_c_full_prototype.html）。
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
    val field: Color,
    val fieldFocus: Color,
    val rimA: Color,
    val rimB: Color,
    val rimC: Color,
    val hi: Color,
    val accent: Color,
    val accent2: Color,
    val onAccent: Color,
    val ok: Color,
    val warn: Color,
    val err: Color,
    val errFill: Color,
    val info: Color,
    val hair: Color,
    val ring: Color,
    val scrim: Color,
    val menuBg: Color,
    val crA: Color,
    val crB: Color,
    val crSmoke: Color,
    val crInk: Color,
    val blobOpacity: Float,
    val blobs: List<WallpaperBlobSpec>,
    // Session overlay colors (overlay mode: zero blur over HWC SurfaceView)
    val sessionOrbA: Color,
    val sessionOrbB: Color,
    val sessionPanelA: Color,
    val sessionPanelB: Color,
    val sessionInk: Color,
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
    val lockBarA: Color,
    val lockBarB: Color,
    val lockBarInk: Color,
    val goalCyan: Color,
    val goalAmber: Color,
    val slowBrainTint: Color,
    val avatarStart: Color,
    val avatarEnd: Color,
    val radii: PlayfastRadii = PlayfastRadii(),
    val type: PlayfastTypeScale = PlayfastTypeScale(),
)

val DarkGlassTokens = PlayfastGlassTokens(
    isDark = DarkLiquidGlassPalette.isDark,
    page = DarkLiquidGlassPalette.page,
    wall = DarkLiquidGlassPalette.wall,
    ink = DarkLiquidGlassPalette.ink,
    muted = DarkLiquidGlassPalette.muted,
    faint = DarkLiquidGlassPalette.faint,
    g1 = DarkLiquidGlassPalette.g1,
    g2 = DarkLiquidGlassPalette.g2,
    gs1 = DarkLiquidGlassPalette.gs1,
    gs2 = DarkLiquidGlassPalette.gs2,
    field = DarkLiquidGlassPalette.field,
    fieldFocus = DarkLiquidGlassPalette.fieldFocus,
    rimA = DarkLiquidGlassPalette.rimA,
    rimB = DarkLiquidGlassPalette.rimB,
    rimC = DarkLiquidGlassPalette.rimC,
    hi = DarkLiquidGlassPalette.hi,
    accent = DarkLiquidGlassPalette.accent,
    accent2 = DarkLiquidGlassPalette.accent2,
    onAccent = DarkLiquidGlassPalette.onAccent,
    ok = DarkLiquidGlassPalette.ok,
    warn = DarkLiquidGlassPalette.warn,
    err = DarkLiquidGlassPalette.err,
    errFill = DarkLiquidGlassPalette.errFill,
    info = DarkLiquidGlassPalette.info,
    hair = DarkLiquidGlassPalette.hair,
    ring = DarkLiquidGlassPalette.ring,
    scrim = DarkLiquidGlassPalette.scrim,
    menuBg = DarkLiquidGlassPalette.menuBg,
    crA = DarkLiquidGlassPalette.crystalA,
    crB = DarkLiquidGlassPalette.crystalB,
    crSmoke = DarkLiquidGlassPalette.crystalSmoke,
    crInk = DarkLiquidGlassPalette.crystalInk,
    blobOpacity = 0.78f,
    blobs = listOf(
        WallpaperBlobSpec(0.34f, 1.12f, 620f, Color(0xFF1A3270), 22000),
        WallpaperBlobSpec(0.80f, -0.10f, 620f, Color(0xFF1A2466), 19000),
        WallpaperBlobSpec(1.04f, 0.96f, 560f, Color(0xFF0B4F5A), 21000),
        WallpaperBlobSpec(0.52f, 0.40f, 320f, Color(0xFF231F5C), 16000),
    ),
    sessionOrbA = DarkLiquidGlassPalette.overlayA,
    sessionOrbB = DarkLiquidGlassPalette.overlayB,
    sessionPanelA = DarkLiquidGlassPalette.overlayA,
    sessionPanelB = DarkLiquidGlassPalette.overlayB,
    sessionInk = DarkLiquidGlassPalette.ink,
    sessionTileBg = Color(0x14FFFFFF),
    sessionTileBorder = Color(0x1CFFFFFF),
    sessionTileActiveBg = Color(0x523B8CFF),
    sessionTileActiveBorder = Color(0x9978BEFF),
    sessionTileActiveInk = Color(0xFFD4E9FF),
    sessionTileDangerBg = Color(0x3DEB483E),
    sessionTileDangerBorder = Color(0x73FF7B72),
    sessionTileDangerInk = Color(0xFFFFC2BC),
    sessionChipBg = Color(0x1AFFFFFF),
    sessionChipBorder = Color(0x1FFFFFFF),
    lockBarA = DarkLiquidGlassPalette.lockbarA,
    lockBarB = DarkLiquidGlassPalette.lockbarB,
    lockBarInk = DarkLiquidGlassPalette.lockbarInk,
    goalCyan = Color(0xFF67E8F9),
    goalAmber = Color(0xFFFBBF24),
    slowBrainTint = DarkLiquidGlassPalette.brainPurple,
    avatarStart = Color(0xFF7AA8FF),
    avatarEnd = Color(0xFF6A5CFF),
    radii = PlayfastRadii(
        pill = PfRadii.Pill,
        card = PfRadii.Sc,
        glass = PfRadii.Glass,
        dialog = PfRadii.Dlg,
        menu = PfRadii.Menu,
        banner = PfRadii.Banner,
        input = PfRadii.Input,
        task = PfRadii.Task,
        tile = PfRadii.Gly,
        option = PfRadii.Opt,
        glyphSm = PfRadii.Sm,
    ),
)

val LightGlassTokens = PlayfastGlassTokens(
    isDark = LightLiquidGlassPalette.isDark,
    page = LightLiquidGlassPalette.page,
    wall = LightLiquidGlassPalette.wall,
    ink = LightLiquidGlassPalette.ink,
    muted = LightLiquidGlassPalette.muted,
    faint = LightLiquidGlassPalette.faint,
    g1 = LightLiquidGlassPalette.g1,
    g2 = LightLiquidGlassPalette.g2,
    gs1 = LightLiquidGlassPalette.gs1,
    gs2 = LightLiquidGlassPalette.gs2,
    field = LightLiquidGlassPalette.field,
    fieldFocus = LightLiquidGlassPalette.fieldFocus,
    rimA = LightLiquidGlassPalette.rimA,
    rimB = LightLiquidGlassPalette.rimB,
    rimC = LightLiquidGlassPalette.rimC,
    hi = LightLiquidGlassPalette.hi,
    accent = LightLiquidGlassPalette.accent,
    accent2 = LightLiquidGlassPalette.accent2,
    onAccent = LightLiquidGlassPalette.onAccent,
    ok = LightLiquidGlassPalette.ok,
    warn = LightLiquidGlassPalette.warn,
    err = LightLiquidGlassPalette.err,
    errFill = LightLiquidGlassPalette.errFill,
    info = LightLiquidGlassPalette.info,
    hair = LightLiquidGlassPalette.hair,
    ring = LightLiquidGlassPalette.ring,
    scrim = LightLiquidGlassPalette.scrim,
    menuBg = LightLiquidGlassPalette.menuBg,
    crA = LightLiquidGlassPalette.crystalA,
    crB = LightLiquidGlassPalette.crystalB,
    crSmoke = LightLiquidGlassPalette.crystalSmoke,
    crInk = LightLiquidGlassPalette.crystalInk,
    blobOpacity = 0.50f,
    blobs = listOf(
        WallpaperBlobSpec(0.02f, 0.62f, 620f, Color(0xFF4F5BFF), 22000),
        WallpaperBlobSpec(0.72f, -0.10f, 560f, Color(0xFFC14DFF), 19000),
        WallpaperBlobSpec(0.98f, 0.88f, 500f, Color(0xFFFF8A4C), 21000),
        WallpaperBlobSpec(0.48f, 0.46f, 260f, Color(0xFFFF4D8D), 16000),
    ),
    sessionOrbA = LightLiquidGlassPalette.overlayA,
    sessionOrbB = LightLiquidGlassPalette.overlayB,
    sessionPanelA = LightLiquidGlassPalette.overlayA,
    sessionPanelB = LightLiquidGlassPalette.overlayB,
    sessionInk = LightLiquidGlassPalette.ink,
    sessionTileBg = Color(0x0B000000),
    sessionTileBorder = Color(0x0F000000),
    sessionTileActiveBg = Color(0x290A7AFF),
    sessionTileActiveBorder = Color(0x660A7AFF),
    sessionTileActiveInk = Color(0xFF0A7AFF),
    sessionTileDangerBg = Color(0x1FC6372C),
    sessionTileDangerBorder = Color(0x4DC6372C),
    sessionTileDangerInk = Color(0xFFC6372C),
    sessionChipBg = Color(0x0D000000),
    sessionChipBorder = Color(0x0F000000),
    lockBarA = LightLiquidGlassPalette.lockbarA,
    lockBarB = LightLiquidGlassPalette.lockbarB,
    lockBarInk = LightLiquidGlassPalette.lockbarInk,
    goalCyan = Color(0xFF0284C7),
    goalAmber = Color(0xFFB45309),
    slowBrainTint = LightLiquidGlassPalette.brainPurple,
    avatarStart = Color(0xFF7AA8FF),
    avatarEnd = Color(0xFF6A5CFF),
    radii = PlayfastRadii(
        pill = PfRadii.Pill,
        card = PfRadii.Sc,
        glass = PfRadii.Glass,
        dialog = PfRadii.Dlg,
        menu = PfRadii.Menu,
        banner = PfRadii.Banner,
        input = PfRadii.Input,
        task = PfRadii.Task,
        tile = PfRadii.Gly,
        option = PfRadii.Opt,
        glyphSm = PfRadii.Sm,
    ),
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
            colorScheme = buildColorScheme(palette),
            typography = buildTypography(glass),
            content = content,
        )
    }
}
