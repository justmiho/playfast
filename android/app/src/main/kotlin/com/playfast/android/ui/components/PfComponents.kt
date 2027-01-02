package com.playfast.android.ui.components

import android.graphics.BlurMaskFilter
import android.graphics.Paint
import android.os.Build
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.ClipOp
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Outline
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.asAndroidPath
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.OffsetMapping
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.TransformedText
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Popup
import androidx.compose.ui.window.PopupProperties
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.PfMobileTabBarTokens
import com.playfast.android.ui.theme.ThemeMode
import com.playfast.android.ui.theme.tabular

enum class PfSemanticKind {
    NEUTRAL,
    OK,
    WARN,
    ERR,
    ACCENT,
    INFO,
}

enum class PfButtonSize {
    REGULAR,
    SMALL,
    MINI,
}

/**
 * API 31+ 纯 UI 背景实时模糊（docs/design-system.md §2 backdrop 模式；严禁用于 SurfaceView 视频层）。
 */
fun Modifier.pfBackdropBlur(blurred: Boolean, radius: Dp = 12.dp): Modifier =
    if (blurred && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        this.blur(radius)
    } else {
        this
    }

/**
 * 四层材质模型 — 第一层：壁纸层（Wallpaper，含 4 枚低饱和/粉彩漂移光斑与 2 枚装饰光环）。
 */
@Composable
fun PfWallpaper(
    scaleFactor: Float = 0.62f,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val transition = rememberInfiniteTransition(label = "pfWallDrift")
    val phase by transition.animateFloat(
        initialValue = 0f,
        targetValue = 1f,
        animationSpec = infiniteRepeatable(
            animation = tween(18000, easing = FastOutSlowInEasing),
            repeatMode = RepeatMode.Reverse,
        ),
        label = "pfWallPhase",
    )

    Canvas(modifier = modifier.fillMaxSize().background(g.wall)) {
        val w = size.width
        val h = size.height
        g.blobs.forEachIndexed { idx, spec ->
            val dir = if (idx % 2 == 0) 1f else -1f
            val driftX = (phase - 0.5f) * 0.06f * w * dir
            val driftY = (phase - 0.5f) * 0.05f * h * -dir
            val cx = w * spec.xFraction + driftX
            val cy = h * spec.yFraction + driftY
            val radiusPx = ((spec.baseDiameterDp * scaleFactor) * 0.72f).dp.toPx().coerceAtLeast(80f)
            drawCircle(
                brush = Brush.radialGradient(
                    colors = listOf(
                        spec.color.copy(alpha = g.blobOpacity),
                        spec.color.copy(alpha = g.blobOpacity * 0.42f),
                        Color.Transparent,
                    ),
                    center = Offset(cx, cy),
                    radius = radiusPx,
                ),
                radius = radiusPx,
                center = Offset(cx, cy),
            )
        }
        val ringStroke = Stroke(width = 1.5.dp.toPx())
        drawCircle(
            color = g.ring,
            radius = ((220f * scaleFactor) * 0.5f).dp.toPx(),
            center = Offset(w * 0.66f, h * 0.70f),
            style = ringStroke,
        )
        drawCircle(
            color = g.ring,
            radius = ((140f * scaleFactor) * 0.5f).dp.toPx(),
            center = Offset(w * 0.88f, h * 0.20f),
            style = ringStroke,
        )
    }
}

/**
 * 四层材质模型 — 第二/三层：玻璃面板 (`glass` / `glass.strong` / `glass.menu-g`)。
 */
fun Modifier.pfGlass(
    shape: Shape,
    strong: Boolean = false,
    menuSurface: Boolean = false,
    glowColor: Color? = null,
): Modifier = composed {
    val g = LocalPlayfastGlass.current
    val fillBrush = when {
        menuSurface -> Brush.linearGradient(
            colors = listOf(lerp(g.menuBg, g.menuA, 0.14f), lerp(g.menuBg, g.menuB, 0.05f)),
            start = Offset.Zero,
            end = Offset(300f, 520f),
        )
        strong -> Brush.linearGradient(
            colors = listOf(g.gs1, g.gs2),
            start = Offset.Zero,
            end = Offset(400f, 700f),
        )
        else -> Brush.linearGradient(
            colors = listOf(g.g1, g.g2),
            start = Offset.Zero,
            end = Offset(400f, 700f),
        )
    }
    val rimBrush = Brush.linearGradient(
        0.0f to g.rimA,
        0.35f to g.rimB,
        0.65f to g.rimB,
        1.0f to g.rimC,
        start = Offset.Zero,
        end = Offset(300f, 600f),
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
            val shadowOffsetY = if (strong) 10.dp.toPx() else 7.dp.toPx()
            val shadowAlpha = if (g.isDark) (if (strong) 0.46f else 0.34f) else (if (strong) 0.18f else 0.12f)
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
                            val glowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                                style = Paint.Style.STROKE
                                strokeWidth = 14.dp.toPx()
                                color = glowColor.copy(alpha = 0.34f).toArgb()
                                maskFilter = BlurMaskFilter(18.dp.toPx(), BlurMaskFilter.Blur.NORMAL)
                            }
                            canvas.nativeCanvas.drawPath(androidPath, glowPaint)
                        }
                    }
                }
            }
        }
        .clip(shape)
        .background(fillBrush)
        .drawBehind {
            // Top-left radial specular sheen (.glass::after — 方案 1 深色模式 sheen alpha = 0，零乳白雾面)
            if (!menuSurface && g.sheen.alpha > 0.001f) {
                val r = maxOf(size.width, size.height) * 0.85f
                if (r > 1f) {
                    drawCircle(
                        brush = Brush.radialGradient(
                            colors = listOf(g.sheen, Color.Transparent),
                            center = Offset(size.width * 0.18f, 0f),
                            radius = r,
                        ),
                        radius = r,
                        center = Offset(size.width * 0.18f, 0f),
                    )
                }
            }
        }
        .border(width = 1.dp, brush = rimBrush, shape = shape)
}

/**
 * 四层材质模型 — 第四层：内嵌容器 (`inset` / `.input` / `.input.focus` / `.input.bad`)。
 */
fun Modifier.pfInset(
    shape: Shape,
    focused: Boolean = false,
    error: Boolean = false,
    disabled: Boolean = false,
): Modifier = composed {
    val g = LocalPlayfastGlass.current
    val bg = if (focused) g.fieldFocus else g.field
    val ringColor = when {
        error -> g.err
        focused -> g.accent
        else -> null
    }
    val borderColor = when {
        error -> g.err.copy(alpha = 0.78f)
        focused -> g.accent.copy(alpha = 0.72f)
        else -> g.hair
    }
    val borderW = if (error || focused) 1.5.dp else 1.dp

    this
        .alpha(if (disabled) 0.50f else 1f)
        .then(
            if (ringColor != null) {
                Modifier.drawBehind {
                    val outline = shape.createOutline(size, layoutDirection, this)
                    val p = Path().apply {
                        when (outline) {
                            is Outline.Rectangle -> addRect(outline.rect)
                            is Outline.Rounded -> addRoundRect(outline.roundRect)
                            is Outline.Generic -> addPath(outline.path)
                        }
                    }
                    clipPath(p, clipOp = ClipOp.Difference) {
                        drawPath(
                            path = p,
                            color = ringColor.copy(alpha = 0.18f),
                            style = Stroke(width = 8.dp.toPx()),
                        )
                    }
                }
            } else {
                Modifier
            },
        )
        .clip(shape)
        .background(bg)
        .border(borderW, borderColor, shape)
}

/**
 * 主强调色实心按钮（`.cta` / `.cta.danger` / `.cta.sm` / `.cta.mini` / `.cta.wide` / `.cta.dis`）。
 */
@Composable
fun PfCtaButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    size: PfButtonSize = PfButtonSize.REGULAR,
    danger: Boolean = false,
    enabled: Boolean = true,
    busy: Boolean = false,
    fullWidth: Boolean = false,
    leadingIcon: PfIconName? = null,
    trailingIcon: PfIconName? = null,
) {
    val g = LocalPlayfastGlass.current
    val interactionSource = remember { MutableInteractionSource() }
    val pressed by interactionSource.collectIsPressedAsState()
    val scale by animateFloatAsState(
        targetValue = if (pressed && enabled && !busy) 0.97f else 1f,
        animationSpec = spring(stiffness = Spring.StiffnessMediumLow),
        label = "ctaScale",
    )

    val heightDp = when (size) {
        PfButtonSize.REGULAR -> 48.dp
        PfButtonSize.SMALL -> 36.dp
        PfButtonSize.MINI -> 30.dp
    }
    val hPad = when (size) {
        PfButtonSize.REGULAR -> 26.dp
        PfButtonSize.SMALL -> 16.dp
        PfButtonSize.MINI -> 14.dp
    }
    val fontSz = when (size) {
        PfButtonSize.REGULAR -> g.type.inputText
        PfButtonSize.SMALL -> g.type.panelTitle
        PfButtonSize.MINI -> g.type.meta
    }
    val shape = RoundedCornerShape(g.radii.pill)
    val basePrimary = if (danger) g.errFill else g.accent
    val baseSecondary = if (danger) g.errFill else lerp(g.accent, g.accent2, 0.30f)
    val active = enabled && !busy
    val fillBrush = if (active) {
        Brush.verticalGradient(
            colors = listOf(lerp(basePrimary, Color.White, 0.22f), basePrimary, baseSecondary),
        )
    } else {
        Brush.verticalGradient(
            colors = listOf(g.muted.copy(alpha = 0.28f), g.muted.copy(alpha = 0.22f)),
        )
    }

    Row(
        modifier = modifier
            .then(if (fullWidth) Modifier.fillMaxWidth() else Modifier)
            .height(heightDp)
            .graphicsLayer {
                scaleX = scale
                scaleY = scale
            }
            .alpha(if (active) 1f else if (busy) 0.72f else 0.42f)
            .drawBehind {
                if (active) {
                    val outline = shape.createOutline(this.size, layoutDirection, this)
                    val p = Path().apply {
                        if (outline is Outline.Rounded) addRoundRect(outline.roundRect)
                    }
                    runCatching {
                        clipPath(p, clipOp = ClipOp.Difference) {
                            drawIntoCanvas { canvas ->
                                val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                                    style = Paint.Style.FILL
                                    color = basePrimary.copy(alpha = 0.45f).toArgb()
                                    maskFilter = BlurMaskFilter(14.dp.toPx(), BlurMaskFilter.Blur.NORMAL)
                                }
                                canvas.nativeCanvas.save()
                                canvas.nativeCanvas.translate(0f, 6.dp.toPx())
                                canvas.nativeCanvas.drawPath(p.asAndroidPath(), paint)
                                canvas.nativeCanvas.restore()
                            }
                        }
                    }
                }
            }
            .clip(shape)
            .background(fillBrush)
            .border(
                width = 1.dp,
                brush = Brush.verticalGradient(
                    listOf(Color.White.copy(alpha = if (active) 0.42f else 0.12f), Color.Transparent),
                ),
                shape = shape,
            )
            .clickable(
                interactionSource = interactionSource,
                indication = null,
                enabled = active,
                onClick = onClick,
            )
            .padding(horizontal = hPad),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp, Alignment.CenterHorizontally),
    ) {
        if (busy) {
            PfSpinner(color = g.onAccent, size = 16.dp)
        } else if (leadingIcon != null) {
            PfIcon(
                name = leadingIcon,
                tint = g.onAccent,
                size = if (size == PfButtonSize.MINI) 14.dp else 16.dp,
            )
        }
        Text(
            text = text,
            color = g.onAccent,
            fontSize = fontSz,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
        )
        if (!busy && trailingIcon != null) {
            PfIcon(
                name = trailingIcon,
                tint = g.onAccent,
                size = if (size == PfButtonSize.MINI) 14.dp else 17.dp,
            )
        }
    }
}

/**
 * 玻璃次按钮（`.gbtn` / `.gbtn.sm` / `.gbtn.mini` / `.gbtn.danger` / `.gbtn.wide` / `.gbtn.dis`）。
 */
@Composable
fun PfGlassButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    size: PfButtonSize = PfButtonSize.REGULAR,
    danger: Boolean = false,
    enabled: Boolean = true,
    busy: Boolean = false,
    fullWidth: Boolean = false,
    leadingIcon: PfIconName? = null,
    tabularText: Boolean = false,
) {
    val g = LocalPlayfastGlass.current
    val heightDp = when (size) {
        PfButtonSize.REGULAR -> 48.dp
        PfButtonSize.SMALL -> 36.dp
        PfButtonSize.MINI -> 30.dp
    }
    val hPad = when (size) {
        PfButtonSize.REGULAR -> 22.dp
        PfButtonSize.SMALL -> 15.dp
        PfButtonSize.MINI -> 12.dp
    }
    val fontSz = when (size) {
        PfButtonSize.REGULAR -> g.type.rowTitle
        PfButtonSize.SMALL -> g.type.body
        PfButtonSize.MINI -> g.type.meta
    }
    val shape = RoundedCornerShape(g.radii.pill)
    val contentColor = if (danger) g.err else g.ink
    val active = enabled && !busy

    Row(
        modifier = modifier
            .then(if (fullWidth) Modifier.fillMaxWidth() else Modifier)
            .height(heightDp)
            .alpha(if (active) 1f else 0.42f)
            .pfGlass(shape = shape, strong = false)
            .clickable(enabled = active, onClick = onClick)
            .padding(horizontal = hPad),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(7.dp, Alignment.CenterHorizontally),
    ) {
        if (busy) {
            PfSpinner(color = contentColor, size = 15.dp)
        } else if (leadingIcon != null) {
            PfIcon(
                name = leadingIcon,
                tint = contentColor,
                size = if (size == PfButtonSize.MINI) 13.dp else 15.dp,
            )
        }
        Text(
            text = text,
            style = TextStyle(
                color = contentColor,
                fontSize = fontSz,
                fontWeight = FontWeight.SemiBold,
                fontFeatureSettings = if (tabularText) "tnum" else null,
            ),
            maxLines = 1,
        )
    }
}

/**
 * 圆形图标按钮（`.ib` / `.ib.sm` / `.ib.big` / `.ib.on` / `.ib.glassy`）。
 */
@Composable
fun PfIconButton(
    icon: PfIconName,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    contentDescription: String? = null,
    buttonSize: Dp = 34.dp,
    iconSize: Dp = 18.dp,
    glassy: Boolean = false,
    active: Boolean = false,
    enabled: Boolean = true,
    tintOverride: Color? = null,
) {
    val g = LocalPlayfastGlass.current
    val tint = tintOverride ?: when {
        active -> g.accent
        glassy -> g.ink
        else -> g.muted
    }
    Box(
        modifier = modifier
            .size(buttonSize)
            .alpha(if (enabled) 1f else 0.42f)
            .then(
                when {
                    glassy -> Modifier.pfGlass(CircleShape, strong = false)
                    active -> Modifier
                        .clip(CircleShape)
                        .background(g.accent.copy(alpha = 0.16f))
                    else -> Modifier.clip(CircleShape)
                },
            )
            .clickable(enabled = enabled, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        PfIcon(name = icon, tint = tint, size = iconSize)
    }
}

/**
 * 文本链接按钮（`.link`）。
 */
@Composable
fun PfLinkButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    muted: Boolean = false,
    enabled: Boolean = true,
    trailingIcon: PfIconName? = null,
) {
    val g = LocalPlayfastGlass.current
    val color = if (muted) g.muted else g.accent
    Row(
        modifier = modifier
            .alpha(if (enabled) 1f else 0.45f)
            .clip(RoundedCornerShape(6.dp))
            .clickable(enabled = enabled, onClick = onClick)
            .padding(vertical = 2.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Text(
            text = text,
            color = color,
            fontSize = g.type.meta,
            fontWeight = FontWeight.SemiBold,
        )
        if (trailingIcon != null) {
            PfIcon(name = trailingIcon, tint = color, size = 13.dp)
        }
    }
}

/**
 * 控制码 3 位分组视觉变换（输入纯数字 `612970771` -> 实时渲染 `612 970 771`，光标偏移精确映射）。
 */
class ControlCodeVisualTransformation : VisualTransformation {
    override fun filter(text: AnnotatedString): TransformedText {
        val raw = text.text
        val sb = StringBuilder()
        for (i in raw.indices) {
            if (i > 0 && i % 3 == 0) sb.append(' ')
            sb.append(raw[i])
        }
        val transformed = sb.toString()
        val mapping = object : OffsetMapping {
            override fun originalToTransformed(offset: Int): Int {
                val clamped = offset.coerceIn(0, raw.length)
                if (clamped == 0) return 0
                val spaces = (clamped - 1) / 3
                return (clamped + spaces).coerceAtMost(transformed.length)
            }

            override fun transformedToOriginal(offset: Int): Int {
                val clamped = offset.coerceIn(0, transformed.length)
                var orig = 0
                var i = 0
                while (i < clamped && orig < raw.length) {
                    if (transformed[i] != ' ') orig++
                    i++
                }
                return orig.coerceIn(0, raw.length)
            }
        }
        return TransformedText(AnnotatedString(transformed), mapping)
    }
}

/**
 * 表单字段标签行（`.fld > .fl`）。
 */
@Composable
fun PfFieldLabel(
    label: String,
    modifier: Modifier = Modifier,
    trailing: (@Composable () -> Unit)? = null,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = modifier
            .fillMaxWidth()
            .padding(start = 4.dp, end = 2.dp, bottom = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(
            text = label,
            color = g.muted,
            fontSize = g.type.meta,
            fontWeight = FontWeight.Medium,
        )
        trailing?.invoke()
    }
}

/**
 * 内嵌液态输入框（`.inset.input` — 高 46.dp，圆角 15.dp，支持前导图标、密码眼睛切换、错误红框与等宽数字）。
 */
@Composable
fun PfInput(
    value: String,
    onValueChange: (String) -> Unit,
    placeholder: String,
    modifier: Modifier = Modifier,
    leadingIcon: PfIconName? = null,
    isPassword: Boolean = false,
    passwordVisible: Boolean = false,
    onTogglePasswordVisible: (() -> Unit)? = null,
    isError: Boolean = false,
    enabled: Boolean = true,
    tabularNums: Boolean = false,
    monospace: Boolean = false,
    height: Dp = 46.dp,
    cornerRadius: Dp? = null,
    visualTransformation: VisualTransformation? = null,
    keyboardOptions: KeyboardOptions = KeyboardOptions.Default,
    keyboardActions: KeyboardActions = KeyboardActions.Default,
    focusRequester: FocusRequester? = null,
    trailingContent: (@Composable () -> Unit)? = null,
) {
    val g = LocalPlayfastGlass.current
    val interactionSource = remember { MutableInteractionSource() }
    val focused by interactionSource.collectIsFocusedAsState()
    val shape = RoundedCornerShape(cornerRadius ?: g.radii.input)
    val effTransformation = visualTransformation ?: when {
        isPassword && !passwordVisible -> PasswordVisualTransformation()
        else -> VisualTransformation.None
    }

    Row(
        modifier = modifier
            .height(height)
            .pfInset(shape = shape, focused = focused && enabled, error = isError, disabled = !enabled)
            .padding(horizontal = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        if (leadingIcon != null) {
            PfIcon(name = leadingIcon, tint = g.faint, size = 17.dp)
        }
        Box(
            modifier = Modifier.weight(1f),
            contentAlignment = Alignment.CenterStart,
        ) {
            if (value.isEmpty()) {
                Text(
                    text = placeholder,
                    color = g.faint,
                    fontSize = g.type.inputText,
                    fontWeight = FontWeight.Medium,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            BasicTextField(
                value = value,
                onValueChange = onValueChange,
                enabled = enabled,
                singleLine = true,
                textStyle = TextStyle(
                    color = g.ink,
                    fontSize = if (height < 40.dp) g.type.body else g.type.inputText,
                    fontWeight = FontWeight.Medium,
                    fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
                    fontFeatureSettings = if (tabularNums) "tnum" else null,
                ),
                cursorBrush = SolidColor(g.accent),
                visualTransformation = effTransformation,
                keyboardOptions = keyboardOptions,
                keyboardActions = keyboardActions,
                interactionSource = interactionSource,
                modifier = Modifier
                    .fillMaxWidth()
                    .then(if (focusRequester != null) Modifier.focusRequester(focusRequester) else Modifier),
            )
        }
        if (isPassword && onTogglePasswordVisible != null) {
            PfIconButton(
                icon = if (passwordVisible) PfIconName.EYE else PfIconName.EYE_OFF,
                onClick = onTogglePasswordVisible,
                buttonSize = 28.dp,
                iconSize = 16.dp,
                enabled = enabled,
            )
        }
        trailingContent?.invoke()
    }
}

/**
 * 首页胶囊搜索框（`.glass.m-search` — 高 44.dp，圆角 999.dp）。
 */
@Composable
fun PfSearchBar(
    query: String,
    onQueryChange: (String) -> Unit,
    placeholder: String = "搜索设备",
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(g.radii.pill)
    Row(
        modifier = modifier
            .fillMaxWidth()
            .height(44.dp)
            .pfGlass(shape = shape, strong = false)
            .padding(horizontal = 16.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        PfIcon(name = PfIconName.SEARCH, tint = g.faint, size = 17.dp)
        Box(modifier = Modifier.weight(1f), contentAlignment = Alignment.CenterStart) {
            if (query.isEmpty()) {
                Text(
                    text = placeholder,
                    color = g.faint,
                    fontSize = g.type.inputText,
                    fontWeight = FontWeight.Medium,
                    maxLines = 1,
                )
            }
            BasicTextField(
                value = query,
                onValueChange = onQueryChange,
                singleLine = true,
                textStyle = TextStyle(
                    color = g.ink,
                    fontSize = g.type.inputText,
                    fontWeight = FontWeight.Medium,
                ),
                cursorBrush = SolidColor(g.accent),
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (query.isNotEmpty()) {
            PfIconButton(
                icon = PfIconName.X,
                onClick = { onQueryChange("") },
                buttonSize = 28.dp,
                iconSize = 14.dp,
                contentDescription = "清除搜索",
            )
        }
    }
}

/**
 * 弹性滑动分段控件（`.seg.inset`）。
 */
@Composable
fun PfSegmentedControl(
    options: List<String>,
    selectedIndex: Int,
    onSelect: (Int) -> Unit,
    modifier: Modifier = Modifier,
    minItemWidth: Dp = 72.dp,
) {
    val g = LocalPlayfastGlass.current
    val count = options.size.coerceAtLeast(1)
    val hasSelection = selectedIndex in 0 until count
    val safeIdx = selectedIndex.coerceIn(0, count - 1)
    val outerShape = RoundedCornerShape(g.radii.pill)
    val animIndex by animateFloatAsState(
        targetValue = safeIdx.toFloat(),
        animationSpec = spring(dampingRatio = 0.74f, stiffness = Spring.StiffnessMediumLow),
        label = "segThumb",
    )

    BoxWithConstraints(
        modifier = modifier
            .pfInset(shape = outerShape)
            .padding(3.dp),
    ) {
        val totalMinW = minItemWidth * count
        val itemW = if (maxWidth.value.isFinite() && maxWidth > totalMinW) maxWidth / count else minItemWidth
        if (hasSelection) {
            Box(
                modifier = Modifier
                    .width(itemW)
                    .height(30.dp)
                    .offset(x = itemW * animIndex)
                    .pfGlass(shape = outerShape, strong = true),
            )
        }
        Row {
            options.forEachIndexed { idx, label ->
                val selected = hasSelection && idx == safeIdx
                Box(
                    modifier = Modifier
                        .width(itemW)
                        .height(30.dp)
                        .clip(outerShape)
                        .clickable(
                            interactionSource = remember { MutableInteractionSource() },
                            indication = null,
                        ) { onSelect(idx) },
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        text = label,
                        color = if (selected) g.ink else g.muted,
                        fontSize = g.type.meta,
                        fontWeight = FontWeight.SemiBold,
                        maxLines = 1,
                    )
                }
            }
        }
    }
}

/**
 * 液态胶囊开关（`.sw` — 44×26.dp，20.dp 白色弹性圆球）。
 */
@Composable
fun PfSwitch(
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val g = LocalPlayfastGlass.current
    val knobOffset by animateDpAsState(
        targetValue = if (checked) 21.dp else 3.dp,
        animationSpec = spring(dampingRatio = 0.70f, stiffness = Spring.StiffnessMedium),
        label = "swKnob",
    )
    val shape = RoundedCornerShape(g.radii.pill)

    Box(
        modifier = modifier
            .size(width = 44.dp, height = 26.dp)
            .alpha(if (enabled) 1f else 0.40f)
            .clip(shape)
            .then(
                if (checked) {
                    Modifier.background(
                        Brush.verticalGradient(
                            listOf(lerp(g.accent, Color.White, 0.20f), g.accent),
                        ),
                    )
                } else {
                    Modifier
                        .background(g.field)
                        .border(1.dp, g.hair, shape)
                },
            )
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                enabled = enabled,
            ) { onCheckedChange(!checked) },
    ) {
        Box(
            modifier = Modifier
                .padding(top = 3.dp)
                .offset(x = knobOffset)
                .size(20.dp)
                .clip(CircleShape)
                .background(Color.White),
        )
    }
}

/**
 * 选项胶囊按钮组（`.opts` / `.opt` — 高 34.dp，圆角 12.dp）。
 */
@Composable
fun PfOptionPill(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    height: Dp = 34.dp,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(g.radii.option)
    val bg = if (selected) g.accent.copy(alpha = 0.16f) else g.field
    val borderColor = if (selected) g.accent.copy(alpha = 0.60f) else g.hair
    val borderW = if (selected) 1.5.dp else 1.dp

    Box(
        modifier = modifier
            .height(height)
            .alpha(if (enabled) 1f else 0.45f)
            .clip(shape)
            .background(bg)
            .border(borderW, borderColor, shape)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 14.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = if (selected) g.accent else g.ink,
            fontSize = g.type.meta,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun <T> PfOptionPills(
    items: List<Pair<T, String>>,
    selected: T,
    onSelect: (T) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    trailing: (@Composable () -> Unit)? = null,
) {
    FlowRow(
        modifier = modifier,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        items.forEach { (id, label) ->
            PfOptionPill(
                label = label,
                selected = id == selected,
                enabled = enabled,
                onClick = { onSelect(id) },
            )
        }
        trailing?.invoke()
    }
}

/**
 * 液态玻璃下拉选择框（1:1 复刻原型 `.sel-wrap` / `.sel-btn` / `.sel-pop` / `.sel-opt`）：
 * - docs/design-system.md §3.1：所有 >= 4 项或动态长度列表一律采用单行 `PfSelect` 下拉框。
 */
@Composable
fun <T> PfSelect(
    items: List<Pair<T, String>>,
    selected: T,
    onSelect: (T) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    placeholder: String = "请选择",
    height: Dp = 42.dp,
) {
    val g = LocalPlayfastGlass.current
    val density = LocalDensity.current
    var expanded by remember { mutableStateOf(false) }
    var triggerWidthPx by remember { mutableIntStateOf(0) }
    var triggerHeightPx by remember { mutableIntStateOf(0) }

    val selectedLabel = items.firstOrNull { it.first == selected }?.second
        ?: items.firstOrNull()?.second
        ?: placeholder
    val hasSelection = items.any { it.first == selected } || items.isNotEmpty()
    val btnShape = RoundedCornerShape(g.radii.task)
    val chevronDeg by animateFloatAsState(
        targetValue = if (expanded) 180f else 0f,
        animationSpec = tween(200, easing = FastOutSlowInEasing),
        label = "pfSelectChevron",
    )

    Box(
        modifier = modifier
            .fillMaxWidth()
            .onSizeChanged { sz ->
                triggerWidthPx = sz.width
                triggerHeightPx = sz.height
            },
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(height)
                .pfInset(shape = btnShape, focused = expanded, disabled = !enabled)
                .clickable(enabled = enabled && items.isNotEmpty()) {
                    expanded = !expanded
                }
                .padding(start = 14.dp, end = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Text(
                text = selectedLabel,
                color = if (hasSelection) g.ink else g.faint,
                fontSize = g.type.panelTitle,
                fontWeight = FontWeight.Medium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            PfIcon(
                name = PfIconName.CHEV_DOWN,
                tint = if (expanded) g.accent else g.muted,
                size = 15.dp,
                modifier = Modifier.graphicsLayer { rotationZ = chevronDeg },
            )
        }

        if (expanded && items.isNotEmpty()) {
            val gapPx = with(density) { 6.dp.roundToPx() }
            val popWidthDp = with(density) { triggerWidthPx.toDp() }.coerceAtLeast(180.dp)
            val popShape = RoundedCornerShape(g.radii.banner)
            val optShape = RoundedCornerShape(g.radii.badgeSm)
            Popup(
                alignment = Alignment.TopStart,
                offset = IntOffset(0, triggerHeightPx + gapPx),
                onDismissRequest = { expanded = false },
                properties = PopupProperties(focusable = true),
            ) {
                Column(
                    modifier = Modifier
                        .width(popWidthDp)
                        .heightIn(max = 268.dp)
                        .pfGlass(shape = popShape, strong = true, menuSurface = true)
                        .verticalScroll(rememberScrollState())
                        .padding(6.dp),
                    verticalArrangement = Arrangement.spacedBy(2.dp),
                ) {
                    items.forEach { (value, label) ->
                        val isSelected = value == selected
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .heightIn(min = 35.dp)
                                .clip(optShape)
                                .background(
                                    if (isSelected) g.accent.copy(alpha = 0.13f) else Color.Transparent,
                                )
                                .clickable {
                                    expanded = false
                                    onSelect(value)
                                }
                                .padding(horizontal = 10.dp, vertical = 6.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            Box(
                                modifier = Modifier.size(15.dp),
                                contentAlignment = Alignment.Center,
                            ) {
                                if (isSelected) {
                                    PfIcon(
                                        name = PfIconName.CHECK,
                                        tint = g.accent,
                                        size = 14.dp,
                                    )
                                }
                            }
                            Text(
                                text = label,
                                color = if (isSelected) g.accent else g.ink,
                                fontSize = g.type.body,
                                fontWeight = if (isSelected) FontWeight.SemiBold else FontWeight.Medium,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                                modifier = Modifier.weight(1f),
                            )
                        }
                    }
                }
            }
        }
    }
}

/**
 * 可移除模型标签（`.tag` — 高 28.dp，等宽字体 + 18.dp 圆形关闭钮）。
 */
@Composable
fun PfTagPill(
    text: String,
    onRemove: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(g.radii.pill)
    Row(
        modifier = modifier
            .height(28.dp)
            .pfInset(shape = shape)
            .padding(start = 11.dp, end = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Text(
            text = text,
            color = g.ink,
            fontSize = g.type.label,
            fontWeight = FontWeight.SemiBold,
            fontFamily = FontFamily.Monospace,
            maxLines = 1,
        )
        Box(
            modifier = Modifier
                .size(18.dp)
                .clip(CircleShape)
                .background(g.g1)
                .clickable(onClick = onRemove),
            contentAlignment = Alignment.Center,
        ) {
            PfIcon(name = PfIconName.X, tint = g.muted, size = 10.dp)
        }
    }
}

/**
 * 状态圆点（`.dot` — 7.dp 圆点，带同色柔光外环与可选呼吸动画）。
 */
@Composable
fun PfStatusDot(
    kind: PfSemanticKind = PfSemanticKind.NEUTRAL,
    pulse: Boolean = false,
    size: Dp = 7.dp,
    outlineColor: Color? = null,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val color = when (kind) {
        PfSemanticKind.OK -> g.ok
        PfSemanticKind.WARN -> g.warn
        PfSemanticKind.ERR -> g.err
        PfSemanticKind.ACCENT -> g.accent
        PfSemanticKind.INFO -> g.info
        PfSemanticKind.NEUTRAL -> g.faint
    }
    val pulseAlpha = if (pulse) {
        val tr = rememberInfiniteTransition(label = "dotPulse")
        val a by tr.animateFloat(
            initialValue = 1f,
            targetValue = 0.35f,
            animationSpec = infiniteRepeatable(tween(700), RepeatMode.Reverse),
            label = "dotPulseAlpha",
        )
        a
    } else {
        1f
    }

    Box(
        modifier = modifier
            .size(size)
            .alpha(pulseAlpha)
            .drawBehind {
                if (kind != PfSemanticKind.NEUTRAL && outlineColor == null) {
                    drawCircle(
                        color = color.copy(alpha = 0.22f),
                        radius = this.size.minDimension * 0.5f + 3.dp.toPx(),
                    )
                }
            }
            .clip(CircleShape)
            .background(color)
            .then(
                if (outlineColor != null) Modifier.border(2.dp, outlineColor, CircleShape) else Modifier,
            ),
    )
}

/**
 * 状态徽标胶囊（`.chip` / `.chip.sm`）。
 */
@Composable
fun PfChip(
    text: String,
    kind: PfSemanticKind = PfSemanticKind.NEUTRAL,
    small: Boolean = false,
    showDot: Boolean = false,
    pulseDot: Boolean = false,
    busy: Boolean = false,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(g.radii.pill)
    val heightDp = if (small) 22.dp else 28.dp
    val hPad = if (small) 9.dp else 12.dp
    val fontSz = if (small) g.type.micro else g.type.label

    val fg = when (kind) {
        PfSemanticKind.OK -> g.ok
        PfSemanticKind.WARN -> g.warn
        PfSemanticKind.ERR -> g.err
        PfSemanticKind.ACCENT -> g.accent
        PfSemanticKind.INFO -> g.info
        PfSemanticKind.NEUTRAL -> g.ink
    }
    val bgMod = if (kind == PfSemanticKind.NEUTRAL) {
        Modifier.pfGlass(shape = shape, strong = false)
    } else {
        Modifier
            .clip(shape)
            .background(fg.copy(alpha = 0.14f))
            .border(1.dp, fg.copy(alpha = 0.28f), shape)
    }

    Row(
        modifier = modifier
            .height(heightDp)
            .then(bgMod)
            .padding(horizontal = hPad),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        if (busy) {
            PfSpinner(color = fg, size = 12.dp)
        } else if (showDot) {
            PfStatusDot(kind = kind, pulse = pulseDot)
        }
        Text(
            text = text,
            color = fg,
            fontSize = fontSz,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
        )
    }
}

/**
 * 分组数量徽标（`.count`）。
 */
@Composable
fun PfCountBadge(count: Int, modifier: Modifier = Modifier) {
    val g = LocalPlayfastGlass.current
    Box(
        modifier = modifier
            .widthIn(min = 20.dp)
            .height(18.dp)
            .clip(RoundedCornerShape(g.radii.pill))
            .background(g.g1)
            .padding(horizontal = 6.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = count.toString(),
            style = TextStyle(
                color = g.muted,
                fontSize = g.type.count,
                fontWeight = FontWeight.SemiBold,
            ).tabular(),
        )
    }
}

/**
 * 内联语义横幅（`.banner.warn` / `.banner.err` / `.banner.info` / `.banner.ok`）。
 */
@Composable
fun PfBanner(
    kind: PfSemanticKind,
    icon: PfIconName,
    text: String,
    modifier: Modifier = Modifier,
    trailing: (@Composable () -> Unit)? = null,
) {
    val g = LocalPlayfastGlass.current
    val tone = when (kind) {
        PfSemanticKind.WARN -> g.warn
        PfSemanticKind.ERR -> g.err
        PfSemanticKind.OK -> g.ok
        else -> g.info
    }
    val shape = RoundedCornerShape(g.radii.banner)
    Row(
        modifier = modifier
            .fillMaxWidth()
            .clip(shape)
            .background(tone.copy(alpha = 0.13f))
            .border(1.dp, tone.copy(alpha = 0.30f), shape)
            .padding(start = 14.dp, end = 12.dp, top = 10.dp, bottom = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        PfIcon(name = icon, tint = tone, size = 17.dp)
        Text(
            text = text,
            color = g.ink,
            fontSize = g.type.body,
            modifier = Modifier.weight(1f),
        )
        trailing?.invoke()
    }
}

/**
 * 旋转加载环（`.spin`）。
 */
@Composable
fun PfSpinner(
    color: Color? = null,
    size: Dp = 18.dp,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val c = color ?: g.muted
    val tr = rememberInfiniteTransition(label = "pfSpin")
    val deg by tr.animateFloat(
        initialValue = 0f,
        targetValue = 360f,
        animationSpec = infiniteRepeatable(tween(800, easing = LinearEasing)),
        label = "pfSpinDeg",
    )
    Canvas(modifier = modifier.size(size)) {
        val strokePx = 2.dp.toPx()
        val r = (this.size.minDimension - strokePx) * 0.5f
        drawCircle(color = c.copy(alpha = 0.25f), radius = r, style = Stroke(width = strokePx))
        rotate(degrees = deg) {
            drawArc(
                color = c,
                startAngle = -90f,
                sweepAngle = 90f,
                useCenter = false,
                style = Stroke(width = strokePx, cap = StrokeCap.Round),
            )
        }
    }
}

/**
 * 带流光扫光的液态进度条（`.prog`）。
 */
@Composable
fun PfProgressBar(
    progress: Float,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val clamped = progress.coerceIn(0f, 1f)
    val tr = rememberInfiniteTransition(label = "pfProgSheen")
    val sheenX by tr.animateFloat(
        initialValue = -0.4f,
        targetValue = 1.4f,
        animationSpec = infiniteRepeatable(tween(1600, easing = LinearEasing)),
        label = "pfProgSheenX",
    )
    val shape = RoundedCornerShape(9.dp)

    Box(
        modifier = modifier
            .fillMaxWidth()
            .height(6.dp)
            .pfInset(shape = shape),
    ) {
        if (clamped > 0f) {
            Canvas(
                modifier = Modifier
                    .fillMaxWidth(clamped)
                    .fillMaxHeight()
                    .clip(shape),
            ) {
                drawRect(
                    brush = Brush.horizontalGradient(listOf(g.accent2, g.accent)),
                )
                val bandW = size.width * 0.45f
                val cx = size.width * sheenX
                drawRect(
                    brush = Brush.horizontalGradient(
                        colors = listOf(Color.Transparent, Color.White.copy(alpha = 0.45f), Color.Transparent),
                        startX = cx - bandW,
                        endX = cx + bandW,
                    ),
                )
            }
        }
    }
}

/**
 * 液态渐变滑块（`.slider` — 6.dp 内嵌轨道 + `accent2 -> accent` 填充 + 20.dp 白色滑块）。
 */
@Composable
fun PfSlider(
    value: Float,
    onValueChange: (Float) -> Unit,
    onValueChangeFinished: (() -> Unit)? = null,
    valueRange: ClosedFloatingPointRange<Float> = 0f..1f,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val density = LocalDensity.current
    var widthPx by remember { mutableFloatStateOf(1f) }
    val span = (valueRange.endInclusive - valueRange.start).coerceAtLeast(0.0001f)
    val fraction = ((value - valueRange.start) / span).coerceIn(0f, 1f)

    val updateFromX = { x: Float ->
        val f = (x / widthPx.coerceAtLeast(1f)).coerceIn(0f, 1f)
        onValueChange(valueRange.start + f * span)
    }

    Box(
        modifier = modifier
            .height(24.dp)
            .fillMaxWidth()
            .onSizeChanged { widthPx = it.width.toFloat().coerceAtLeast(1f) }
            .pointerInput(valueRange) {
                detectTapGestures { offset ->
                    updateFromX(offset.x)
                    onValueChangeFinished?.invoke()
                }
            }
            .pointerInput(valueRange) {
                detectHorizontalDragGestures(
                    onDragEnd = { onValueChangeFinished?.invoke() },
                    onDragCancel = { onValueChangeFinished?.invoke() },
                ) { change, _ ->
                    change.consume()
                    updateFromX(change.position.x)
                }
            },
        contentAlignment = Alignment.CenterStart,
    ) {
        val trackShape = RoundedCornerShape(9.dp)
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(6.dp)
                .pfInset(shape = trackShape),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxWidth(fraction)
                    .fillMaxHeight()
                    .clip(trackShape)
                    .background(Brush.horizontalGradient(listOf(g.accent2, g.accent))),
            )
        }
        val knobOffsetDp = with(density) { ((widthPx * fraction) - 10.dp.toPx()).coerceAtLeast(0f).toDp() }
        Box(
            modifier = Modifier
                .offset(x = knobOffsetDp)
                .size(20.dp)
                .clip(CircleShape)
                .background(Color.White)
                .border(1.dp, Color.Black.copy(alpha = 0.12f), CircleShape),
        )
    }
}

/**
 * 账号渐变圆头像（`.pill-av`）。
 */
@Composable
fun PfAvatar(
    letter: String,
    size: Dp = 44.dp,
    inactive: Boolean = false,
    statusDot: PfSemanticKind? = null,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val fill = if (inactive) {
        Brush.linearGradient(listOf(g.muted.copy(alpha = 0.35f), g.muted.copy(alpha = 0.22f)))
    } else {
        Brush.linearGradient(listOf(g.avatarStart, g.avatarEnd))
    }
    Box(modifier = modifier.size(size)) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .clip(CircleShape)
                .background(fill),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                text = letter.take(1).uppercase(),
                color = Color.White.copy(alpha = if (inactive) 0.7f else 1f),
                fontSize = if (size >= 40.dp) g.type.accountTitle else g.type.rowTitle,
                fontWeight = FontWeight.Bold,
            )
        }
        if (statusDot != null) {
            PfStatusDot(
                kind = statusDot,
                size = 9.dp,
                outlineColor = g.wall,
                modifier = Modifier.align(Alignment.BottomEnd),
            )
        }
    }
}

/**
 * 设备平台图标容器（`.gly` — 支持同账号右下角在线/离线状态点与连接中旋转光环 `.conn-ring`）。
 */
@Composable
fun PfDeviceGlyph(
    platform: String,
    boxSize: Dp = 38.dp,
    cornerRadius: Dp = 12.dp,
    iconSize: Dp = 17.dp,
    glassSurface: Boolean = false,
    sameAccount: Boolean = false,
    online: Boolean = false,
    connectingRing: Boolean = false,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val shape = RoundedCornerShape(cornerRadius)
    Box(modifier = modifier.size(boxSize), contentAlignment = Alignment.Center) {
        if (connectingRing) {
            val tr = rememberInfiniteTransition(label = "connRing")
            val deg by tr.animateFloat(
                initialValue = 0f,
                targetValue = 360f,
                animationSpec = infiniteRepeatable(tween(1100, easing = LinearEasing)),
                label = "connRingDeg",
            )
            Canvas(modifier = Modifier.size(boxSize + 18.dp)) {
                val strokePx = 2.2.dp.toPx()
                val rr = (cornerRadius + 7.dp).toPx()
                rotate(deg) {
                    drawRoundRect(
                        brush = Brush.sweepGradient(
                            listOf(
                                Color.Transparent,
                                Color.Transparent,
                                g.accent.copy(alpha = 0.35f),
                                g.accent,
                            ),
                        ),
                        cornerRadius = androidx.compose.ui.geometry.CornerRadius(rr, rr),
                        style = Stroke(width = strokePx),
                    )
                }
            }
        }
        Box(
            modifier = Modifier
                .fillMaxSize()
                .then(
                    if (glassSurface) {
                        Modifier.pfGlass(
                            shape = shape,
                            strong = false,
                            glowColor = g.accent,
                        )
                    } else {
                        Modifier.pfInset(shape = shape)
                    },
                ),
            contentAlignment = Alignment.Center,
        ) {
            PfPlatformIcon(platform = platform, tint = g.ink, size = iconSize)
        }
        if (sameAccount && !glassSurface) {
            PfStatusDot(
                kind = if (online) PfSemanticKind.OK else PfSemanticKind.NEUTRAL,
                size = 9.dp,
                outlineColor = g.wall,
                modifier = Modifier
                    .align(Alignment.BottomEnd)
                    .offset(x = 2.dp, y = 2.dp),
            )
        }
    }
}

/**
 * 移动端底部三 Tab 悬浮纯图标液态胶囊栏（`.glass.tabbar` — 设备 / 连接 / 设置，docs/design-system.md §4 纯图标居中放大 23dp）。
 */
@Composable
fun PfBottomTabBar(
    selectedTab: Int,
    onSelectTab: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val tabs = listOf(
        PfIconName.GRID to "设备",
        PfIconName.LINK to "连接",
        PfIconName.GEAR to "设置",
    )
    val safeTab = selectedTab.coerceIn(0, 2)
    val outerShape = RoundedCornerShape(g.radii.pill)
    val animTab by animateFloatAsState(
        targetValue = safeTab.toFloat(),
        animationSpec = spring(dampingRatio = 0.74f, stiffness = Spring.StiffnessMediumLow),
        label = "tabThumb",
    )
    val barWidth = PfMobileTabBarTokens.Width
    val barHeight = PfMobileTabBarTokens.Height
    val pad = PfMobileTabBarTokens.Padding
    val thumbHeight = barHeight - pad * 2
    val itemWidth = (barWidth - pad * 2) / 3

    Box(
        modifier = modifier
            .navigationBarsPadding()
            .padding(bottom = 14.dp)
            .width(barWidth)
            .height(barHeight)
            .pfGlass(shape = outerShape, strong = false)
            .padding(pad),
    ) {
        Box(
            modifier = Modifier
                .width(itemWidth)
                .height(thumbHeight)
                .offset(x = itemWidth * animTab)
                .pfGlass(shape = outerShape, strong = true),
        )
        Row(modifier = Modifier.fillMaxWidth()) {
            tabs.forEachIndexed { idx, (icon, label) ->
                val selected = idx == safeTab
                val color = if (selected) g.accent else g.muted
                Box(
                    modifier = Modifier
                        .width(itemWidth)
                        .height(thumbHeight)
                        .clip(outerShape)
                        .semantics { contentDescription = label }
                        .clickable(
                            interactionSource = remember { MutableInteractionSource() },
                            indication = null,
                        ) { onSelectTab(idx) },
                    contentAlignment = Alignment.Center,
                ) {
                    PfIcon(name = icon, tint = color, size = PfMobileTabBarTokens.IconSize)
                }
            }
        }
    }
}

/**
 * 底部抽屉面板（`.scrim` + `.glass.strong.sheet` + `.grab`）。
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun PfBottomSheet(
    onDismiss: () -> Unit,
    dismissEnabled: Boolean = true,
    content: @Composable ColumnScope.() -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(g.scrim)
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                enabled = dismissEnabled,
                onClick = onDismiss,
            )
            .navigationBarsPadding()
            .imePadding(),
        contentAlignment = Alignment.BottomCenter,
    ) {
        Column(
            modifier = Modifier
                .padding(horizontal = 8.dp, vertical = 8.dp)
                .widthIn(max = 460.dp)
                .fillMaxWidth()
                .pfGlass(shape = RoundedCornerShape(g.radii.sheet), strong = true)
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    onClick = {},
                )
                .verticalScroll(rememberScrollState())
                .padding(top = 10.dp, start = 20.dp, end = 20.dp, bottom = 26.dp),
        ) {
            Box(
                modifier = Modifier
                    .align(Alignment.CenterHorizontally)
                    .padding(bottom = 14.dp)
                    .size(width = 38.dp, height = 5.dp)
                    .clip(RoundedCornerShape(9.dp))
                    .background(g.faint.copy(alpha = 0.6f)),
            )
            content()
        }
    }
}

/**
 * 液态玻璃模态对话框（竖屏靠底 `.phone .dlg`，横屏居中 `.phone.land .dlg`）。
 */
@Composable
fun PfModalDialog(
    title: String,
    onDismiss: () -> Unit,
    dismissEnabled: Boolean = true,
    centered: Boolean = false,
    maxWidth: Dp = 420.dp,
    subtitle: String = "",
    actions: @Composable RowScope.() -> Unit,
    content: (@Composable ColumnScope.() -> Unit)? = null,
) {
    val g = LocalPlayfastGlass.current
    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(g.scrim)
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                enabled = dismissEnabled,
                onClick = onDismiss,
            )
            .navigationBarsPadding()
            .imePadding(),
        contentAlignment = if (centered) Alignment.Center else Alignment.BottomCenter,
    ) {
        Column(
            modifier = Modifier
                .padding(
                    start = 14.dp,
                    end = 14.dp,
                    bottom = if (centered) 0.dp else 26.dp,
                    top = if (centered) 14.dp else 0.dp,
                )
                .widthIn(max = maxWidth)
                .fillMaxWidth()
                .heightIn(max = if (centered) 350.dp else 640.dp)
                .pfGlass(shape = RoundedCornerShape(g.radii.dialog), strong = true)
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    onClick = {},
                )
                .padding(22.dp),
        ) {
            Text(
                text = title,
                color = g.ink,
                fontSize = g.type.dialogTitle,
                fontWeight = FontWeight.SemiBold,
            )
            if (subtitle.isNotEmpty()) {
                Text(
                    text = subtitle,
                    color = g.muted,
                    fontSize = g.type.body,
                    modifier = Modifier.padding(top = 6.dp),
                )
            }
            if (content != null) {
                Column(
                    modifier = Modifier
                        .weight(1f, fill = false)
                        .verticalScroll(rememberScrollState()),
                ) {
                    content()
                }
            }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = 20.dp),
                horizontalArrangement = Arrangement.spacedBy(10.dp, Alignment.End),
                verticalAlignment = Alignment.CenterVertically,
                content = actions,
            )
        }
    }
}

/**
 * 悬浮玻璃轻提示胶囊（`.glass.toast`）。
 */
@Composable
fun BoxScope.PfFloatingToast(
    text: String,
    icon: PfIconName = PfIconName.INFO,
    iconTint: Color? = null,
    bottomOffset: Dp = 104.dp,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = Modifier
            .align(Alignment.BottomCenter)
            .navigationBarsPadding()
            .padding(bottom = bottomOffset, start = 20.dp, end = 20.dp)
            .height(40.dp)
            .pfGlass(shape = RoundedCornerShape(g.radii.pill), strong = true)
            .padding(start = 13.dp, end = 16.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(9.dp),
    ) {
        PfIcon(name = icon, tint = iconTint ?: g.info, size = 16.dp)
        Text(
            text = text,
            color = g.ink,
            fontSize = g.type.body,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/**
 * 细分割线（`.sep` / `.m-sep`）。
 */
@Composable
fun PfHairline(
    startIndent: Dp = 0.dp,
    endIndent: Dp = 0.dp,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    Box(
        modifier = modifier
            .fillMaxWidth()
            .padding(start = startIndent, end = endIndent)
            .height(1.dp)
            .background(g.hair),
    )
}

/**
 * 设置页分区小标题（`.sc-t` / `.m-sect`）。
 */
@Composable
fun PfSectionTitle(
    title: String,
    count: Int? = null,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = modifier
            .fillMaxWidth()
            .padding(start = 6.dp, end = 6.dp, top = 16.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Text(
            text = title,
            color = g.faint,
            fontSize = g.type.label,
            fontWeight = FontWeight.SemiBold,
        )
        if (count != null) {
            Spacer(Modifier.weight(1f))
            PfCountBadge(count = count)
        }
    }
}

/**
 * 颜色模式三卡可视化选择器（1:1 复刻原型 `themePick()`）。
 */
@Composable
fun PfThemePreviewPicker(
    activeMode: ThemeMode,
    onSelect: (ThemeMode) -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val lightBrush = Brush.linearGradient(
        listOf(g.themeThumbLightA, g.themeThumbLightB, g.themeThumbLightC),
    )
    val darkBrush = Brush.linearGradient(
        listOf(g.themeThumbDarkA, g.themeThumbDarkB, g.themeThumbDarkC),
    )

    Row(
        modifier = modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        ThemeMode.entries.forEach { mode ->
            val selected = mode == activeMode
            val pvShape = RoundedCornerShape(g.radii.banner)
            Column(
                modifier = Modifier
                    .weight(1f)
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                    ) { onSelect(mode) },
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(7.dp),
            ) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(64.dp)
                        .clip(pvShape)
                        .border(
                            width = if (selected) 2.dp else 1.dp,
                            color = if (selected) g.accent else g.hair,
                            shape = pvShape,
                        ),
                ) {
                    when (mode) {
                        ThemeMode.SYSTEM -> {
                            Row(Modifier.fillMaxSize()) {
                                Box(Modifier.weight(1f).fillMaxHeight().background(lightBrush))
                                Box(Modifier.weight(1f).fillMaxHeight().background(darkBrush))
                            }
                        }
                        ThemeMode.LIGHT -> Box(Modifier.fillMaxSize().background(lightBrush))
                        ThemeMode.DARK -> Box(Modifier.fillMaxSize().background(darkBrush))
                    }
                    // Left mini glass sidebar
                    val leftLight = mode != ThemeMode.DARK
                    Box(
                        modifier = Modifier
                            .padding(start = 10.dp, top = 12.dp, bottom = 12.dp)
                            .width(26.dp)
                            .fillMaxHeight()
                            .clip(RoundedCornerShape(6.dp))
                            .background(Color.White.copy(alpha = if (leftLight) 0.55f else 0.10f))
                            .border(
                                1.dp,
                                Color.White.copy(alpha = if (leftLight) 0.60f else 0.18f),
                                RoundedCornerShape(6.dp),
                            ),
                    )
                    // Right mini glass panel
                    val rightDark = mode != ThemeMode.LIGHT
                    Box(
                        modifier = Modifier
                            .padding(start = 42.dp, end = 10.dp, top = 12.dp)
                            .fillMaxWidth()
                            .height(20.dp)
                            .clip(RoundedCornerShape(6.dp))
                            .background(Color.White.copy(alpha = if (rightDark) 0.10f else 0.55f))
                            .border(
                                1.dp,
                                Color.White.copy(alpha = if (rightDark) 0.18f else 0.60f),
                                RoundedCornerShape(6.dp),
                            ),
                    )
                    // Bottom-right accent CTA pill indicator
                    Box(
                        modifier = Modifier
                            .align(Alignment.BottomEnd)
                            .padding(end = 10.dp, bottom = 10.dp)
                            .size(width = 18.dp, height = 6.dp)
                            .clip(RoundedCornerShape(4.dp))
                            .background(g.accent),
                    )
                }
                Text(
                    text = mode.label,
                    color = if (selected) g.accent else g.muted,
                    fontSize = g.type.label,
                    fontWeight = FontWeight.SemiBold,
                    textAlign = TextAlign.Center,
                )
            }
        }
    }
}
