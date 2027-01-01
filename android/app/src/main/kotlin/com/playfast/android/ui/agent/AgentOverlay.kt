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
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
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
import androidx.compose.ui.draw.drawBehind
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
import com.playfast.android.ui.components.PfButtonSize
import com.playfast.android.ui.components.PfCtaButton
import com.playfast.android.ui.components.PfGlassButton
import com.playfast.android.ui.components.PfIcon
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.frostedGlass
import com.playfast.android.ui.components.pfInset
import com.playfast.android.ui.session.ViewportTransform
import com.playfast.android.ui.theme.LocalPlayfastGlass
import kotlin.coroutines.cancellation.CancellationException
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

private fun parseHexColor(hex: String, fallback: Color): Color {
    return runCatching { Color(android.graphics.Color.parseColor(hex)) }.getOrDefault(fallback)
}

private fun formatCursorVerbLabel(rawVerb: String): String {
    val trimmed = rawVerb.trim()
    if (trimmed.isEmpty()) return ""
    return when (trimmed.lowercase()) {
        "click", "left_click", "tap" -> "点击"
        "double_click", "dblclick" -> "双击"
        "right_click", "context_click" -> "右键"
        "middle_click" -> "中键"
        "drag", "move_drag" -> "拖动"
        "scroll", "wheel" -> "滚动"
        "type", "text", "input" -> "输入"
        "key", "press", "hotkey" -> "按键"
        "move", "hover" -> ""
        else -> trimmed
    }
}

/**
 * 1:1 复刻原型 `.aicur`（26.dp 冰蓝准星环 `.rg` + 右侧 `.vb` 冰白动作胶囊徽标）+ `.ripple` 点击波纹 + 画笔圈选叠加层。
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
    val g = LocalPlayfastGlass.current
    val density = LocalDensity.current
    if (!agentState.hostAvailable) return
    val showCursor = agentState.virtualCursorEnabled && agentState.cursorVisible
    val hasVisual = agentState.inkItems.isNotEmpty() || agentState.ripples.isNotEmpty() || showCursor
    if (!hasVisual) return

    var containerWPx by remember { mutableFloatStateOf(0f) }
    var containerHPx by remember { mutableFloatStateOf(0f) }

    Box(modifier = modifier.fillMaxSize()) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            containerWPx = size.width
            containerHPx = size.height
            val rect = viewport.contentRect(size.width, size.height, remoteWidth, remoteHeight)
            val rw = (rect[2] - rect[0]).coerceAtLeast(1f)
            val rh = (rect[3] - rect[1]).coerceAtLeast(1f)

            // 画笔圈选标注
            for (item in agentState.inkItems) {
                val color = parseHexColor(item.colorHex, g.accent)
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

            // 点击波纹 (`.ripple` border-color: rgba(160,210,255,.8))
            for (ripple in agentState.ripples) {
                val progress = ((nowMs - ripple.startedAtMs).toFloat() / 750f).coerceIn(0f, 1f)
                val cx = rect[0] + ripple.nx * rw
                val cy = rect[1] + ripple.ny * rh
                drawCircle(
                    color = Color(0xFFA0D2FF).copy(alpha = (1f - progress) * 0.80f),
                    radius = (9.dp.toPx()) + progress * (32.dp.toPx()),
                    center = Offset(cx, cy),
                    style = Stroke(width = 2.dp.toPx()),
                )
            }

            // AI 虚拟光标准星环 (`.aicur .rg`: 26.dp 直径，2.5.dp `#7CC8FF` 描边 + 7.dp 白色中心点)
            if (showCursor) {
                val cx = rect[0] + agentState.cursorNx * rw
                val cy = rect[1] + agentState.cursorNy * rh
                val ringRadius = 13.dp.toPx()
                drawCircle(
                    color = Color(0xFF7CC8FF).copy(alpha = 0.28f),
                    radius = ringRadius + 4.dp.toPx(),
                    center = Offset(cx, cy),
                )
                drawCircle(
                    color = Color(0xFF7CC8FF),
                    radius = ringRadius,
                    center = Offset(cx, cy),
                    style = Stroke(width = 2.5.dp.toPx()),
                )
                drawCircle(
                    color = Color.White,
                    radius = 3.5.dp.toPx(),
                    center = Offset(cx, cy),
                )
            }
        }

        // `.aicur .vb` 冰白动作胶囊徽标 (`left: +30px; top: +2px` from ring top-left -> `+17.dp, -11.dp` from center)
        val verbLabel = if (showCursor) formatCursorVerbLabel(agentState.cursorVerb) else ""
        if (showCursor && verbLabel.isNotEmpty() && containerWPx > 0f && containerHPx > 0f) {
            val rect = viewport.contentRect(containerWPx, containerHPx, remoteWidth, remoteHeight)
            val rw = (rect[2] - rect[0]).coerceAtLeast(1f)
            val rh = (rect[3] - rect[1]).coerceAtLeast(1f)
            val cx = rect[0] + agentState.cursorNx * rw
            val cy = rect[1] + agentState.cursorNy * rh
            val badgeX = (cx + with(density) { 17.dp.toPx() }).roundToInt()
            val badgeY = (cy - with(density) { 11.dp.toPx() }).roundToInt()

            Box(
                modifier = Modifier
                    .offset { IntOffset(badgeX, badgeY) }
                    .height(22.dp)
                    .clip(RoundedCornerShape(999.dp))
                    .background(
                        Brush.verticalGradient(
                            listOf(Color(0xF2FFFFFF), Color(0xEBE1F0FF)),
                        ),
                    )
                    .padding(horizontal = 9.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = verbLabel,
                    color = Color(0xFF0B2A4A),
                    fontSize = 11.sp,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                )
            }
        }
    }
}

/**
 * 1:1 复刻原型水晶玻璃 AI 悬浮球 `.aiball`（48.dp，5 种状态）、单行胶囊 `.mpill`（48.dp）、
 * 持续目标胶囊 `.goal.mgoal`（36.dp）与经验已记住浮条 `.memo`（40.dp）。
 */
@Composable
fun AgentFloatingOrbAndCapsule(
    agentState: AgentUiState,
    hostTitle: String,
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

    val g = LocalPlayfastGlass.current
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

    val orbSizeDp = 48.dp
    val orbSizePx = with(density) { orbSizeDp.toPx() }
    val edgeXGapPx = with(density) { 14.dp.toPx() }
    val edgeYGapPx = with(density) { 14.dp.toPx() }
    val dragThresholdPx = with(density) { 10.dp.toPx() }
    val safeW = containerWidthPx.coerceAtLeast(with(density) { 360.dp.toPx() })
    val safeH = containerHeightPx.coerceAtLeast(with(density) { 240.dp.toPx() })
    val expandedWidthDp = minOf(480.dp, with(density) { safeW.toDp() } - 32.dp).coerceAtLeast(240.dp)
    val expandedWidthPx = with(density) { expandedWidthDp.toPx() }
    val playbookToastHeightDp = if (agentState.hasPlaybookToast) 46.dp else 0.dp
    val expandedHeightPx = with(density) {
        ((if (showGoalBar) 90.dp else 48.dp) + playbookToastHeightDp).toPx()
    }
    val collapsedWidthPx = if (agentState.hasPlaybookToast) expandedWidthPx else orbSizePx
    val collapsedHeightPx = with(density) { (orbSizeDp + playbookToastHeightDp).toPx() }

    var posX by remember { mutableFloatStateOf(with(density) { 24.dp.toPx() }) }
    var posY by remember { mutableFloatStateOf(-1f) }
    var isDragging by remember { mutableStateOf(false) }

    val effectivePosY = if (posY < 0f) (safeH - orbSizePx) * 0.50f else posY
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

    val isRecordingVisual = agentState.pttRecording || agentState.liveOn
    val orbScale by animateFloatAsState(
        targetValue = if (isRecordingVisual) 1.08f else 1f,
        animationSpec = spring(dampingRatio = 0.65f, stiffness = Spring.StiffnessMedium),
        label = "aiOrbScale",
    )

    Box(
        modifier = modifier.offset { IntOffset(renderX.roundToInt(), renderY.roundToInt()) },
    ) {
        Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
            // `.glass.strong.memo` 经验已记住轻提示胶囊（无 Emoji，无内部括号标签）
            AnimatedVisibility(
                visible = agentState.hasPlaybookToast,
                enter = fadeIn(tween(150)) + scaleIn(initialScale = 0.94f),
                exit = fadeOut(tween(120)) + scaleOut(targetScale = 0.94f),
            ) {
                Row(
                    modifier = Modifier
                        .widthIn(max = expandedWidthDp)
                        .height(40.dp)
                        .frostedGlass(shape = RoundedCornerShape(g.radii.pill), strong = true)
                        .padding(start = 14.dp, end = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    PfIcon(name = PfIconName.SPARK, tint = g.accent, size = 15.dp)
                    Text(
                        text = "已记住：${agentState.playbookToastRule}",
                        color = g.sessionInk,
                        fontSize = g.type.body,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    PfGlassButton(
                        text = "撤销",
                        size = PfButtonSize.MINI,
                        onClick = onUndoPlaybookToast,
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
                    val isGoalRun = agentState.hasGoal && agentState.goalRunning
                    val isGoalPaused = agentState.hasGoal && !agentState.goalRunning
                    val isBusy = agentState.busy

                    val discTint = when {
                        isRecordingVisual -> Color(0xC716B076)
                        isGoalRun -> Color(0x940E4A68)
                        isGoalPaused -> Color(0x8F5C3E0E)
                        g.isDark -> Color(0x470C101A)
                        else -> Color(0xC7FFFFFF)
                    }
                    val discRim = when {
                        isRecordingVisual -> Brush.verticalGradient(
                            listOf(Color.White.copy(alpha = 0.32f), Color(0xFF34D399).copy(alpha = 0.45f)),
                        )
                        isGoalRun -> SolidColor(Color(0xA667E8F9))
                        isGoalPaused -> SolidColor(Color(0x99FBBF24))
                        g.isDark -> SolidColor(Color(0x38FFFFFF))
                        else -> SolidColor(Color(0xBFFFFFFF))
                    }
                    val discGlow = when {
                        isRecordingVisual -> Color(0xFF34D399)
                        isGoalRun -> Color(0xFF38BDF8)
                        isBusy -> Color(0xFF96C3FF)
                        else -> null
                    }

                    Box(
                        modifier = Modifier
                            .size(orbSizeDp + 10.dp)
                            .graphicsLayer {
                                scaleX = orbScale
                                scaleY = orbScale
                            },
                        contentAlignment = Alignment.Center,
                    ) {
                        // Outer rotating `.comet` ring (`inset: -5px` around 48.dp disc)
                        if (!isRecordingVisual && (isGoalRun || (!isGoalPaused && isBusy))) {
                            CometHaloRing(
                                cyanTheme = isGoalRun,
                                modifier = Modifier.fillMaxSize(),
                            )
                        }

                        Box(
                            modifier = Modifier
                                .size(orbSizeDp)
                                .pointerInput(Unit) {
                                    awaitEachGesture {
                                        val down = awaitFirstDown(requireUnconsumed = false)
                                        down.consume()
                                        if (posY < 0f) {
                                            posY = (currentH - orbSizePx) * 0.50f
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
                                    strong = false,
                                    borderBrush = discRim,
                                    tintOverride = discTint,
                                    glowColor = discGlow,
                                )
                                .then(
                                    if (!isRecordingVisual && !isGoalRun && !isGoalPaused && g.isDark) {
                                        Modifier.background(
                                            Brush.verticalGradient(
                                                listOf(Color.White.copy(alpha = 0.14f), Color.White.copy(alpha = 0.10f)),
                                            ),
                                            CircleShape,
                                        )
                                    } else {
                                        Modifier
                                    },
                                ),
                            contentAlignment = Alignment.Center,
                        ) {
                            when {
                                isRecordingVisual -> RecordingWaveformBars()
                                isGoalRun -> PfIcon(
                                    name = PfIconName.TARGET,
                                    tint = Color(0xFF67E8F9),
                                    size = 20.dp,
                                )
                                isGoalPaused -> PfIcon(
                                    name = PfIconName.TARGET,
                                    tint = Color(0xFFFBBF24),
                                    size = 20.dp,
                                )
                                else -> PfIcon(
                                    name = PfIconName.SPARK,
                                    tint = if (g.isDark) Color.White else g.ink,
                                    size = 20.dp,
                                )
                            }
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
                        // `.glass.goal.mgoal`（36.dp 水晶玻璃持续目标胶囊）
                        AnimatedVisibility(
                            visible = showGoalBar,
                            enter = fadeIn(tween(150)) + scaleIn(initialScale = 0.94f),
                            exit = fadeOut(tween(120)) + scaleOut(targetScale = 0.94f),
                        ) {
                            val isRunningOrEdit = editingGoal || agentState.goalState == "running"
                            val goalAccent = if (isRunningOrEdit) g.goalCyan else g.goalAmber
                            val goalBorder = if (editingGoal) SolidColor(g.accent.copy(alpha = 0.85f)) else null

                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .height(36.dp)
                                    .frostedGlass(
                                        shape = RoundedCornerShape(g.radii.pill),
                                        crystal = true,
                                        borderBrush = goalBorder,
                                    )
                                    .padding(start = 13.dp, end = 6.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(8.dp),
                            ) {
                                PfIcon(
                                    name = PfIconName.TARGET,
                                    tint = goalAccent,
                                    size = 15.dp,
                                )
                                if (!editingGoal) {
                                    val statusText = when (agentState.goalState) {
                                        "running" -> "进行中"
                                        "done" -> "已完成"
                                        else -> "已暂停"
                                    }
                                    Text(
                                        text = statusText,
                                        color = goalAccent,
                                        fontSize = g.type.label,
                                        fontWeight = FontWeight.SemiBold,
                                    )
                                    Text(
                                        text = agentState.goalText,
                                        color = g.crInk,
                                        fontSize = g.type.body,
                                        fontWeight = FontWeight.Medium,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis,
                                        modifier = Modifier
                                            .weight(1f)
                                            .clickable {
                                                goalDraft = agentState.goalText
                                                editingGoal = true
                                            }
                                            .padding(vertical = 4.dp),
                                    )
                                    GoalMicroButton(
                                        icon = if (agentState.goalState == "running") PfIconName.PAUSE else PfIconName.PLAY,
                                        tint = if (agentState.goalState == "running") g.goalCyan else g.crInk.copy(alpha = 0.85f),
                                        onClick = onToggleGoalRunning,
                                    )
                                    GoalMicroButton(
                                        icon = PfIconName.TRASH,
                                        tint = g.crInk.copy(alpha = 0.80f),
                                        onClick = clearAndHideGoal,
                                    )
                                } else {
                                    Box(
                                        modifier = Modifier.weight(1f),
                                        contentAlignment = Alignment.CenterStart,
                                    ) {
                                        if (goalDraft.isEmpty()) {
                                            Text(
                                                text = "输入持续目标，回车开始",
                                                color = g.crInk.copy(alpha = 0.45f),
                                                fontSize = g.type.body,
                                                fontWeight = FontWeight.Medium,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis,
                                            )
                                        }
                                        BasicTextField(
                                            value = goalDraft,
                                            onValueChange = { goalDraft = it },
                                            singleLine = true,
                                            textStyle = TextStyle(
                                                color = g.crInk,
                                                fontSize = g.type.body,
                                                fontWeight = FontWeight.Medium,
                                            ),
                                            cursorBrush = SolidColor(g.accent),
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
                                    GoalMicroButton(
                                        icon = PfIconName.PLAY,
                                        tint = g.goalCyan,
                                        onClick = { commitGoal(true) },
                                    )
                                    GoalMicroButton(
                                        icon = PfIconName.TRASH,
                                        tint = g.crInk.copy(alpha = 0.80f),
                                        onClick = clearAndHideGoal,
                                    )
                                }
                            }
                        }

                        // `.glass.mpill`（48.dp 水晶玻璃单行胶囊）
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(48.dp)
                                .frostedGlass(
                                    shape = RoundedCornerShape(g.radii.pill),
                                    crystal = true,
                                )
                                .padding(horizontal = 6.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            CapsuleActionIconButton(
                                icon = PfIconName.X,
                                iconSize = 15.dp,
                                tint = g.crInk.copy(alpha = 0.80f),
                                onClick = onToggleExpand,
                            )

                            val placeholderText = when {
                                agentState.liveOn -> "正在聆听…"
                                agentState.busy -> "补充指令…"
                                else -> "操控 $hostTitle"
                            }
                            Box(
                                modifier = Modifier.weight(1f),
                                contentAlignment = Alignment.CenterStart,
                            ) {
                                if (prompt.isEmpty()) {
                                    Text(
                                        text = placeholderText,
                                        color = g.crInk.copy(alpha = 0.45f),
                                        fontSize = g.type.panelTitle,
                                        fontWeight = FontWeight.Medium,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis,
                                    )
                                }
                                BasicTextField(
                                    value = prompt,
                                    onValueChange = { prompt = it },
                                    singleLine = true,
                                    textStyle = TextStyle(
                                        color = g.crInk,
                                        fontSize = g.type.panelTitle,
                                        fontWeight = FontWeight.Medium,
                                    ),
                                    cursorBrush = SolidColor(g.accent),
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

                            CapsuleActionIconButton(
                                icon = PfIconName.MIC,
                                iconSize = 16.dp,
                                tint = if (agentState.liveOn) g.ok else g.crInk.copy(alpha = 0.80f),
                                highlightBg = if (agentState.liveOn) g.ok.copy(alpha = 0.18f) else null,
                                highlightBorder = if (agentState.liveOn) g.ok.copy(alpha = 0.50f) else null,
                                onClick = onToggleLive,
                            )

                            val goalStateHighlight = when {
                                showGoalBar && (editingGoal || agentState.goalState == "running") -> "on"
                                showGoalBar -> "paused"
                                else -> ""
                            }
                            CapsuleActionIconButton(
                                icon = PfIconName.TARGET,
                                iconSize = 16.dp,
                                tint = when (goalStateHighlight) {
                                    "on" -> g.goalCyan
                                    "paused" -> g.goalAmber
                                    else -> g.crInk.copy(alpha = 0.80f)
                                },
                                highlightBg = when (goalStateHighlight) {
                                    "on" -> g.goalCyan.copy(alpha = if (g.isDark) 0.22f else 0.16f)
                                    "paused" -> g.goalAmber.copy(alpha = if (g.isDark) 0.20f else 0.16f)
                                    else -> null
                                },
                                highlightBorder = when (goalStateHighlight) {
                                    "on" -> g.goalCyan.copy(alpha = 0.55f)
                                    "paused" -> g.goalAmber.copy(alpha = 0.50f)
                                    else -> null
                                },
                                onClick = handleGoalBtnClick,
                            )

                            CapsuleActionIconButton(
                                icon = PfIconName.HISTORY,
                                iconSize = 16.dp,
                                tint = g.crInk.copy(alpha = 0.80f),
                                onClick = onOpenHistory,
                            )

                            val showSend = prompt.trim().isNotEmpty() || !agentState.busy
                            val btnBase = if (showSend) g.accent else Color(0xFFE5484D)
                            Box(
                                modifier = Modifier
                                    .size(34.dp)
                                    .clip(CircleShape)
                                    .background(
                                        Brush.verticalGradient(
                                            listOf(
                                                Color.White.copy(alpha = 0.30f),
                                                Color.Transparent,
                                            ),
                                        ),
                                    )
                                    .background(btnBase)
                                    .border(1.dp, Color.White.copy(alpha = 0.28f), CircleShape)
                                    .clickable {
                                        if (showSend) sendAndCollapse() else onStopActiveTask()
                                    },
                                contentAlignment = Alignment.Center,
                            ) {
                                PfIcon(
                                    name = if (showSend) PfIconName.SEND else PfIconName.STOP,
                                    tint = Color.White,
                                    size = if (showSend) 15.dp else 13.dp,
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
 * 1:1 复刻原型无框双行悬浮字幕 `.mcap`（`docs/design-system.md` §2 规则 3：
 * 零背景底板、零边框、零模糊、100% 点击穿透；上行 `.sub-prev` 轻显用户话，下行 `.sub-line` 发光圆点 + 正文，零前缀词）。
 */
@Composable
fun AgentFloatingSubtitle(
    agentState: AgentUiState,
    lastUserUtterance: String = "",
    modifier: Modifier = Modifier,
) {
    val activeText: String
    val activeRole: String
    val activeSeq: Int
    when {
        agentState.replyText.isNotBlank() -> {
            activeText = agentState.replyText.trim()
            activeRole = if (agentState.replyWarning) "warning" else agentState.replyRole.ifBlank { "ai" }
            activeSeq = agentState.replySeq
        }
        agentState.captionText.isNotBlank() -> {
            activeText = agentState.captionText.trim()
            activeRole = agentState.captionRole.ifBlank { "ai" }
            activeSeq = agentState.captionSeq
        }
        else -> {
            activeText = ""
            activeRole = "ai"
            activeSeq = 0
        }
    }

    val prevLine = if (
        activeRole == "ai" &&
        lastUserUtterance.isNotBlank() &&
        lastUserUtterance.trim() != activeText
    ) {
        lastUserUtterance.trim()
    } else {
        ""
    }

    val dotColor = when (activeRole) {
        "warning" -> Color(0xFFFBBF24)
        "user" -> Color(0xFF34D399)
        else -> Color(0xFF7CC8FF)
    }
    val textColor = when (activeRole) {
        "warning" -> Color(0xFFFDE68A)
        else -> Color.White
    }

    AnimatedVisibility(
        visible = activeText.isNotEmpty(),
        enter = fadeIn(tween(150)),
        exit = fadeOut(tween(200)),
        modifier = modifier,
    ) {
        val density = LocalDensity.current
        val enterAlpha = remember { Animatable(1f) }
        val enterOffsetY = remember { Animatable(0f) }
        val slidePx = with(density) { 5.dp.toPx() }
        LaunchedEffect(activeRole, activeSeq) {
            enterAlpha.snapTo(0.30f)
            enterOffsetY.snapTo(slidePx)
            launch { enterAlpha.animateTo(1f, tween(160, easing = FastOutSlowInEasing)) }
            launch { enterOffsetY.animateTo(0f, tween(160, easing = FastOutSlowInEasing)) }
        }

        Column(
            modifier = Modifier
                .widthIn(max = 580.dp)
                .graphicsLayer {
                    alpha = enterAlpha.value
                    translationY = enterOffsetY.value
                }
                .padding(horizontal = 12.dp, vertical = 2.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            if (prevLine.isNotEmpty()) {
                Text(
                    text = prevLine,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    style = TextStyle(
                        color = Color(0xC7E8F0FF),
                        fontSize = 11.5.sp,
                        fontWeight = FontWeight.Medium,
                        lineHeight = 16.sp,
                        textAlign = TextAlign.Center,
                        shadow = Shadow(
                            color = Color(0xEB000000),
                            offset = Offset(0f, 1.5f),
                            blurRadius = 8f,
                        ),
                    ),
                )
            }

            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(7.dp, Alignment.CenterHorizontally),
            ) {
                Box(
                    modifier = Modifier
                        .size(6.dp)
                        .drawBehind {
                            drawCircle(
                                color = dotColor.copy(alpha = 0.72f),
                                radius = this.size.minDimension * 0.5f + 3.dp.toPx(),
                            )
                        }
                        .clip(CircleShape)
                        .background(dotColor),
                )
                Text(
                    text = activeText,
                    maxLines = 4,
                    overflow = TextOverflow.Ellipsis,
                    style = TextStyle(
                        color = textColor,
                        fontSize = 14.5.sp,
                        fontWeight = FontWeight.SemiBold,
                        lineHeight = 20.sp,
                        textAlign = TextAlign.Center,
                        shadow = Shadow(
                            color = Color(0xF5000000),
                            offset = Offset(0f, 1.5f),
                            blurRadius = 10f,
                        ),
                    ),
                )
            }
        }
    }
}

@Composable
private fun CometHaloRing(
    cyanTheme: Boolean,
    modifier: Modifier = Modifier,
) {
    val transition = rememberInfiniteTransition(label = "aiComet")
    val angleDeg by transition.animateFloat(
        initialValue = 0f,
        targetValue = 360f,
        animationSpec = infiniteRepeatable(
            animation = tween(1400, easing = LinearEasing),
            repeatMode = RepeatMode.Restart,
        ),
        label = "aiCometAngle",
    )
    val sweepColors = remember(cyanTheme) {
        if (cyanTheme) {
            listOf(
                Color.Transparent,
                Color.Transparent,
                Color(0x0038BDF8),
                Color(0xA638BDF8),
                Color(0xFF67E8F9),
                Color.White,
            )
        } else {
            listOf(
                Color.Transparent,
                Color.Transparent,
                Color(0x00AACDFF),
                Color(0x8CAACDFF),
                Color(0xF2FFFFFF),
                Color.White,
            )
        }
    }
    Canvas(modifier = modifier) {
        val strokePx = 2.2.dp.toPx()
        val radius = (size.minDimension * 0.5f - strokePx * 0.6f).coerceAtLeast(1f)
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
private fun RecordingWaveformBars() {
    val transition = rememberInfiniteTransition(label = "pttWave")
    val b1 by transition.animateFloat(
        initialValue = 0.45f,
        targetValue = 1.0f,
        animationSpec = infiniteRepeatable(tween(420, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "b1",
    )
    val b2 by transition.animateFloat(
        initialValue = 1.0f,
        targetValue = 0.42f,
        animationSpec = infiniteRepeatable(tween(360, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "b2",
    )
    val b3 by transition.animateFloat(
        initialValue = 0.55f,
        targetValue = 0.96f,
        animationSpec = infiniteRepeatable(tween(460, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "b3",
    )
    val b4 by transition.animateFloat(
        initialValue = 0.88f,
        targetValue = 0.45f,
        animationSpec = infiniteRepeatable(tween(390, easing = FastOutSlowInEasing), RepeatMode.Reverse),
        label = "b4",
    )
    Row(
        horizontalArrangement = Arrangement.spacedBy(2.5.dp),
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier.height(16.dp),
    ) {
        listOf(6f * b1 + 3f, 14f * b2, 9f * b3 + 2f, 12f * b4 + 1f).forEach { h ->
            Box(
                Modifier
                    .width(3.dp)
                    .height(h.coerceIn(4f, 15f).dp)
                    .clip(RoundedCornerShape(3.dp))
                    .background(Color.White),
            )
        }
    }
}

@Composable
private fun CapsuleActionIconButton(
    icon: PfIconName,
    iconSize: androidx.compose.ui.unit.Dp,
    tint: Color,
    highlightBg: Color? = null,
    highlightBorder: Color? = null,
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .size(30.dp)
            .clip(CircleShape)
            .then(
                if (highlightBg != null) Modifier.background(highlightBg) else Modifier,
            )
            .then(
                if (highlightBorder != null) Modifier.border(1.dp, highlightBorder, CircleShape) else Modifier,
            )
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        PfIcon(name = icon, tint = tint, size = iconSize)
    }
}

@Composable
private fun GoalMicroButton(
    icon: PfIconName,
    tint: Color,
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .size(26.dp)
            .clip(CircleShape)
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        PfIcon(name = icon, tint = tint, size = 14.dp)
    }
}

/**
 * 1:1 复刻原型 `a-history` / `a-history-empty`（横屏居中液态玻璃历史记录弹窗）。
 */
@Composable
fun AgentHistoryDialog(
    agentState: AgentUiState,
    onDismiss: () -> Unit,
    onClearCompleted: () -> Unit,
    onRerunTask: (String) -> Unit,
    onStopActiveTask: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val hasCompleted = agentState.tasks.any { it.state != "active" }

    PfModalDialog(
        title = "历史记录",
        onDismiss = onDismiss,
        centered = true,
        maxWidth = 440.dp,
        actions = {
            PfGlassButton(
                text = "清除已完成",
                size = PfButtonSize.SMALL,
                enabled = hasCompleted,
                onClick = onClearCompleted,
            )
            PfCtaButton(
                text = "关闭",
                size = PfButtonSize.SMALL,
                onClick = onDismiss,
            )
        },
    ) {
        Spacer(Modifier.height(12.dp))
        if (agentState.tasks.isEmpty()) {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .pfInset(shape = RoundedCornerShape(g.radii.banner))
                    .padding(vertical = 28.dp, horizontal = 16.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = "暂无任务记录",
                    color = g.faint,
                    fontSize = g.type.body,
                )
            }
        } else {
            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                agentState.tasks.forEach { task ->
                    val isActive = task.state == "active"
                    val isDone = task.state == "done"
                    val statusText = when {
                        isActive -> "执行中"
                        isDone -> "已完成"
                        else -> "已停止"
                    }
                    val statusColor = when {
                        isActive -> g.accent
                        isDone -> g.ok
                        else -> g.muted
                    }
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .pfInset(shape = RoundedCornerShape(g.radii.task))
                            .padding(horizontal = 12.dp, vertical = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        Column(
                            modifier = Modifier.weight(1f),
                            verticalArrangement = Arrangement.spacedBy(2.dp),
                        ) {
                            Text(
                                text = task.title.ifBlank { task.taskId },
                                color = g.ink,
                                fontSize = g.type.body,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Text(
                                text = statusText,
                                color = statusColor,
                                fontSize = g.type.caption,
                            )
                        }
                        if (isActive) {
                            PfGlassButton(
                                text = "停止",
                                size = PfButtonSize.MINI,
                                danger = true,
                                onClick = onStopActiveTask,
                            )
                        } else {
                            PfGlassButton(
                                text = "重跑",
                                size = PfButtonSize.MINI,
                                onClick = {
                                    if (task.title.isNotBlank()) onRerunTask(task.title)
                                },
                            )
                        }
                    }
                }
            }
        }
    }
}
