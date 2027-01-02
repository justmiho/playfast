package com.playfast.android.ui.components

import android.graphics.BlurMaskFilter
import android.graphics.ColorMatrix
import android.graphics.ColorMatrixColorFilter
import android.graphics.Paint
import android.graphics.Shader
import android.os.Build
import androidx.annotation.RequiresApi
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
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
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
import androidx.compose.ui.graphics.RenderEffect
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.asAndroidPath
import androidx.compose.ui.graphics.asComposeRenderEffect
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.layer.GraphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.PlayfastGlassTokens

/**
 * 远控会话实时毛玻璃背景采样上下文（docs/design-system.md §2 方案 1）：
 * - API 31+ 下，由 `SessionScreen` 将 `TextureView` 视频层录制到 `blurredLayer`
 *   （GPU `BlurEffect(44dp)` + `ColorMatrix` 饱和度 `1.85` + 乘法亮度 `0.68`），
 *   各浮层按自身屏幕坐标偏移实时采样并叠加极薄纯白折射高光，零脏底色、零乳白雾面；
 * - API < 31 或无采样源时，自动回退纯净极夜高不透明底色 `overlayFallbackA/B`。
 */
@Immutable
data class SessionBackdropState(
    val blurredLayer: GraphicsLayer?,
    val sourceRootOffset: Offset = Offset.Zero,
    val frameTick: Int = 0,
)

val LocalSessionBackdrop = compositionLocalOf<SessionBackdropState?> { null }

@RequiresApi(Build.VERSION_CODES.S)
fun buildNdFrostedRenderEffect(
    blurPx: Float,
    saturate: Float,
    brightness: Float,
): RenderEffect {
    val safeBlur = blurPx.coerceAtLeast(1f)
    val blurEffect = android.graphics.RenderEffect.createBlurEffect(
        safeBlur,
        safeBlur,
        Shader.TileMode.CLAMP,
    )
    val satMatrix = ColorMatrix().apply { setSaturation(saturate) }
    val scaleMatrix = ColorMatrix().apply { setScale(brightness, brightness, brightness, 1f) }
    val combined = ColorMatrix().apply { setConcat(scaleMatrix, satMatrix) }
    val colorEffect = android.graphics.RenderEffect.createColorFilterEffect(
        ColorMatrixColorFilter(combined),
    )
    // outer(inner(src)) -> 先高斯模糊消除文字边缘，再提饱和并乘法减光压住亮底
    return android.graphics.RenderEffect.createChainEffect(colorEffect, blurEffect).asComposeRenderEffect()
}

fun TextStyle.sessionOverlayShadow(g: PlayfastGlassTokens): TextStyle = copy(
    shadow = Shadow(
        color = g.overlayTextShadow,
        offset = Offset(0f, 2f),
        blurRadius = 4f,
    ),
)

/**
 * 会话内液态毛玻璃修饰器（严格执行 docs/design-system.md §2 方案 1）：
 * - 外部绘制柔和环境落影与可选状态呼吸光环；
 * - 内部裁剪轮廓后优先采样实时 GPU 乘法减光模糊纹理 `LocalSessionBackdrop`；
 * - 叠加极薄纯白折射渐变（`overlayA -> overlayB` / `crystalA -> crystalB`）与 1dp 斜向高光描边。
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
    val backdrop = LocalSessionBackdrop.current
    val blurredLayer = backdrop?.blurredLayer
    val hasLiveBlur = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && blurredLayer != null
    var posInRoot by remember { mutableStateOf(Offset.Zero) }

    val baseBrush = when {
        tintOverride != null -> Brush.linearGradient(listOf(tintOverride, tintOverride))
        !hasLiveBlur -> Brush.linearGradient(
            colors = listOf(g.overlayFallbackA, g.overlayFallbackB),
            start = Offset.Zero,
            end = Offset.Infinite,
        )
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
    val smokeColor = if (hasLiveBlur && crystal && tintOverride == null) g.crSmoke else Color.Transparent
    val rimBrush = borderBrush ?: Brush.linearGradient(
        colors = listOf(g.rimA, g.rimB, g.rimC),
        start = Offset.Zero,
        end = Offset(200f, 400f),
    )

    this
        .onGloballyPositioned { coords ->
            posInRoot = coords.positionInRoot()
        }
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
            val shadowColor = g.shadowTint.copy(alpha = shadowAlpha).toArgb()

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
        .then(
            if (hasLiveBlur) {
                val activeBackdrop = checkNotNull(backdrop)
                val activeBlurredLayer = checkNotNull(blurredLayer)
                Modifier.drawBehind {
                    // 读取 frameTick 以随视频帧更新触发重绘，零重组开销
                    val tick = activeBackdrop.frameTick
                    if (tick >= 0) {
                        val dx = activeBackdrop.sourceRootOffset.x - posInRoot.x
                        val dy = activeBackdrop.sourceRootOffset.y - posInRoot.y
                        translate(left = dx, top = dy) {
                            drawLayer(activeBlurredLayer)
                        }
                    }
                }
            } else {
                Modifier
            },
        )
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
            style = TextStyle(
                fontSize = g.type.label,
                fontWeight = FontWeight.SemiBold,
            ).sessionOverlayShadow(g),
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
        accentHighlight -> g.activeHighlightInk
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
            style = TextStyle(
                fontSize = g.type.caption,
                fontWeight = FontWeight.SemiBold,
            ).sessionOverlayShadow(g),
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
    val bgColor = if (active) g.sessionPillActiveBg else g.sessionPillIdleBg
    val borderColor = if (active) g.sessionPillActiveBorder else g.sessionPillIdleBorder
    val textColor = if (active) g.onAccent else g.sessionInk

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
            style = TextStyle(
                fontSize = g.type.micro,
                fontWeight = FontWeight.SemiBold,
                fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
            ).sessionOverlayShadow(g),
            maxLines = 1,
        )
    }
}
