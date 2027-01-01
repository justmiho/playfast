package com.playfast.android.ui.components

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Fill
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.playfast.android.ui.theme.LocalPlayfastGlass

enum class PfIconName {
    COPY,
    EYE_OFF,
    EYE,
    REFRESH,
    EDIT,
    GEAR,
    SLIDERS,
    USER,
    WIN,
    APPLE,
    ANDROID,
    IOS,
    ARROW,
    PLUS,
    SEARCH,
    MONITOR,
    KEY,
    CHECK,
    CHEV,
    CHEV_DOWN,
    BACK,
    GRID,
    LINK,
    PLAY,
    KBD,
    GLOBE,
    SPARK,
    INFO,
    SHIELD,
    HOME,
    X,
    LOCK,
    MIC,
    STOP,
    SEND,
    HISTORY,
    TARGET,
    TRASH,
    MORE,
    VOL,
    MUTE,
    FULL,
    ONE,
    ROUTE,
    FILE,
    PRIVACY,
    CMD,
    LOGOUT,
    EXT,
    MAIL,
    WARN,
    ALERT,
    BRAIN,
    BOLT,
    WIFI,
    PAUSE,
    CLIP_UP,
    CLIP_DOWN,
    TOUCH,
    PAD,
    UNDO,
    RES,
    CHIP,
    GAUGE,
}

private fun parseSvg(d: String): Path = PathParser().parsePathString(d).toPath()

private object PfIconPaths {
    val copy = parseSvg("M5 15V6.5A2.5 2.5 0 0 1 7.5 4H15")
    val eyeOff = parseSvg(
        "M3 3l18 18 M10.6 5.1A10 10 0 0 1 12 5c5 0 9 4.5 10 7-.4 1-1.2 2.3-2.4 3.5" +
            "M6.2 6.2C4.2 7.6 2.7 9.7 2 12c1 2.5 5 7 10 7 1.9 0 3.6-.6 5.1-1.5 M9.9 9.9a3 3 0 0 0 4.2 4.2",
    )
    val eye = parseSvg("M2 12c1-2.5 5-7 10-7s9 4.5 10 7c-1 2.5-5 7-10 7S3 14.5 2 12z")
    val refresh = parseSvg("M20 11a8 8 0 0 0-14.9-3.5M4 4v4h4 M4 13a8 8 0 0 0 14.9 3.5M20 20v-4h-4")
    val edit = parseSvg("M4 20h4L19 9l-4-4L4 16v4z")
    val gear = parseSvg(
        "M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 " +
            "1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.7 1.7 0 0 0-1.1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1" +
            "a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1.1 1.7 1.7 0 0 0-.3-1.8l-.1-.1" +
            "a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 0 1.8.3H9a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 " +
            "1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8V9a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1" +
            "a1.7 1.7 0 0 0-1.5 1z",
    )
    val sliders = parseSvg("M4 7h10M18 7h2M4 17h4M12 17h8")
    val userArc = parseSvg("M4 21a8 8 0 0 1 16 0")
    val win = parseSvg("M3 5.6 10.4 4.6v7H3zM11.6 4.4 21 3v8.6h-9.4zM3 12.6h7.4v7L3 18.6zM11.6 12.6H21V21l-9.4-1.3z")
    val apple = parseSvg(
        "M16.4 12.6c0-2.3 1.9-3.4 2-3.5-1.1-1.6-2.8-1.8-3.4-1.8-1.4-.1-2.8.9-3.5.9s-1.8-.8-3-.8" +
            "C6.9 7.4 5.4 8.3 4.6 9.8c-1.7 2.9-.4 7.2 1.2 9.6.8 1.2 1.7 2.4 2.9 2.4 1.2-.1 1.6-.8 3-.8s1.8.8 3 .8" +
            "c1.3 0 2.1-1.2 2.8-2.4.9-1.3 1.3-2.6 1.3-2.7-.1 0-2.4-.9-2.4-4.1z" +
            "M14.2 5.6c.6-.8 1.1-1.8 1-2.9-.9 0-2.1.6-2.7 1.4-.6.7-1.1 1.8-1 2.8 1 .1 2.1-.5 2.7-1.3z",
    )
    val android = parseSvg("M3.5 17.8A8.5 8.0 0 0 1 20.5 17.8Z M7.9 10.8L5.8 7.1 M16.1 10.8L18.2 7.1")
    val ios = parseSvg(
        "M8.8 2.5H15.2A2.6 2.6 0 0 1 17.8 5.1V18.9A2.6 2.6 0 0 1 15.2 21.5H8.8A2.6 2.6 0 0 1 6.2 18.9V5.1A2.6 2.6 0 0 1 8.8 2.5Z" +
            " M10.4 5.6H13.6 M10.0 18.4H14.0",
    )
    val arrow = parseSvg("M5 12h14M13 6l6 6-6 6")
    val plus = parseSvg("M12 5v14M5 12h14")
    val searchTail = parseSvg("M20 20l-4-4")
    val monitorStand = parseSvg("M8 20h8M12 16v4")
    val keyTail = parseSvg("M11 12l9-9M17 6l3 3")
    val check = parseSvg("M5 12.5l4.5 4.5L19 7.5")
    val chev = parseSvg("M9 6l6 6-6 6")
    val chevDown = parseSvg("M6 9l6 6 6-6")
    val back = parseSvg("M15 6l-6 6 6 6")
    val link = parseSvg(
        "M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1" +
            " M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1",
    )
    val play = parseSvg("M8 5.5v13a1 1 0 0 0 1.5.9l10.5-6.5a1 1 0 0 0 0-1.8L9.5 4.6A1 1 0 0 0 8 5.5z")
    val kbdSpace = parseSvg("M7 14h10")
    val globeLines = parseSvg("M3 12h18M12 3a14 14 0 0 1 0 18M12 3a14 14 0 0 0 0 18")
    val spark = parseSvg("M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8z M19 16l.7 2 2 .7-2 .7-.7 2-.7-2-2-.7 2-.7z")
    val infoStem = parseSvg("M12 11v5")
    val shield = parseSvg("M12 3l8 3v6c0 4.5-3.4 8.3-8 9-4.6-.7-8-4.5-8-9V6z M8.5 12l2.5 2.5 4.5-5")
    val home = parseSvg("M4 11l8-7 8 7v8a1.5 1.5 0 0 1-1.5 1.5H14v-6h-4v6H5.5A1.5 1.5 0 0 1 4 19z")
    val x = parseSvg("M6 6l12 12M18 6L6 18")
    val lockShackle = parseSvg("M8 10.5V7.5a4 4 0 0 1 8 0v3")
    val micStand = parseSvg("M5 11a7 7 0 0 0 14 0M12 18v3")
    val send = parseSvg("M12 19V5M6 11l6-6 6 6")
    val history = parseSvg("M3 12a9 9 0 1 0 3-6.7L3 8 M3 3v5h5M12 7v5l3 2")
    val trash = parseSvg("M4 7h16M10 11v6M14 11v6M6 7l1 12.5A1.5 1.5 0 0 0 8.5 21h7a1.5 1.5 0 0 0 1.5-1.5L18 7M9 7V4.5h6V7")
    val vol = parseSvg("M4 9.5h3.5L12 5v14l-4.5-4.5H4z M16 9a4 4 0 0 1 0 6M18.5 6.5a7.5 7.5 0 0 1 0 11")
    val mute = parseSvg("M4 9.5h3.5L12 5v14l-4.5-4.5H4z M16 9.5l5 5M21 9.5l-5 5")
    val full = parseSvg("M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5")
    val oneDigits = parseSvg("M9 10v5M15 10v5")
    val route = parseSvg("M8.5 18H15a3.5 3.5 0 0 0 0-7H9a3.5 3.5 0 0 1 0-7h6.5")
    val file = parseSvg("M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8z M14 3v5h5M12 11v6M9 14l3 3 3-3")
    val cmd = parseSvg("M9 6a3 3 0 1 0-3 3h12a3 3 0 1 0-3-3v12a3 3 0 1 0 3-3H6a3 3 0 1 0 3 3z")
    val logout = parseSvg("M15 4h3a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-3M10 16l-4-4 4-4M6 12h10")
    val ext = parseSvg("M14 4h6v6M20 4l-9 9M18 14v4a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h4")
    val mailFlap = parseSvg("M4 7l8 6 8-6")
    val warnTri = parseSvg("M12 4l9.5 16.5h-19z M12 10v4.5")
    val alertStem = parseSvg("M12 7.5v5.5")
    val brain = parseSvg(
        "M9 4a3 3 0 0 0-3 3 3 3 0 0 0-2 5 3 3 0 0 0 2 5 3 3 0 0 0 6 1V6a2 2 0 0 0-3-2z" +
            "M15 4a3 3 0 0 1 3 3 3 3 0 0 1 2 5 3 3 0 0 1-2 5 3 3 0 0 1-6 1",
    )
    val bolt = parseSvg("M13 3L5 13.5h6L10 21l8-10.5h-6z")
    val wifi = parseSvg("M2 8.5a15 15 0 0 1 20 0M5 12a10 10 0 0 1 14 0M8.5 15.5a5 5 0 0 1 7 0")
    val pause = parseSvg("M9 6v12M15 6v12")
    val clipUp = parseSvg("M12 4v10M8 10l4 4 4-4")
    val clipDown = parseSvg("M12 14V4M8 8l4-4 4 4")
    val touch = parseSvg(
        "M9 11V5.5a1.5 1.5 0 0 1 3 0V11M12 10.5V9a1.5 1.5 0 0 1 3 0v2" +
            "M15 10.5a1.5 1.5 0 0 1 3 0V15a6 6 0 0 1-6 6h-1a6 6 0 0 1-5-2.7L3.6 14.6a1.5 1.5 0 0 1 2.4-1.8L9 15.5",
    )
    val padSplit = parseSvg("M4 14h16M12 14v6.5")
    val undo = parseSvg("M9 14L4 9l5-5 M4 9h10a6 6 0 0 1 0 12h-3")
    val resArrows = parseSvg("M8 9.5h3M8 9.5v3M16 13.5h-3M16 13.5v-3")
    val chipPins = parseSvg("M9 2.5V6M15 2.5V6M9 18v3.5M15 18v3.5M2.5 9H6M2.5 15H6M18 9h3.5M18 15h3.5")
    val gauge = parseSvg("M4 17a8 8 0 1 1 16 0 M12 17l4-6")
}

private fun DrawScope.strokeRect24(x: Float, y: Float, w: Float, h: Float, rx: Float, color: Color, stroke: Stroke) {
    drawRoundRect(
        color = color,
        topLeft = Offset(x, y),
        size = Size(w, h),
        cornerRadius = CornerRadius(rx, rx),
        style = stroke,
    )
}

/**
 * 1:1 复刻 playfast_c_full_prototype.html `const P = {...}` 全部 24×24 SVG 图标（1.8px 圆角线宽）。
 */
@Composable
fun PfIcon(
    name: PfIconName,
    tint: Color,
    size: Dp = 18.dp,
    modifier: Modifier = Modifier,
) {
    Canvas(modifier = modifier.size(size)) {
        val factor = minOf(this.size.width, this.size.height) / 24f
        val stroke = Stroke(width = 1.8f, cap = StrokeCap.Round, join = StrokeJoin.Round)
        scale(scaleX = factor, scaleY = factor, pivot = Offset.Zero) {
            when (name) {
                PfIconName.COPY -> {
                    strokeRect24(9f, 9f, 11f, 11f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.copy, tint, style = stroke)
                }
                PfIconName.EYE_OFF -> drawPath(PfIconPaths.eyeOff, tint, style = stroke)
                PfIconName.EYE -> {
                    drawPath(PfIconPaths.eye, tint, style = stroke)
                    drawCircle(tint, radius = 3f, center = Offset(12f, 12f), style = stroke)
                }
                PfIconName.REFRESH -> drawPath(PfIconPaths.refresh, tint, style = stroke)
                PfIconName.EDIT -> drawPath(PfIconPaths.edit, tint, style = stroke)
                PfIconName.GEAR -> {
                    drawCircle(tint, radius = 3f, center = Offset(12f, 12f), style = stroke)
                    drawPath(PfIconPaths.gear, tint, style = stroke)
                }
                PfIconName.SLIDERS -> {
                    drawPath(PfIconPaths.sliders, tint, style = stroke)
                    drawCircle(tint, radius = 2f, center = Offset(16f, 7f), style = stroke)
                    drawCircle(tint, radius = 2f, center = Offset(10f, 17f), style = stroke)
                }
                PfIconName.USER -> {
                    drawCircle(tint, radius = 4f, center = Offset(12f, 8f), style = stroke)
                    drawPath(PfIconPaths.userArc, tint, style = stroke)
                }
                PfIconName.WIN -> drawPath(PfIconPaths.win, tint, style = Fill)
                PfIconName.APPLE -> drawPath(PfIconPaths.apple, tint, style = Fill)
                PfIconName.ANDROID -> {
                    drawPath(PfIconPaths.android, tint, style = stroke)
                    drawCircle(tint, radius = 1.0f, center = Offset(8.8f, 14.5f), style = Fill)
                    drawCircle(tint, radius = 1.0f, center = Offset(15.2f, 14.5f), style = Fill)
                }
                PfIconName.IOS -> drawPath(PfIconPaths.ios, tint, style = stroke)
                PfIconName.ARROW -> drawPath(PfIconPaths.arrow, tint, style = stroke)
                PfIconName.PLUS -> drawPath(PfIconPaths.plus, tint, style = stroke)
                PfIconName.SEARCH -> {
                    drawCircle(tint, radius = 7f, center = Offset(11f, 11f), style = stroke)
                    drawPath(PfIconPaths.searchTail, tint, style = stroke)
                }
                PfIconName.MONITOR -> {
                    strokeRect24(3f, 4f, 18f, 12f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.monitorStand, tint, style = stroke)
                }
                PfIconName.KEY -> {
                    drawCircle(tint, radius = 4f, center = Offset(8f, 15f), style = stroke)
                    drawPath(PfIconPaths.keyTail, tint, style = stroke)
                }
                PfIconName.CHECK -> drawPath(PfIconPaths.check, tint, style = stroke)
                PfIconName.CHEV -> drawPath(PfIconPaths.chev, tint, style = stroke)
                PfIconName.CHEV_DOWN -> drawPath(PfIconPaths.chevDown, tint, style = stroke)
                PfIconName.BACK -> drawPath(PfIconPaths.back, tint, style = stroke)
                PfIconName.GRID -> {
                    strokeRect24(3.5f, 3.5f, 7f, 7f, 2f, tint, stroke)
                    strokeRect24(13.5f, 3.5f, 7f, 7f, 2f, tint, stroke)
                    strokeRect24(3.5f, 13.5f, 7f, 7f, 2f, tint, stroke)
                    strokeRect24(13.5f, 13.5f, 7f, 7f, 2f, tint, stroke)
                }
                PfIconName.LINK -> drawPath(PfIconPaths.link, tint, style = stroke)
                PfIconName.PLAY -> drawPath(PfIconPaths.play, tint, style = Fill)
                PfIconName.KBD -> {
                    strokeRect24(2.5f, 6f, 19f, 12f, 2.5f, tint, stroke)
                    for (cx in listOf(6f, 10f, 14f, 18f)) {
                        drawCircle(tint, radius = 0.9f, center = Offset(cx, 10f), style = Fill)
                    }
                    drawPath(PfIconPaths.kbdSpace, tint, style = stroke)
                }
                PfIconName.GLOBE -> {
                    drawCircle(tint, radius = 9f, center = Offset(12f, 12f), style = stroke)
                    drawPath(PfIconPaths.globeLines, tint, style = stroke)
                }
                PfIconName.SPARK -> drawPath(PfIconPaths.spark, tint, style = stroke)
                PfIconName.INFO -> {
                    drawCircle(tint, radius = 9f, center = Offset(12f, 12f), style = stroke)
                    drawPath(PfIconPaths.infoStem, tint, style = stroke)
                    drawCircle(tint, radius = 1.0f, center = Offset(12f, 8f), style = Fill)
                }
                PfIconName.SHIELD -> drawPath(PfIconPaths.shield, tint, style = stroke)
                PfIconName.HOME -> drawPath(PfIconPaths.home, tint, style = stroke)
                PfIconName.X -> drawPath(PfIconPaths.x, tint, style = stroke)
                PfIconName.LOCK -> {
                    strokeRect24(5f, 10.5f, 14f, 10f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.lockShackle, tint, style = stroke)
                }
                PfIconName.MIC -> {
                    strokeRect24(9f, 3f, 6f, 11f, 3f, tint, stroke)
                    drawPath(PfIconPaths.micStand, tint, style = stroke)
                }
                PfIconName.STOP -> {
                    drawRoundRect(
                        color = tint,
                        topLeft = Offset(6.5f, 6.5f),
                        size = Size(11f, 11f),
                        cornerRadius = CornerRadius(2.5f, 2.5f),
                        style = Fill,
                    )
                }
                PfIconName.SEND -> drawPath(PfIconPaths.send, tint, style = stroke)
                PfIconName.HISTORY -> drawPath(PfIconPaths.history, tint, style = stroke)
                PfIconName.TARGET -> {
                    drawCircle(tint, radius = 9f, center = Offset(12f, 12f), style = stroke)
                    drawCircle(tint, radius = 5f, center = Offset(12f, 12f), style = stroke)
                    drawCircle(tint, radius = 1.2f, center = Offset(12f, 12f), style = Fill)
                }
                PfIconName.TRASH -> drawPath(PfIconPaths.trash, tint, style = stroke)
                PfIconName.MORE -> {
                    drawCircle(tint, radius = 1.4f, center = Offset(5f, 12f), style = Fill)
                    drawCircle(tint, radius = 1.4f, center = Offset(12f, 12f), style = Fill)
                    drawCircle(tint, radius = 1.4f, center = Offset(19f, 12f), style = Fill)
                }
                PfIconName.VOL -> drawPath(PfIconPaths.vol, tint, style = stroke)
                PfIconName.MUTE -> drawPath(PfIconPaths.mute, tint, style = stroke)
                PfIconName.FULL -> drawPath(PfIconPaths.full, tint, style = stroke)
                PfIconName.ONE -> {
                    strokeRect24(3.5f, 5f, 17f, 14f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.oneDigits, tint, style = stroke)
                    drawCircle(tint, radius = 0.85f, center = Offset(12f, 11f), style = Fill)
                    drawCircle(tint, radius = 0.85f, center = Offset(12f, 14f), style = Fill)
                }
                PfIconName.ROUTE -> {
                    drawCircle(tint, radius = 2.5f, center = Offset(6f, 18f), style = stroke)
                    drawCircle(tint, radius = 2.5f, center = Offset(18f, 6f), style = stroke)
                    drawPath(PfIconPaths.route, tint, style = stroke)
                }
                PfIconName.FILE -> drawPath(PfIconPaths.file, tint, style = stroke)
                PfIconName.PRIVACY -> {
                    drawRoundRect(
                        color = tint.copy(alpha = tint.alpha * 0.25f),
                        topLeft = Offset(3f, 4f),
                        size = Size(18f, 12f),
                        cornerRadius = CornerRadius(2.5f, 2.5f),
                        style = Fill,
                    )
                    strokeRect24(3f, 4f, 18f, 12f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.monitorStand, tint, style = stroke)
                }
                PfIconName.CMD -> drawPath(PfIconPaths.cmd, tint, style = stroke)
                PfIconName.LOGOUT -> drawPath(PfIconPaths.logout, tint, style = stroke)
                PfIconName.EXT -> drawPath(PfIconPaths.ext, tint, style = stroke)
                PfIconName.MAIL -> {
                    strokeRect24(3f, 5f, 18f, 14f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.mailFlap, tint, style = stroke)
                }
                PfIconName.WARN -> {
                    drawPath(PfIconPaths.warnTri, tint, style = stroke)
                    drawCircle(tint, radius = 1.0f, center = Offset(12f, 17.5f), style = Fill)
                }
                PfIconName.ALERT -> {
                    drawCircle(tint, radius = 9f, center = Offset(12f, 12f), style = stroke)
                    drawPath(PfIconPaths.alertStem, tint, style = stroke)
                    drawCircle(tint, radius = 1.0f, center = Offset(12f, 16.5f), style = Fill)
                }
                PfIconName.BRAIN -> drawPath(PfIconPaths.brain, tint, style = stroke)
                PfIconName.BOLT -> drawPath(PfIconPaths.bolt, tint, style = stroke)
                PfIconName.WIFI -> {
                    drawPath(PfIconPaths.wifi, tint, style = stroke)
                    drawCircle(tint, radius = 1.2f, center = Offset(12f, 19f), style = Fill)
                }
                PfIconName.PAUSE -> drawPath(PfIconPaths.pause, tint, style = stroke)
                PfIconName.CLIP_UP -> {
                    drawPath(PfIconPaths.clipUp, tint, style = stroke)
                    strokeRect24(4f, 16f, 16f, 4f, 1.5f, tint, stroke)
                }
                PfIconName.CLIP_DOWN -> {
                    drawPath(PfIconPaths.clipDown, tint, style = stroke)
                    strokeRect24(4f, 16f, 16f, 4f, 1.5f, tint, stroke)
                }
                PfIconName.TOUCH -> drawPath(PfIconPaths.touch, tint, style = stroke)
                PfIconName.PAD -> {
                    strokeRect24(4f, 3.5f, 16f, 17f, 3f, tint, stroke)
                    drawPath(PfIconPaths.padSplit, tint, style = stroke)
                }
                PfIconName.UNDO -> drawPath(PfIconPaths.undo, tint, style = stroke)
                PfIconName.RES -> {
                    strokeRect24(3f, 5f, 18f, 13f, 2.5f, tint, stroke)
                    drawPath(PfIconPaths.resArrows, tint, style = stroke)
                }
                PfIconName.CHIP -> {
                    strokeRect24(6f, 6f, 12f, 12f, 2f, tint, stroke)
                    drawPath(PfIconPaths.chipPins, tint, style = stroke)
                }
                PfIconName.GAUGE -> drawPath(PfIconPaths.gauge, tint, style = stroke)
            }
        }
    }
}

@Composable
fun PfPlatformIcon(
    platform: String,
    tint: Color,
    size: Dp = 18.dp,
    modifier: Modifier = Modifier,
) {
    val iconName = remember(platform) {
        when (normalizePlatformKey(platform)) {
            "windows" -> PfIconName.WIN
            "macos" -> PfIconName.APPLE
            "android" -> PfIconName.ANDROID
            "ios" -> PfIconName.IOS
            else -> PfIconName.MONITOR
        }
    }
    PfIcon(name = iconName, tint = tint, size = size, modifier = modifier)
}

/**
 * 1:1 复刻原型 `.mark` 渐变圆角方块图标（含白色播放三角与顶部高光）。
 */
@Composable
fun PfBrandMark(
    size: Dp = 48.dp,
    cornerRadius: Dp = 15.dp,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(cornerRadius)
    Box(
        modifier = modifier
            .size(size)
            .clip(shape)
            .background(
                Brush.linearGradient(
                    colors = listOf(Color(0xFF6CBCFF), g.accent, g.accent2),
                    start = Offset.Zero,
                    end = Offset.Infinite,
                ),
            )
            .border(
                width = 1.dp,
                brush = Brush.verticalGradient(
                    listOf(Color.White.copy(alpha = 0.55f), Color.White.copy(alpha = 0.12f)),
                ),
                shape = shape,
            ),
    ) {
        Canvas(modifier = Modifier.matchParentSize()) {
            val w = this.size.width
            val h = this.size.height
            val tri = Path().apply {
                moveTo(w * 0.386f, h * 0.273f)
                lineTo(w * 0.750f, h * 0.500f)
                lineTo(w * 0.386f, h * 0.727f)
                close()
            }
            drawPath(tri, color = Color.White, style = Fill)
        }
    }
}
