package com.playfast.android.ui.agent

import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.snap
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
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
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.FormatListBulleted
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.DeleteOutline
import androidx.compose.material.icons.filled.Mic
import androidx.compose.material.icons.filled.MicOff
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.agent.AgentUiState
import com.playfast.android.ui.components.frostedGlass
import com.playfast.android.ui.session.ViewportTransform
import com.playfast.android.ui.theme.LocalPlayfastPalette
import kotlin.coroutines.cancellation.CancellationException
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

private fun parseHexColor(hex: String, fallback: Color): Color {
    return runCatching { Color(android.graphics.Color.parseColor(hex)) }.getOrDefault(fallback)
}

/**
 * AI 虚拟光标、点击波纹与画笔圈选叠加层（严格对齐当前缩放/平移后的远端画面矩形）。
 */
@Composable
fun AgentCanvasOverlay(
    agentState: AgentUiState,
    remoteWidth: Int,
    remoteHeight: Int,
    viewport: ViewportTransform,
    nowMs: Long,
    modifier: Modifier = Modifier,
) {
    val palette = LocalPlayfastPalette.current
    if (!agentState.hostAvailable) return
    val hasVisual = agentState.inkItems.isNotEmpty() || agentState.ripples.isNotEmpty() ||
        (agentState.virtualCursorEnabled && agentState.cursorVisible)
    if (!hasVisual) return

    Canvas(modifier = modifier.fillMaxSize()) {
        val rect = viewport.contentRect(size.width, size.height, remoteWidth, remoteHeight)
        val rw = (rect[2] - rect[0]).coerceAtLeast(1f)
        val rh = (rect[3] - rect[1]).coerceAtLeast(1f)

        // 画笔圈选标注
        for (item in agentState.inkItems) {
            val color = parseHexColor(item.colorHex, palette.accent)
            if (item.points.size >= 2) {
                val path = Path()
                val p0 = item.points.first()
                path.moveTo(rect[0] + p0.x * rw, rect[1] + p0.y * rh)
                for (i in 1 until item.points.size) {
                    val p = item.points[i]
                    path.lineTo(rect[0] + p.x * rw, rect[1] + p.y * rh)
                }
                drawPath(
                    path = path,
                    color = color,
                    style = Stroke(width = item.width.coerceIn(2f, 10f), cap = StrokeCap.Round, join = StrokeJoin.Round),
                )
            } else if (item.nx != null && item.ny != null) {
                val cx = rect[0] + item.nx * rw
                val cy = rect[1] + item.ny * rh
                drawCircle(color = color, radius = 26f, center = Offset(cx, cy), style = Stroke(width = 4f))
            }
        }

        // 点击波纹
        for (ripple in agentState.ripples) {
            val progress = ((nowMs - ripple.startedAtMs).toFloat() / 650f).coerceIn(0f, 1f)
            val cx = rect[0] + ripple.nx * rw
            val cy = rect[1] + ripple.ny * rh
            drawCircle(
                color = palette.accent.copy(alpha = (1f - progress) * 0.85f),
                radius = 12f + progress * 46f,
                center = Offset(cx, cy),
                style = Stroke(width = 3.5f),
            )
        }

        // AI 虚拟光标
        if (agentState.virtualCursorEnabled && agentState.cursorVisible) {
            val cx = rect[0] + agentState.cursorNx * rw
            val cy = rect[1] + agentState.cursorNy * rh
            drawCircle(color = palette.accent.copy(alpha = 0.25f), radius = 18f, center = Offset(cx, cy))
            drawCircle(color = palette.accent, radius = 7f, center = Offset(cx, cy))
            drawCircle(color = Color.White, radius = 3f, center = Offset(cx, cy))
        }
    }
}

/**
 * Zone 3: C3 灵动悬浮毛玻璃 AI 圆球 / 原地单行输入胶囊：
 * - 仅在已配置 AI 参数（或被手动展开）时显示；
 * - 圆球全悬浮不贴边，支持 2D 自由拖动；
 * - 长按 >= 260ms 按住持续录音（翠绿光环 + 动态波形），松开发送；
 * - 短按原地平滑舒展为极简单行毛玻璃灵动胶囊。
 */
@Composable
fun AgentFloatingOrbAndCapsule(
    agentState: AgentUiState,
    containerWidthPx: Float,
    containerHeightPx: Float,
    onWillExpand: () -> Unit,
    onToggleExpand: () -> Unit,
    onToggleLive: () -> Unit,
    onStartPushToTalk: () -> Unit,
    onFinishPushToTalk: (cancelled: Boolean) -> Unit,
    onSendText: (String) -> Unit,
    onSetGoal: (text: String, startNow: Boolean) -> Unit,
    onToggleGoalRunning: () -> Unit,
    onClearGoal: () -> Unit,
    onStopActiveTask: () -> Unit,
    onOpenHistory: () -> Unit,
    onInputFocusChanged: (Boolean) -> Unit,
    onUndoPlaybookToast: () -> Unit = {},
    onDismissPlaybookToast: () -> Unit = {},
    modifier: Modifier = Modifier,
) {
    if (!agentState.barVisible || (!agentState.isConfigured && !agentState.barExpanded)) return

    val density = LocalDensity.current
    val haptic = LocalHapticFeedback.current
    val scope = rememberCoroutineScope()

    var prompt by remember { mutableStateOf("") }
    var editingGoal by remember { mutableStateOf(false) }
    var goalDraft by remember { mutableStateOf("") }
    var mainFocused by remember { mutableStateOf(false) }
    var goalFocused by remember { mutableStateOf(false) }
    val focusRequester = remember { FocusRequester() }
    val goalFocusRequester = remember { FocusRequester() }

    LaunchedEffect(agentState.barExpanded) {
        if (!agentState.barExpanded) {
            editingGoal = false
            mainFocused = false
            goalFocused = false
            onInputFocusChanged(false)
        }
    }

    val showGoalBar = editingGoal || agentState.hasGoal

    val orbSizeDp = 46.dp
    val orbSizePx = with(density) { orbSizeDp.toPx() }
    val edgeXGapPx = with(density) { 12.dp.toPx() }
    val edgeYGapPx = with(density) { 14.dp.toPx() }
    val dragThresholdPx = with(density) { 10.dp.toPx() }
    val safeW = containerWidthPx.coerceAtLeast(with(density) { 360.dp.toPx() })
    val safeH = containerHeightPx.coerceAtLeast(with(density) { 240.dp.toPx() })
    val expandedWidthDp = minOf(348.dp, with(density) { safeW.toDp() } - 24.dp).coerceAtLeast(220.dp)
    val expandedWidthPx = with(density) { expandedWidthDp.toPx() }
    val playbookToastHeightDp = if (agentState.hasPlaybookToast) 40.dp else 0.dp
    val expandedHeightPx = with(density) {
        ((if (showGoalBar) 88.dp else 46.dp) + playbookToastHeightDp).toPx()
    }
    val collapsedWidthPx = if (agentState.hasPlaybookToast) expandedWidthPx else orbSizePx
    val collapsedHeightPx = with(density) { (orbSizeDp + playbookToastHeightDp).toPx() }

    var posX by remember { mutableFloatStateOf(with(density) { 18.dp.toPx() }) }
    var posY by remember { mutableFloatStateOf(-1f) }
    var isDragging by remember { mutableStateOf(false) }

    val effectivePosY = if (posY < 0f) safeH * 0.56f else posY
    val activeWidthPx = if (agentState.barExpanded) expandedWidthPx else collapsedWidthPx
    val activeHeightPx = if (agentState.barExpanded) expandedHeightPx else collapsedHeightPx
    val clampedX = posX.coerceIn(edgeXGapPx, maxOf(edgeXGapPx, safeW - activeWidthPx - edgeXGapPx))
    val clampedY = effectivePosY.coerceIn(edgeYGapPx, maxOf(edgeYGapPx, safeH - activeHeightPx - edgeYGapPx))

    val animX by animateFloatAsState(
        targetValue = clampedX,
        animationSpec = if (isDragging) snap() else spring(dampingRatio = 0.85f, stiffness = Spring.StiffnessMediumLow),
        label = "aiOrbX",
    )
    val animY by animateFloatAsState(
        targetValue = clampedY,
        animationSpec = if (isDragging) snap() else spring(dampingRatio = 0.85f, stiffness = Spring.StiffnessMediumLow),
        label = "aiOrbY",
    )
    val renderX = if (isDragging) clampedX else animX
    val renderY = if (isDragging) clampedY else animY

    val currentW by rememberUpdatedState(safeW)
    val currentH by rememberUpdatedState(safeH)
    val currentOnWillExpand by rememberUpdatedState(onWillExpand)
    val currentOnToggleExpand by rememberUpdatedState(onToggleExpand)
    val currentOnStartPtt by rememberUpdatedState(onStartPushToTalk)
    val currentOnFinishPtt by rememberUpdatedState(onFinishPushToTalk)

    val orbScale by animateFloatAsState(
        targetValue = if (agentState.pttRecording) 1.08f else 1f,
        animationSpec = spring(dampingRatio = 0.65f, stiffness = Spring.StiffnessMedium),
        label = "aiOrbScale",
    )

    Box(
        modifier = modifier.offset { IntOffset(renderX.roundToInt(), renderY.roundToInt()) },
    ) {
        Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
            // 自进化经验手册提炼轻提示（在收起悬浮球态与展开胶囊态均可见，支持一键撤销）
            AnimatedVisibility(
                visible = agentState.hasPlaybookToast,
                enter = fadeIn(tween(150)) + scaleIn(initialScale = 0.94f),
                exit = fadeOut(tween(120)) + scaleOut(targetScale = 0.94f),
            ) {
                Row(
                    modifier = Modifier
                        .width(expandedWidthDp)
                        .height(34.dp)
                        .frostedGlass(shape = RoundedCornerShape(999.dp), strong = true)
                        .padding(start = 11.dp, end = 8.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    val scopeLbl = agentState.playbookToastLabel.ifBlank { "全局" }
                    Text(
                        text = "💡 已记住 [$scopeLbl]：${agentState.playbookToastRule}",
                        color = Color(0xFFF5F7FB),
                        fontSize = 11.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f),
                    )
                    Text(
                        text = "撤销",
                        color = Color(0xFF67E8F9),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                        modifier = Modifier
                            .clip(RoundedCornerShape(99.dp))
                            .clickable(onClick = onUndoPlaybookToast)
                            .padding(horizontal = 6.dp, vertical = 2.dp),
                    )
                    Text(
                        text = "✕",
                        color = Color(0xFFF5F7FB).copy(alpha = 0.72f),
                        fontSize = 11.sp,
                        modifier = Modifier
                            .clip(CircleShape)
                            .clickable(onClick = onDismissPlaybookToast)
                            .padding(horizontal = 4.dp, vertical = 2.dp),
                    )
                }
            }

            AnimatedContent(
            targetState = agentState.barExpanded,
            transitionSpec = {
                (fadeIn(tween(180)) + scaleIn(
                    initialScale = 0.48f,
                    transformOrigin = TransformOrigin(0f, 0.5f),
                    animationSpec = spring(dampingRatio = 0.80f, stiffness = Spring.StiffnessMedium),
                )) togetherWith (fadeOut(tween(120)) + scaleOut(
                    targetScale = 0.62f,
                    transformOrigin = TransformOrigin(0f, 0.5f),
                ))
            },
            label = "aiOrbCapsuleMorph",
        ) { expanded ->
            if (!expanded) {
                val labelLc = agentState.statusLabel.trim().lowercase()
                val detailLc = agentState.statusDetail.trim().lowercase()
                val isVoiceAsr = agentState.awaitingVoiceAsr || labelLc == "hearing" || detailLc == "hearing"
                val isThinkingPhase = detailLc in setOf("thinking", "planning", "search") ||
                    labelLc in setOf("thinking", "planning", "search")
                val orbitColors = when {
                    isVoiceAsr -> listOf(Color(0xFF34D399), Color(0xFF38BDF8))
                    isThinkingPhase -> listOf(Color(0xFF0A84FF), Color(0xFF7CC4FF), Color(0xFFA78BFA))
                    else -> listOf(Color(0xFF0A84FF), Color(0xFF22D3EE))
                }
                val orbitDurationMs = when {
                    isVoiceAsr -> 1300
                    isThinkingPhase -> 1400
                    else -> 1000
                }
                val orbitDualArc = agentState.busy && !isVoiceAsr && !isThinkingPhase

                val glowColor = when {
                    agentState.pttRecording -> Color(0xFF5EE69A).copy(alpha = 0.72f)
                    agentState.busy -> null // 由流光彗星轨道接管动态光晕
                    else -> null
                }
                val tintOverride = if (agentState.pttRecording) Color(0xFF0C1C16).copy(alpha = 0.62f) else null
                val borderBrush = when {
                    agentState.pttRecording -> Brush.verticalGradient(
                        listOf(Color(0xFF5EE69A).copy(alpha = 0.90f), Color(0xFF10B981).copy(alpha = 0.55f)),
                    )
                    agentState.busy || agentState.goalState == "done" -> Brush.verticalGradient(
                        listOf(Color.White.copy(alpha = 0.14f), Color.White.copy(alpha = 0.06f)),
                    )
                    else -> null
                }

                Box(
                    modifier = Modifier
                        .size(orbSizeDp)
                        .graphicsLayer {
                            scaleX = orbScale
                            scaleY = orbScale
                        }
                        .pointerInput(Unit) {
                            awaitEachGesture {
                                val down = awaitFirstDown(requireUnconsumed = false)
                                down.consume()
                                if (posY < 0f) {
                                    posY = currentH * 0.56f
                                }
                                val startLocalPos = down.position
                                var totalDx = 0f
                                var totalDy = 0f
                                var maxMove = 0f
                                var isHolding = false
                                var isDraggingNow = false
                                var cancelled = false

                                val holdJob = scope.launch {
                                    delay(260L)
                                    if (!isDraggingNow && maxMove < dragThresholdPx) {
                                        isHolding = true
                                        haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                        currentOnStartPtt()
                                    }
                                }
                                try {
                                    while (true) {
                                        val event = awaitPointerEvent()
                                        val change = event.changes.firstOrNull { it.id == down.id } ?: break
                                        if (!change.pressed) {
                                            change.consume()
                                            break
                                        }
                                        // offset 跟随移动时，使用相对 startLocalPos 的差值避免本地坐标系回跳抖动。
                                        val delta = change.position - startLocalPos
                                        totalDx += delta.x
                                        totalDy += delta.y
                                        maxMove = max(maxMove, hypot(totalDx, totalDy))
                                        if (!isHolding && maxMove >= dragThresholdPx) {
                                            if (!isDraggingNow) {
                                                isDraggingNow = true
                                                isDragging = true
                                                holdJob.cancel()
                                            }
                                            posX = (posX + delta.x).coerceIn(
                                                edgeXGapPx,
                                                maxOf(edgeXGapPx, currentW - orbSizePx - edgeXGapPx),
                                            )
                                            posY = (posY + delta.y).coerceIn(
                                                edgeYGapPx,
                                                maxOf(edgeYGapPx, currentH - orbSizePx - edgeYGapPx),
                                            )
                                            change.consume()
                                        } else if (isHolding) {
                                            change.consume()
                                        }
                                    }
                                } catch (_: CancellationException) {
                                    cancelled = true
                                } finally {
                                    holdJob.cancel()
                                    isDragging = false
                                }

                                if (isHolding) {
                                    currentOnFinishPtt(cancelled)
                                } else if (!isDraggingNow && maxMove < dragThresholdPx && !cancelled) {
                                    currentOnWillExpand()
                                    currentOnToggleExpand()
                                }
                            }
                        }
                        .frostedGlass(
                            shape = CircleShape,
                            strong = agentState.pttRecording,
                            borderBrush = borderBrush,
                            tintOverride = tintOverride,
                            glowColor = glowColor,
                        ),
                    contentAlignment = Alignment.Center,
                ) {
                    if (agentState.goalState == "done" && !agentState.pttRecording) {
                        OrbitingGlowRing(
                            colors = listOf(Color(0xFF34D399), Color(0xFF10B981)),
                            durationMs = 1500,
                            dualArc = true,
                            strokeWidthDp = 2.4f,
                            modifier = Modifier.fillMaxSize(),
                        )
                    } else if (agentState.busy && !agentState.pttRecording) {
                        OrbitingGlowRing(
                            colors = orbitColors,
                            durationMs = orbitDurationMs,
                            dualArc = orbitDualArc,
                            strokeWidthDp = 2.4f,
                            modifier = Modifier.fillMaxSize(),
                        )
                    } else if (agentState.liveOn && !agentState.pttRecording) {
                        BreathingLiveBorder(modifier = Modifier.fillMaxSize())
                    }

                    if (agentState.pttRecording) {
                        RecordingWaveformBars()
                    } else if (agentState.hasGoal) {
                        val goalTint = when (agentState.goalState) {
                            "running" -> Color(0xFF67E8F9)
                            "done" -> Color(0xFF34D399)
                            else -> Color(0xFFFBBF24)
                        }
                        PulsingTargetIcon(
                            color = goalTint,
                            active = agentState.goalRunning,
                            modifier = Modifier.size(19.dp),
                        )
                    } else {
                        PulsingSparkleIcon(
                            tint = if (agentState.busy) orbitColors.first().copy(alpha = 0.98f) else Color.White,
                            active = agentState.busy,
                            modifier = Modifier.size(18.dp),
                            desc = "AI 助手（长按说话，短按展开，可拖动）",
                        )
                    }
                }
            } else {
                val keyboard = LocalSoftwareKeyboardController.current
                DisposableEffect(Unit) {
                    onDispose { onInputFocusChanged(false) }
                }
                LaunchedEffect(editingGoal) {
                    if (editingGoal) {
                        delay(60)
                        runCatching { goalFocusRequester.requestFocus() }
                        keyboard?.show()
                    } else {
                        delay(80)
                        runCatching { focusRequester.requestFocus() }
                        keyboard?.show()
                    }
                }

                val sendAndCollapse = {
                    val txt = prompt.trim()
                    if (txt.isNotEmpty()) {
                        onSendText(txt)
                        prompt = ""
                        onToggleExpand()
                    }
                }
                val commitGoal = { startNow: Boolean ->
                    val cleaned = goalDraft.trim()
                    editingGoal = false
                    goalFocused = false
                    onInputFocusChanged(mainFocused)
                    if (cleaned.isEmpty()) {
                        goalDraft = ""
                        onClearGoal()
                    } else {
                        onSetGoal(cleaned, startNow)
                    }
                }
                val clearAndHideGoal = {
                    editingGoal = false
                    goalDraft = ""
                    goalFocused = false
                    onInputFocusChanged(mainFocused)
                    onClearGoal()
                }
                val handleGoalBtnClick = {
                    if (!editingGoal && !agentState.hasGoal) {
                        goalDraft = ""
                        editingGoal = true
                    } else if (editingGoal && goalDraft.trim().isEmpty() && !agentState.hasGoal) {
                        editingGoal = false
                        goalFocused = false
                        onInputFocusChanged(mainFocused)
                    } else {
                        goalDraft = agentState.goalText
                        editingGoal = true
                    }
                }

                Column(
                    modifier = Modifier.width(expandedWidthDp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    // 方案 A：上层按需浮出的 36.dp 极窄毛玻璃持续目标条
                    AnimatedVisibility(
                        visible = showGoalBar,
                        enter = fadeIn(tween(150)) + scaleIn(initialScale = 0.94f),
                        exit = fadeOut(tween(120)) + scaleOut(targetScale = 0.94f),
                    ) {
                        val goalBorder = if (editingGoal) {
                            Brush.verticalGradient(
                                listOf(Color(0xFF78BEFF).copy(alpha = 0.85f), Color(0xFF0A84FF).copy(alpha = 0.60f)),
                            )
                        } else {
                            null
                        }
                        val goalAccent = when {
                            editingGoal -> Color(0xFF67E8F9)
                            agentState.goalState == "running" -> Color(0xFF67E8F9)
                            agentState.goalState == "done" -> Color(0xFF34D399)
                            else -> Color(0xFF94A3B8)
                        }
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(36.dp)
                                .frostedGlass(
                                    shape = RoundedCornerShape(999.dp),
                                    strong = true,
                                    borderBrush = goalBorder,
                                )
                                .padding(start = 11.dp, end = 6.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            TargetBullseyeIcon(
                                color = goalAccent,
                                modifier = Modifier.size(15.dp),
                            )
                            if (!editingGoal) {
                                val statusText = when (agentState.goalState) {
                                    "running" -> "进行中"
                                    "done" -> "已完成"
                                    else -> "已暂停"
                                }
                                val statusColor = when (agentState.goalState) {
                                    "running" -> Color(0xFF67E8F9)
                                    "done" -> Color(0xFF34D399)
                                    else -> Color(0xFFCBD5E1)
                                }
                                Text(
                                    text = statusText,
                                    color = statusColor,
                                    fontSize = 11.sp,
                                    fontWeight = FontWeight.Medium,
                                )
                                Text(
                                    text = agentState.goalText,
                                    color = Color(0xFFF5F7FB),
                                    fontSize = 12.sp,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier
                                        .weight(1f)
                                        .clickable {
                                            goalDraft = agentState.goalText
                                            editingGoal = true
                                        },
                                )
                                CapsuleMicroIcon(
                                    icon = if (agentState.goalState == "running") Icons.Default.Pause else Icons.Default.PlayArrow,
                                    desc = if (agentState.goalState == "running") "暂停目标" else "继续目标",
                                    tint = if (agentState.goalState == "running") Color(0xFF67E8F9) else Color(0xFFF5F7FB).copy(alpha = 0.85f),
                                    onClick = onToggleGoalRunning,
                                )
                                CapsuleMicroIcon(
                                    icon = Icons.Default.DeleteOutline,
                                    desc = "删除目标",
                                    tint = Color(0xFFF5F7FB).copy(alpha = 0.72f),
                                    onClick = clearAndHideGoal,
                                )
                            } else {
                                Box(
                                    modifier = Modifier.weight(1f),
                                    contentAlignment = Alignment.CenterStart,
                                ) {
                                    if (goalDraft.isEmpty()) {
                                        Text(
                                            text = "输入持续目标，回车开始…",
                                            color = Color(0xFFF0F5FF).copy(alpha = 0.52f),
                                            fontSize = 12.sp,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                    }
                                    BasicTextField(
                                        value = goalDraft,
                                        onValueChange = { goalDraft = it },
                                        singleLine = true,
                                        textStyle = TextStyle(color = Color(0xFFF5F7FB), fontSize = 12.sp),
                                        cursorBrush = SolidColor(Color(0xFF0A84FF)),
                                        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                                        keyboardActions = KeyboardActions(
                                            onSend = { commitGoal(true) },
                                            onDone = { commitGoal(true) },
                                            onGo = { commitGoal(true) },
                                        ),
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .focusRequester(goalFocusRequester)
                                            .onFocusChanged {
                                                goalFocused = it.isFocused
                                                onInputFocusChanged(mainFocused || goalFocused)
                                            }
                                            .onPreviewKeyEvent { ev ->
                                                when {
                                                    ev.type == KeyEventType.KeyDown &&
                                                        (ev.key == Key.Enter || ev.key == Key.NumPadEnter) -> {
                                                        commitGoal(true)
                                                        true
                                                    }
                                                    ev.type == KeyEventType.KeyDown &&
                                                        ev.key == Key.Backspace && goalDraft.isEmpty() -> {
                                                        clearAndHideGoal()
                                                        true
                                                    }
                                                    else -> false
                                                }
                                            },
                                    )
                                }
                                CapsuleMicroIcon(
                                    icon = Icons.Default.PlayArrow,
                                    desc = "开始目标",
                                    tint = Color(0xFF67E8F9),
                                    onClick = { commitGoal(true) },
                                )
                                CapsuleMicroIcon(
                                    icon = Icons.Default.DeleteOutline,
                                    desc = "删除目标",
                                    tint = Color(0xFFF5F7FB).copy(alpha = 0.72f),
                                    onClick = clearAndHideGoal,
                                )
                            }
                        }
                    }

                    // 下层 46.dp 主输入胶囊（已移除 ⚙ 设置图标，原位替换为 🎯 持续目标按钮）
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(46.dp)
                            .frostedGlass(
                                shape = RoundedCornerShape(999.dp),
                                strong = true,
                            )
                            .padding(start = 4.dp, end = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(2.dp),
                    ) {
                        val labelLc = agentState.statusLabel.trim().lowercase()
                        val detailLc = agentState.statusDetail.trim().lowercase()
                        val isVoiceAsr = agentState.awaitingVoiceAsr || labelLc == "hearing" || detailLc == "hearing"
                        val isThinkingPhase = detailLc in setOf("thinking", "planning", "search") ||
                            labelLc in setOf("thinking", "planning", "search")
                        val capOrbitColors = when {
                            agentState.goalState == "done" -> listOf(Color(0xFF34D399), Color(0xFF10B981))
                            isVoiceAsr -> listOf(Color(0xFF34D399), Color(0xFF38BDF8))
                            isThinkingPhase -> listOf(Color(0xFF0A84FF), Color(0xFF7CC4FF), Color(0xFFA78BFA))
                            else -> listOf(Color(0xFF0A84FF), Color(0xFF22D3EE))
                        }
                        val capOrbitDurationMs = when {
                            isVoiceAsr -> 1300
                            isThinkingPhase -> 1400
                            else -> 1000
                        }
                        Box(
                            modifier = Modifier
                                .size(38.dp)
                                .clip(CircleShape)
                                .clickable(onClick = onToggleExpand),
                            contentAlignment = Alignment.Center,
                        ) {
                            if (agentState.busy || agentState.goalState == "done") {
                                OrbitingGlowRing(
                                    colors = capOrbitColors,
                                    durationMs = capOrbitDurationMs,
                                    dualArc = agentState.goalState == "done" || (!isVoiceAsr && !isThinkingPhase),
                                    strokeWidthDp = 2.0f,
                                    modifier = Modifier.size(34.dp),
                                )
                            }
                            if (agentState.hasGoal) {
                                val gTint = when (agentState.goalState) {
                                    "running" -> Color(0xFF67E8F9)
                                    "done" -> Color(0xFF34D399)
                                    else -> Color(0xFFFBBF24)
                                }
                                PulsingTargetIcon(
                                    color = gTint,
                                    active = agentState.goalRunning,
                                    modifier = Modifier.size(18.dp),
                                )
                            } else {
                                PulsingSparkleIcon(
                                    tint = if (agentState.busy) capOrbitColors.first() else Color(0xFF8CC8FF),
                                    active = agentState.busy,
                                    modifier = Modifier.size(18.dp),
                                    desc = "收起 AI 胶囊",
                                )
                            }
                        }

                        Box(
                            modifier = Modifier
                                .weight(1f)
                                .padding(horizontal = 2.dp),
                            contentAlignment = Alignment.CenterStart,
                        ) {
                            if (prompt.isEmpty()) {
                                Text(
                                    text = if (agentState.goalRunning) "输入补充指导，回车注入目标…" else "输入指令，回车发送…",
                                    color = Color(0xFFF0F5FF).copy(alpha = 0.52f),
                                    fontSize = 13.sp,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                            BasicTextField(
                                value = prompt,
                                onValueChange = { prompt = it },
                                singleLine = true,
                                textStyle = TextStyle(color = Color(0xFFF5F7FB), fontSize = 13.sp),
                                cursorBrush = SolidColor(Color(0xFF0A84FF)),
                                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                                keyboardActions = KeyboardActions(
                                    onSend = { sendAndCollapse() },
                                    onDone = { sendAndCollapse() },
                                    onGo = { sendAndCollapse() },
                                ),
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .focusRequester(focusRequester)
                                    .onFocusChanged {
                                        mainFocused = it.isFocused
                                        onInputFocusChanged(mainFocused || goalFocused)
                                    }
                                    .onPreviewKeyEvent { ev ->
                                        if (ev.type == KeyEventType.KeyDown &&
                                            (ev.key == Key.Enter || ev.key == Key.NumPadEnter)
                                        ) {
                                            sendAndCollapse()
                                            true
                                        } else {
                                            false
                                        }
                                    },
                            )
                        }

                        IconButton(
                            onClick = handleGoalBtnClick,
                            modifier = Modifier.size(26.dp),
                        ) {
                            TargetBullseyeIcon(
                                color = if (showGoalBar) Color(0xFF67E8F9) else Color(0xFFF5F7FB).copy(alpha = 0.78f),
                                modifier = Modifier.size(16.dp),
                            )
                        }
                        CapsuleMicroIcon(
                            icon = if (agentState.liveOn) Icons.Default.Mic else Icons.Default.MicOff,
                            desc = "免提语音开关",
                            tint = if (agentState.liveOn) Color(0xFF5EE69A) else Color(0xFFF5F7FB).copy(alpha = 0.78f),
                            onClick = onToggleLive,
                        )
                        CapsuleMicroIcon(
                            icon = Icons.AutoMirrored.Filled.FormatListBulleted,
                            desc = "任务历史",
                            tint = Color(0xFFF5F7FB).copy(alpha = 0.78f),
                            onClick = onOpenHistory,
                        )

                        val showSend = prompt.trim().isNotEmpty() || !agentState.busy
                        if (agentState.busy && prompt.trim().isNotEmpty()) {
                            Box(
                                modifier = Modifier
                                    .padding(start = 2.dp)
                                    .size(30.dp)
                                    .clip(CircleShape)
                                    .background(Color(0xFFCF3D32))
                                    .border(1.dp, Color.White.copy(alpha = 0.24f), CircleShape)
                                    .clickable(onClick = onStopActiveTask),
                                contentAlignment = Alignment.Center,
                            ) {
                                Icon(
                                    imageVector = Icons.Default.Stop,
                                    contentDescription = "急停",
                                    tint = Color.White,
                                    modifier = Modifier.size(16.dp),
                                )
                            }
                        }
                        Box(
                            modifier = Modifier
                                .padding(start = 2.dp)
                                .size(30.dp)
                                .clip(CircleShape)
                                .background(if (showSend) Color(0xFF0A84FF).copy(alpha = 0.90f) else Color(0xFFCF3D32))
                                .border(1.dp, Color.White.copy(alpha = 0.24f), CircleShape)
                                .clickable {
                                    if (showSend) sendAndCollapse() else onStopActiveTask()
                                },
                            contentAlignment = Alignment.Center,
                        ) {
                            Icon(
                                imageVector = if (showSend) Icons.Default.ArrowUpward else Icons.Default.Stop,
                                contentDescription = if (showSend) "发送" else "急停",
                                tint = Color.White,
                                modifier = Modifier.size(16.dp),
                            )
                        }
                    }
                }
            }
        }
        }
    }
}

/**
 * Zone 4: 底部电影级无框描边字幕（1:1 对齐桌面 app/AgentOverlayWindow.qml 角色前缀与三色规范，100% 点击穿透）。
 */
@Composable
fun AgentFloatingSubtitle(
    agentState: AgentUiState,
    modifier: Modifier = Modifier,
) {
    val activeText: String
    val activeRole: String
    val activeSeq: Int
    when {
        agentState.replyText.isNotBlank() -> {
            activeText = agentState.replyText
            activeRole = if (agentState.replyWarning) "warning" else agentState.replyRole.ifBlank { "ai" }
            activeSeq = agentState.replySeq
        }
        agentState.captionText.isNotBlank() -> {
            activeText = agentState.captionText
            activeRole = agentState.captionRole.ifBlank { "ai" }
            activeSeq = agentState.captionSeq
        }
        else -> {
            activeText = ""
            activeRole = "ai"
            activeSeq = 0
        }
    }

    val roleInk = when (activeRole) {
        "warning" -> Color(0xFFFBBF24)
        "user" -> Color(0xFFFFFFFF)
        else -> Color(0xFF67E8F9)
    }
    val rolePrefix = when (activeRole) {
        "warning" -> "⚠ "
        "user" -> "你说："
        else -> "✦ AI："
    }
    val fullText = if (activeText.isNotEmpty()) rolePrefix + activeText else ""

    AnimatedVisibility(
        visible = fullText.isNotEmpty(),
        enter = fadeIn(tween(150)),
        exit = fadeOut(tween(200)),
        modifier = modifier,
    ) {
        val density = LocalDensity.current
        val enterAlpha = remember { Animatable(1f) }
        val enterOffsetY = remember { Animatable(0f) }
        val slidePx = with(density) { 6.dp.toPx() }
        LaunchedEffect(activeRole, activeSeq) {
            enterAlpha.snapTo(0.25f)
            enterOffsetY.snapTo(slidePx)
            launch { enterAlpha.animateTo(1f, tween(160, easing = FastOutSlowInEasing)) }
            launch { enterOffsetY.animateTo(0f, tween(160, easing = FastOutSlowInEasing)) }
        }

        Box(
            modifier = Modifier
                .widthIn(max = 640.dp)
                .graphicsLayer {
                    alpha = enterAlpha.value
                    translationY = enterOffsetY.value
                }
                .padding(horizontal = 18.dp, vertical = 4.dp),
            contentAlignment = Alignment.Center,
        ) {
            // 底层深色电影级圆角描边 + 柔化投影（亮白桌面背景下依然清晰可读）
            Text(
                text = fullText,
                maxLines = 6,
                overflow = TextOverflow.Ellipsis,
                style = TextStyle(
                    color = Color(0xE607090D),
                    fontSize = 15.sp,
                    fontWeight = FontWeight.Medium,
                    lineHeight = 21.sp,
                    textAlign = TextAlign.Center,
                    drawStyle = Stroke(width = 4f, join = StrokeJoin.Round),
                    shadow = Shadow(
                        color = Color(0xAD000000),
                        offset = Offset(0f, 1.5f),
                        blurRadius = 6f,
                    ),
                ),
            )
            // 表层角色色实心字（你说：纯白 / ✦ AI：冰青 / ⚠：琥珀黄）
            Text(
                text = fullText,
                maxLines = 6,
                overflow = TextOverflow.Ellipsis,
                style = TextStyle(
                    color = roleInk,
                    fontSize = 15.sp,
                    fontWeight = FontWeight.Medium,
                    lineHeight = 21.sp,
                    textAlign = TextAlign.Center,
                ),
            )
        }
    }
}

@Composable
private fun TargetBullseyeIcon(
    color: Color,
    modifier: Modifier = Modifier,
) {
    Canvas(modifier = modifier) {
        val s = size.minDimension / 16f
        val cx = size.width * 0.5f
        val cy = size.height * 0.5f
        val stroke = Stroke(width = 1.35f * s, cap = StrokeCap.Round, join = StrokeJoin.Round)
        drawCircle(color = color, radius = 5.8f * s, center = Offset(cx, cy), style = stroke)
        drawCircle(color = color, radius = 3.0f * s, center = Offset(cx, cy), style = stroke)
        drawCircle(color = color, radius = 1.0f * s, center = Offset(cx, cy))
        val dart = Path().apply {
            moveTo(cx + 2.4f * s, cy - 2.4f * s)
            lineTo(cx + 6.0f * s, cy - 6.0f * s)
            moveTo(cx + 3.6f * s, cy - 6.0f * s)
            lineTo(cx + 6.0f * s, cy - 6.0f * s)
            lineTo(cx + 6.0f * s, cy - 3.6f * s)
        }
        drawPath(path = dart, color = color, style = stroke)
    }
}

@Composable
private fun PulsingTargetIcon(
    color: Color,
    active: Boolean,
    modifier: Modifier = Modifier,
) {
    if (!active) {
        TargetBullseyeIcon(color = color, modifier = modifier)
        return
    }
    val transition = rememberInfiniteTransition(label = "aiTargetPulse")
    val scale by transition.animateFloat(
        initialValue = 0.90f,
        targetValue = 1.08f,
        animationSpec = infiniteRepeatable(
            animation = tween(850, easing = FastOutSlowInEasing),
            repeatMode = RepeatMode.Reverse,
        ),
        label = "aiTargetScale",
    )
    TargetBullseyeIcon(
        color = color,
        modifier = modifier.graphicsLayer {
            scaleX = scale
            scaleY = scale
        },
    )
}

@Composable
private fun OrbitingGlowRing(
    colors: List<Color>,
    durationMs: Int,
    dualArc: Boolean,
    strokeWidthDp: Float,
    modifier: Modifier = Modifier,
) {
    val transition = rememberInfiniteTransition(label = "aiOrbit")
    val angleDeg by transition.animateFloat(
        initialValue = 0f,
        targetValue = 360f,
        animationSpec = infiniteRepeatable(
            animation = tween(durationMs, easing = LinearEasing),
            repeatMode = RepeatMode.Restart,
        ),
        label = "aiOrbitAngle",
    )
    val glowAlpha by transition.animateFloat(
        initialValue = 0.45f,
        targetValue = 0.85f,
        animationSpec = infiniteRepeatable(
            animation = tween(900, easing = FastOutSlowInEasing),
            repeatMode = RepeatMode.Reverse,
        ),
        label = "aiOrbitGlow",
    )
    val sweepColors = remember(colors, dualArc) {
        if (dualArc) {
            listOf(
                Color.Transparent,
                colors.first(),
                colors.last(),
                Color.Transparent,
                colors.first(),
                colors.last(),
                Color.Transparent,
            )
        } else {
            buildList {
                add(Color.Transparent)
                add(Color.Transparent)
                addAll(colors)
                add(Color.Transparent)
            }
        }
    }
    Canvas(modifier = modifier) {
        val strokePx = strokeWidthDp.dp.toPx()
        val inset = strokePx * 0.55f
        val radius = (size.minDimension / 2f - inset).coerceAtLeast(1f)
        // 外沿柔和呼吸光晕
        drawCircle(
            color = colors.first().copy(alpha = glowAlpha * 0.24f),
            radius = radius + strokePx * 1.15f,
            style = Stroke(width = strokePx * 2.1f),
        )
        // 360° 旋转流光彗星圆弧
        rotate(degrees = angleDeg, pivot = center) {
            drawCircle(
                brush = Brush.sweepGradient(colors = sweepColors, center = center),
                radius = radius,
                style = Stroke(width = strokePx, cap = StrokeCap.Round),
            )
        }
    }
}

@Composable
private fun BreathingLiveBorder(modifier: Modifier = Modifier) {
    val transition = rememberInfiniteTransition(label = "aiLivePulse")
    val alpha by transition.animateFloat(
        initialValue = 0.30f,
        targetValue = 0.72f,
        animationSpec = infiniteRepeatable(
            animation = tween(1800, easing = FastOutSlowInEasing),
            repeatMode = RepeatMode.Reverse,
        ),
        label = "aiLiveAlpha",
    )
    Canvas(modifier = modifier) {
        val strokePx = 1.6.dp.toPx()
        drawCircle(
            color = Color(0xFF5EE69A).copy(alpha = alpha),
            radius = (size.minDimension / 2f - strokePx * 0.6f).coerceAtLeast(1f),
            style = Stroke(width = strokePx),
        )
    }
}

@Composable
private fun PulsingSparkleIcon(
    tint: Color,
    active: Boolean,
    desc: String,
    modifier: Modifier = Modifier,
) {
    if (!active) {
        Icon(
            imageVector = Icons.Default.AutoAwesome,
            contentDescription = desc,
            tint = tint,
            modifier = modifier,
        )
        return
    }
    val transition = rememberInfiniteTransition(label = "aiSparklePulse")
    val scale by transition.animateFloat(
        initialValue = 0.90f,
        targetValue = 1.08f,
        animationSpec = infiniteRepeatable(
            animation = tween(850, easing = FastOutSlowInEasing),
            repeatMode = RepeatMode.Reverse,
        ),
        label = "aiSparkleScale",
    )
    Icon(
        imageVector = Icons.Default.AutoAwesome,
        contentDescription = desc,
        tint = tint,
        modifier = modifier.graphicsLayer {
            scaleX = scale
            scaleY = scale
        },
    )
}

@Composable
private fun RecordingWaveformBars() {
    val transition = rememberInfiniteTransition(label = "pttWave")
    val bar1 by transition.animateFloat(
        initialValue = 0.42f,
        targetValue = 1.0f,
        animationSpec = infiniteRepeatable(tween(420, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "bar1",
    )
    val bar2 by transition.animateFloat(
        initialValue = 1.0f,
        targetValue = 0.48f,
        animationSpec = infiniteRepeatable(tween(360, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "bar2",
    )
    val bar3 by transition.animateFloat(
        initialValue = 0.56f,
        targetValue = 0.95f,
        animationSpec = infiniteRepeatable(tween(460, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "bar3",
    )
    Row(
        horizontalArrangement = Arrangement.spacedBy(3.dp),
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier.height(16.dp),
    ) {
        Box(
            Modifier
                .width(2.5.dp)
                .height((14f * bar1).dp)
                .clip(RoundedCornerShape(99.dp))
                .background(Color(0xFF5EE69A)),
        )
        Box(
            Modifier
                .width(2.5.dp)
                .height((16f * bar2).dp)
                .clip(RoundedCornerShape(99.dp))
                .background(Color(0xFF5EE69A)),
        )
        Box(
            Modifier
                .width(2.5.dp)
                .height((14f * bar3).dp)
                .clip(RoundedCornerShape(99.dp))
                .background(Color(0xFF5EE69A)),
        )
    }
}

@Composable
private fun CapsuleMicroIcon(
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    desc: String,
    tint: Color,
    onClick: () -> Unit,
) {
    IconButton(
        onClick = onClick,
        modifier = Modifier.size(26.dp),
    ) {
        Icon(
            imageVector = icon,
            contentDescription = desc,
            tint = tint,
            modifier = Modifier.size(15.dp),
        )
    }
}

/**
 * AI 完整任务历史弹窗（对齐桌面 app/AgentHistoryWindow.qml）。
 */
@Composable
fun AgentHistoryDialog(
    agentState: AgentUiState,
    onDismiss: () -> Unit,
    onClearCompleted: () -> Unit,
    onRerunTask: (String) -> Unit,
    onStopActiveTask: () -> Unit,
) {
    val palette = LocalPlayfastPalette.current
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = palette.panel,
        title = {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text("共 ${agentState.tasks.size} 条任务", color = palette.ink, fontSize = 17.sp, fontWeight = FontWeight.SemiBold)
                if (agentState.tasks.any { it.state != "active" }) {
                    TextButton(onClick = onClearCompleted) {
                        Text("清除已完成", color = palette.accent, fontSize = 12.sp)
                    }
                }
            }
        },
        text = {
            if (agentState.tasks.isEmpty()) {
                Text("暂无任务记录，说出或输入指令后会自动出现在这里。", fontSize = 13.sp, color = palette.muted)
            } else {
                Column(
                    modifier = Modifier.heightIn(max = 380.dp).verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    agentState.tasks.forEach { task ->
                        val statusColor = when (task.state) {
                            "active" -> palette.accent
                            "done" -> palette.success
                            else -> palette.dangerInk
                        }
                        val statusText = when (task.state) {
                            "active" -> "执行中"
                            "done" -> "已完成"
                            else -> "已中断"
                        }
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(12.dp))
                                .background(palette.inset)
                                .border(1.dp, palette.line, RoundedCornerShape(12.dp))
                                .padding(10.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(8.dp),
                            ) {
                                Box(Modifier.size(8.dp).clip(CircleShape).background(statusColor))
                                Text(
                                    text = task.title.ifBlank { task.taskId },
                                    color = palette.ink,
                                    fontSize = 13.sp,
                                    fontWeight = FontWeight.Medium,
                                    modifier = Modifier.weight(1f),
                                )
                                Text(statusText, color = statusColor, fontSize = 11.sp)
                                if (task.state == "active") {
                                    Text(
                                        "停止",
                                        color = palette.dangerInk,
                                        fontSize = 12.sp,
                                        modifier = Modifier.clickable(onClick = onStopActiveTask).padding(horizontal = 4.dp),
                                    )
                                } else {
                                    Text(
                                        "重跑",
                                        color = palette.accent,
                                        fontSize = 12.sp,
                                        modifier = Modifier.clickable { onRerunTask(task.title) }.padding(horizontal = 4.dp),
                                    )
                                }
                            }
                            if (task.notes.isNotEmpty()) {
                                Text(
                                    text = task.notes.joinToString("\n"),
                                    color = palette.muted,
                                    fontSize = 11.sp,
                                    maxLines = 3,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                        }
                    }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text("关闭", color = palette.muted)
            }
        },
    )
}
