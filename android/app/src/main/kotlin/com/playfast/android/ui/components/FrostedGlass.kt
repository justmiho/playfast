package com.playfast.android.ui.components

import android.graphics.BlurMaskFilter
import android.graphics.Paint
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.ClipOp
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Outline
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.asAndroidPath
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.playfast.android.ui.theme.LocalPlayfastGlass

/**
 * 会话内叠加玻璃修饰器（overlay 模式：docs/design-system.md §2 禁止在 HWC SurfaceView 之上执行模糊）：
 * - 使用 ClipOp.Difference 仅在轮廓外部绘制柔化环境阴影与可选外发光光环；
 * - 自动跟随深/浅色主题渲染半透明渐变底色与 160° 高光描边。
 */
fun Modifier.frostedGlass(
    shape: Shape,
    strong: Boolean = false,
    crystal: Boolean = false,
    borderBrush: Brush? = null,
    tintOverride: Color? = null,
    glowColor: Color? = null,
    cornerRadiusDp: Dp = 24.dp,
): Modifier = composed {
    val g = LocalPlayfastGlass.current
    val baseBrush = when {
        tintOverride != null -> Brush.linearGradient(listOf(tintOverride, tintOverride))
        crystal -> Brush.linearGradient(
            colors = listOf(g.crA, g.crB),
            start = Offset.Zero,
            end = Offset.Infinite,
        )
        strong -> Brush.linearGradient(
            colors = listOf(g.sessionPanelA, g.sessionPanelB),
            start = Offset.Zero,
            end = Offset.Infinite,
        )
        else -> Brush.linearGradient(
            colors = listOf(g.sessionOrbA, g.sessionOrbB),
            start = Offset.Zero,
            end = Offset.Infinite,
        )
    }
    val smokeColor = if (crystal && tintOverride == null) g.crSmoke else Color.Transparent
    val rimBrush = borderBrush ?: Brush.linearGradient(
        colors = listOf(g.rimA, g.rimB, g.rimC),
        start = Offset.Zero,
        end = Offset(200f, 400f),
    )

    this
        .drawBehind {
            val outline = shape.createOutline(size, layoutDirection, this)
            val outerPath = Path().apply {
                when (outline) {
                    is Outline.Rectangle -> addRect(outline.rect)
                    is Outline.Rounded -> addRoundRect(outline.roundRect)
                    is Outline.Generic -> addPath(outline.path)
                }
            }
            val shadowBlurPx = if (strong || crystal) 20.dp.toPx() else 14.dp.toPx()
            val shadowOffsetY = if (strong || crystal) 7.dp.toPx() else 5.dp.toPx()
            val shadowAlpha = if (g.isDark) (if (strong) 0.45f else 0.35f) else (if (strong) 0.24f else 0.18f)
            val shadowColor = Color.Black.copy(alpha = shadowAlpha).toArgb()

            runCatching {
                val androidPath = outerPath.asAndroidPath()
                clipPath(outerPath, clipOp = ClipOp.Difference) {
                    drawIntoCanvas { canvas ->
                        val shadowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                            style = Paint.Style.FILL
                            color = shadowColor
                            maskFilter = BlurMaskFilter(shadowBlurPx.coerceAtLeast(1f), BlurMaskFilter.Blur.NORMAL)
                        }
                        canvas.nativeCanvas.save()
                        canvas.nativeCanvas.translate(0f, shadowOffsetY)
                        canvas.nativeCanvas.drawPath(androidPath, shadowPaint)
                        canvas.nativeCanvas.restore()

                        if (glowColor != null) {
                            val haloPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                                style = Paint.Style.STROKE
                                strokeWidth = 10.dp.toPx()
                                color = glowColor.copy(alpha = glowColor.alpha * 0.50f).toArgb()
                                maskFilter = BlurMaskFilter(12.dp.toPx().coerceAtLeast(1f), BlurMaskFilter.Blur.NORMAL)
                            }
                            canvas.nativeCanvas.drawPath(androidPath, haloPaint)

                            val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                                style = Paint.Style.STROKE
                                strokeWidth = 4.dp.toPx()
                                color = glowColor.copy(alpha = (glowColor.alpha * 0.65f).coerceAtMost(0.42f)).toArgb()
                            }
                            canvas.nativeCanvas.drawPath(androidPath, ringPaint)
                        }
                    }
                }
            }
        }
        .clip(shape)
        .then(if (smokeColor != Color.Transparent) Modifier.background(smokeColor) else Modifier)
        .background(baseBrush)
        .border(width = 1.dp, brush = rimBrush, shape = shape)
}

/**
 * 1:1 复刻原型 `.mtile`（4×2 宫格瓷砖，高 40.dp，圆角 13.dp，水平垂直居中）。
 */
@Composable
fun FrostedGridTile(
    label: String,
    iconName: PfIconName,
    active: Boolean = false,
    danger: Boolean = false,
    enabled: Boolean = true,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val tileShape = RoundedCornerShape(g.radii.tile)
    val bgColor = when {
        danger -> g.sessionTileDangerBg
        active -> g.sessionTileActiveBg
        else -> g.sessionTileBg
    }
    val borderColor = when {
        danger -> g.sessionTileDangerBorder
        active -> g.sessionTileActiveBorder
        else -> g.sessionTileBorder
    }
    val contentColor = when {
        danger -> g.sessionTileDangerInk
        active -> g.sessionTileActiveInk
        else -> g.sessionInk
    }

    Row(
        modifier = modifier
            .height(40.dp)
            .alpha(if (enabled) 1f else 0.42f)
            .clip(tileShape)
            .background(bgColor)
            .border(1.dp, borderColor, tileShape)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterHorizontally),
    ) {
        PfIcon(
            name = iconName,
            tint = contentColor,
            size = 15.dp,
        )
        Text(
            text = label,
            color = contentColor,
            fontSize = g.type.label,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/**
 * 1:1 复刻原型 `.mchip`（会话菜单快捷芯片，高 28.dp，胶囊圆角）。
 */
@Composable
fun FrostedSessionChip(
    label: String,
    active: Boolean = false,
    accentHighlight: Boolean = false,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(g.radii.pill)
    val bg = if (active) g.sessionTileActiveBg else g.sessionChipBg
    val border = if (active) g.sessionTileActiveBorder else g.sessionChipBorder
    val ink = when {
        accentHighlight -> if (g.isDark) Color(0xFF8FC0FF) else g.accent
        active -> g.sessionTileActiveInk
        else -> g.sessionInk
    }

    Box(
        modifier = modifier
            .height(28.dp)
            .clip(shape)
            .background(bg)
            .border(1.dp, border, shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 11.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = ink,
            fontSize = g.type.caption,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
        )
    }
}

/**
 * 1:1 复刻原型 `.kp`（悬浮软键盘独立修饰键胶囊，高 28.dp，最小宽 34.dp）。
 */
@Composable
fun FrostedKeyPill(
    label: String,
    active: Boolean = false,
    monospace: Boolean = true,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val pillShape = RoundedCornerShape(g.radii.pill)
    val bgColor = if (active) Color(0xD10A84FF) else Color(0xA81E222E)
    val borderColor = if (active) Color(0xB38CC8FF) else Color(0x29FFFFFF)
    val textColor = if (active) Color.White else Color(0xFFF5F7FB)

    Box(
        modifier = modifier
            .height(28.dp)
            .widthIn(min = 34.dp)
            .clip(pillShape)
            .background(bgColor)
            .border(1.dp, borderColor, pillShape)
            .clickable(onClick = onClick)
            .padding(horizontal = 9.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = textColor,
            fontSize = g.type.micro,
            fontWeight = FontWeight.SemiBold,
            fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
            maxLines = 1,
        )
    }
}
