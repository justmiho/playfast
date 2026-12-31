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
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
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
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/**
 * 悬浮圆角毛玻璃修饰器（C3 视觉原语）：
 * - 严格避免 Modifier.shadow() 在半透明底色下方绘制不透明阴影底板导致的发灰发脏；
 * - 使用 ClipOp.Difference 仅在轮廓外部绘制柔化环境阴影与可选外发光光环，保持内部玻璃纯净通透；
 * - 不依赖 Modifier.blur()，避免对下方零拷贝 HWC SurfaceView 产生无效采样或额外拷贝延迟。
 */
fun Modifier.frostedGlass(
    shape: Shape,
    strong: Boolean = false,
    borderBrush: Brush? = null,
    tintOverride: Color? = null,
    glowColor: Color? = null,
    cornerRadiusDp: Dp = 24.dp,
): Modifier = composed {
    val baseTint = tintOverride ?: Color(0xFF121622).copy(alpha = if (strong) 0.62f else 0.44f)
    val sheenBrush = Brush.linearGradient(
        colors = listOf(
            Color.White.copy(alpha = if (strong) 0.20f else 0.18f),
            Color.White.copy(alpha = 0.05f),
            Color.White.copy(alpha = 0.11f),
        ),
        start = Offset.Zero,
        end = Offset.Infinite,
    )
    val rimBrush = borderBrush ?: Brush.linearGradient(
        colors = listOf(
            Color.White.copy(alpha = 0.38f),
            Color.White.copy(alpha = 0.12f),
            Color.White.copy(alpha = 0.24f),
        ),
        start = Offset.Zero,
        end = Offset(0f, Float.POSITIVE_INFINITY),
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
            val shadowBlurPx = if (strong) 22.dp.toPx() else 16.dp.toPx()
            val shadowOffsetY = if (strong) 8.dp.toPx() else 6.dp.toPx()
            val shadowColor = Color.Black.copy(alpha = if (strong) 0.42f else 0.34f).toArgb()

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
                                color = glowColor.copy(alpha = glowColor.alpha * 0.55f).toArgb()
                                maskFilter = BlurMaskFilter(12.dp.toPx().coerceAtLeast(1f), BlurMaskFilter.Blur.NORMAL)
                            }
                            canvas.nativeCanvas.drawPath(androidPath, haloPaint)

                            val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                                style = Paint.Style.STROKE
                                strokeWidth = 3.dp.toPx()
                                color = glowColor.copy(alpha = (glowColor.alpha * 0.72f).coerceAtMost(0.45f)).toArgb()
                            }
                            canvas.nativeCanvas.drawPath(androidPath, ringPaint)
                        }
                    }
                }
            }
        }
        .clip(shape)
        .background(baseTint)
        .background(sheenBrush)
        .border(width = 1.dp, brush = rimBrush, shape = shape)
}

/**
 * C1 网格排布的毛玻璃圆角瓷砖（高 38.dp，圆角 13.dp）。
 */
@Composable
fun FrostedGridTile(
    label: String,
    icon: ImageVector,
    active: Boolean = false,
    danger: Boolean = false,
    enabled: Boolean = true,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val tileShape = RoundedCornerShape(13.dp)
    val bgColor = when {
        danger -> Color(0xFFEB483E).copy(alpha = 0.22f)
        active -> Color(0xFF0A84FF).copy(alpha = 0.30f)
        else -> Color.White.copy(alpha = 0.07f)
    }
    val borderColor = when {
        danger -> Color(0xFFFF7B72).copy(alpha = 0.45f)
        active -> Color(0xFF78BEFF).copy(alpha = 0.62f)
        else -> Color.White.copy(alpha = 0.12f)
    }
    val contentColor = when {
        danger -> Color(0xFFFFB4AE)
        active -> Color(0xFFC2E2FF)
        else -> Color(0xFFF5F7FB)
    }

    Row(
        modifier = modifier
            .height(38.dp)
            .alpha(if (enabled) 1f else 0.46f)
            .clip(tileShape)
            .background(bgColor)
            .border(1.dp, borderColor, tileShape)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(7.dp),
    ) {
        Icon(
            imageVector = icon,
            contentDescription = label,
            tint = contentColor,
            modifier = Modifier.size(15.dp),
        )
        Text(
            text = label,
            color = contentColor,
            fontSize = 12.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/**
 * 悬浮毛玻璃胶囊按键（供软键盘扩展修饰键条与面板内联子选项复用）。
 */
@Composable
fun FrostedKeyPill(
    label: String,
    active: Boolean = false,
    monospace: Boolean = true,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val pillShape = RoundedCornerShape(999.dp)
    val bgColor = if (active) Color(0xFF0A84FF).copy(alpha = 0.78f) else Color.White.copy(alpha = 0.09f)
    val borderColor = if (active) Color(0xFF8CC8FF).copy(alpha = 0.72f) else Color.White.copy(alpha = 0.16f)
    val textColor = if (active) Color.White else Color(0xFFF5F7FB)

    Box(
        modifier = modifier
            .height(28.dp)
            .clip(pillShape)
            .background(bgColor)
            .border(1.dp, borderColor, pillShape)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = textColor,
            fontSize = 11.sp,
            fontWeight = FontWeight.SemiBold,
            fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
            maxLines = 1,
        )
    }
}
