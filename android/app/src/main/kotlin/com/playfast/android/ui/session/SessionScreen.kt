package com.playfast.android.ui.session

import android.content.Context
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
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
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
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
import androidx.compose.material.icons.automirrored.filled.VolumeOff
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.Bolt
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.ContentPaste
import androidx.compose.material.icons.filled.DisplaySettings
import androidx.compose.material.icons.filled.FullscreenExit
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Mouse
import androidx.compose.material.icons.filled.PowerSettingsNew
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material.icons.filled.TouchApp
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material.icons.filled.ZoomOutMap
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.nativebridge.PlayfastNative
import com.playfast.android.nativebridge.SessionStatsSnapshot
import com.playfast.android.ui.agent.AgentCanvasOverlay
import com.playfast.android.ui.agent.AgentFloatingOrbAndCapsule
import com.playfast.android.ui.agent.AgentFloatingSubtitle
import com.playfast.android.ui.agent.AgentHistoryDialog
import com.playfast.android.ui.agent.AgentSettingsDialog
import com.playfast.android.ui.components.FrostedGridTile
import com.playfast.android.ui.components.FrostedKeyPill
import com.playfast.android.ui.components.PlatformGlyphIcon
import com.playfast.android.ui.components.frostedGlass
import com.playfast.android.ui.theme.LocalPlayfastPalette
import com.playfast.android.ui.theme.PlayfastPalette
import com.playfast.android.ui.theme.latencyTierColor
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt
import kotlinx.coroutines.delay

/**
 * 远程桌面核心会话页（C3 整体悬浮圆角毛玻璃灵动感 + C1 2×4 网格菜单排布）：
 * - 强制使用原生 SurfaceView（严禁 TextureView，确保 AMediaCodec -> SurfaceFlinger/HWC 真零拷贝）；
 * - 平时零常驻底栏/大红叉遮挡，完整暴露远端任务栏与窗口控制按钮；
 * - 顶部纯无框悬浮状态文字在菜单展开时平滑淡出让位；
 * - 菜单圆球与 AI 悬浮球均脱离边缘并支持 2D 自由拖动，AI 球长按按住说话、短按原地舒展为单行胶囊。
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SessionScreen(
    state: SessionUiState,
    viewModel: MainSessionViewModel,
    onRequestMicPermissionAndToggleLive: () -> Unit,
    onRequestMicPermissionAndStartPtt: () -> Unit,
    onDisconnect: () -> Unit,
) {
    val palette = LocalPlayfastPalette.current
    val density = LocalDensity.current
    val keyboard = LocalSoftwareKeyboardController.current

    var menuOpen by remember { mutableStateOf(false) }
    var inlineSection by remember { mutableStateOf("") } // "" | "codec" | "resolution" | "bitrate" | "display" | "shortcuts"
    var showKeyboardBar by remember { mutableStateOf(false) }
    var showAgentSettingsDialog by remember { mutableStateOf(false) }
    var showAgentHistoryDialog by remember { mutableStateOf(false) }
    var showUnlockDialog by remember { mutableStateOf(false) }
    var showCloseConfirm by remember { mutableStateOf(false) }
    var aiInputFocused by remember { mutableStateOf(false) }
    var kbdInputFocused by remember { mutableStateOf(false) }
    var textInput by remember { mutableStateOf("") }
    val kbdFocusRequester = remember { FocusRequester() }

    val collapseAllOverlays = {
        menuOpen = false
        inlineSection = ""
        if (state.agentState.barExpanded) {
            viewModel.toggleAgentExpand()
        }
    }

    LaunchedEffect(showAgentSettingsDialog, showUnlockDialog, aiInputFocused, kbdInputFocused) {
        viewModel.setLocalInputCaptured(showAgentSettingsDialog || showUnlockDialog || aiInputFocused || kbdInputFocused)
    }
    DisposableEffect(Unit) {
        onDispose { viewModel.setLocalInputCaptured(false) }
    }

    LaunchedEffect(showKeyboardBar) {
        if (showKeyboardBar) {
            delay(70)
            runCatching { kbdFocusRequester.requestFocus() }
            keyboard?.show()
        } else {
            kbdInputFocused = false
            keyboard?.hide()
        }
    }

    BackHandler {
        when {
            showAgentSettingsDialog -> showAgentSettingsDialog = false
            showAgentHistoryDialog -> showAgentHistoryDialog = false
            showKeyboardBar -> showKeyboardBar = false
            menuOpen -> {
                menuOpen = false
                inlineSection = ""
            }
            state.agentState.barExpanded -> viewModel.toggleAgentExpand()
            else -> showCloseConfirm = true
        }
    }

    BoxWithConstraints(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black),
    ) {
        val containerWPx = with(density) { maxWidth.toPx() }
        val containerHPx = with(density) { maxHeight.toPx() }

        // 1) HWC 零拷贝视频层（SurfaceView + 本地双指缩放矩阵变换）
        AndroidView(
            modifier = Modifier
                .fillMaxSize()
                .graphicsLayer {
                    scaleX = state.viewport.scale
                    scaleY = state.viewport.scale
                    translationX = state.viewport.offsetX
                    translationY = state.viewport.offsetY
                },
            factory = { ctx ->
                RemoteTouchSurfaceView(
                    context = ctx,
                    onSurfaceReady = { surface, w, h -> viewModel.onSurfaceAvailable(surface, w, h) },
                    onSurfaceLost = { viewModel.onSurfaceDestroyed() },
                    touchEngine = viewModel.touchEngine,
                    onRawRelativeMouse = { dx, dy -> viewModel.sendPointerRelative(dx, dy) },
                    onRawMouseButton = { btn, down -> viewModel.sendPointerButton(btn, down) },
                    onRawMouseWheel = { dx, dy -> viewModel.sendPointerWheel(dx, dy) },
                )
            },
        )

        // 2) 远端彩色光标层
        RemoteCursorOverlay(
            visible = state.cursorVisible,
            cursorX = state.cursorX,
            cursorY = state.cursorY,
            remoteWidth = state.stats.frameWidth,
            remoteHeight = state.stats.frameHeight,
            viewport = state.viewport,
            bitmapCache = viewModel.cursorBitmapCache,
        )

        // 3) MiniSkydive AI 虚拟光标、点击波纹与圈选画笔叠加层
        AgentCanvasOverlay(
            agentState = state.agentState,
            remoteWidth = state.stats.frameWidth,
            remoteHeight = state.stats.frameHeight,
            viewport = state.viewport,
            nowMs = state.nowMs,
        )

        // 4) 浮层展开时的全屏透明收起遮罩（轻点空白收起菜单与 AI 胶囊，不向远端误发点击）
        if (menuOpen || state.agentState.barExpanded) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = collapseAllOverlays,
                    ),
            )
        }

        // 5) Zone 1: 顶部居中 C3 纯无框悬浮状态文字（菜单展开时平滑向上淡出，完全点击穿透）
        val topStatusAlpha by animateFloatAsState(
            targetValue = if (menuOpen) 0f else 1f,
            animationSpec = tween(200),
            label = "topStatusAlpha",
        )
        val topStatusShiftYPx by animateFloatAsState(
            targetValue = if (menuOpen) with(density) { -8.dp.toPx() } else 0f,
            animationSpec = tween(200),
            label = "topStatusShiftY",
        )
        Column(
            modifier = Modifier
                .align(Alignment.TopCenter)
                .padding(top = 12.dp, start = 56.dp, end = 56.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            val rttMs = if (state.stats.rttUs >= 0) state.stats.rttUs / 1000 else -1L
            val dotColor = if (!state.stats.connected || state.connectionSwitching) {
                Color(0xFFFFD05A)
            } else {
                latencyTierColor(rttMs, palette)
            }
            val connLabel = when {
                state.connectionSwitching -> "切换中…"
                state.stats.connectionMode == SessionStatsSnapshot.CONN_RELAY -> "UDP中继"
                state.isServerMode -> "P2P直连"
                else -> "IP直连"
            }
            val resPart = if (state.stats.frameWidth > 0 && state.stats.frameHeight > 0) {
                "${state.stats.frameWidth}×${state.stats.frameHeight}"
            } else {
                ""
            }
            val fpsPart = if (state.stats.fps > 0f) "${state.stats.fps.roundToInt()} fps" else ""
            val statusShadow = Shadow(color = Color.Black.copy(alpha = 0.90f), offset = Offset(0f, 1.5f), blurRadius = 8f)
            val statusTextStyle = TextStyle(
                color = Color(0xFFF8FAFF).copy(alpha = 0.94f),
                fontSize = 11.sp,
                fontWeight = FontWeight.Medium,
                fontFamily = FontFamily.Monospace,
                shadow = statusShadow,
            )

            Row(
                modifier = Modifier.graphicsLayer {
                    alpha = topStatusAlpha
                    translationY = topStatusShiftYPx
                },
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(7.dp),
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(5.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(6.dp)
                            .drawBehind {
                                drawCircle(color = dotColor.copy(alpha = 0.45f), radius = size.minDimension * 0.95f)
                            }
                            .clip(CircleShape)
                            .background(dotColor),
                    )
                    Text(
                        text = if (rttMs >= 0L) "$rttMs ms" else "--",
                        style = statusTextStyle,
                    )
                }
                StatusSep(statusShadow)
                Text(connLabel, style = statusTextStyle)
                StatusSep(statusShadow)
                Text(state.stats.codecLabel, style = statusTextStyle)
                if (resPart.isNotEmpty()) {
                    StatusSep(statusShadow)
                    Text(resPart, style = statusTextStyle)
                }
                if (fpsPart.isNotEmpty()) {
                    StatusSep(statusShadow)
                    Text(fpsPart, style = statusTextStyle)
                }
            }

            if (state.stats.remoteInputBlocked) {
                val reasonMsg = when (state.stats.remoteInputBlockReason) {
                    PlayfastNative.INPUT_BLOCK_LOCAL_USER ->
                        "被控端正在本地操作（${(state.stats.remoteInputBlockRemainingMs + 999) / 1000}s 后恢复远控）"
                    PlayfastNative.INPUT_BLOCK_VIEW_ONLY -> "当前为仅观看模式（被控端未允许输入注入）"
                    PlayfastNative.INPUT_BLOCK_ELEVATED -> "前台为管理员窗口（Windows UIPI 拦截，需被控端启用 SYSTEM 服务）"
                    PlayfastNative.INPUT_BLOCK_DESKTOP_INACCESSIBLE -> "被控端处于锁屏或 UAC 安全桌面"
                    else -> "远端暂时暂停接收输入"
                }
                FrostedBannerPill(text = reasonMsg, accentColor = Color(0xFFFFD05A))
            }
            if (state.networkNotice.isNotEmpty()) {
                FrostedBannerPill(text = state.networkNotice, accentColor = Color(0xFF7CC0FF))
            }
            if (state.statusToast.isNotEmpty()) {
                FrostedBannerPill(text = state.statusToast, accentColor = Color(0xFF5EE69A))
            }
            if (state.stats.remoteLocked) {
                FlowRow(
                    modifier = Modifier
                        .widthIn(max = 520.dp)
                        .clip(RoundedCornerShape(16.dp))
                        .background(Color(0xCC161B26))
                        .border(
                            1.dp,
                            if (state.unlockError) Color(0xFFFF7B72).copy(alpha = 0.65f)
                            else Color(0xFF0A84FF).copy(alpha = 0.65f),
                            RoundedCornerShape(16.dp),
                        )
                        .padding(horizontal = 10.dp, vertical = 6.dp),
                    horizontalArrangement = Arrangement.spacedBy(7.dp),
                    verticalArrangement = Arrangement.spacedBy(5.dp),
                    itemVerticalAlignment = Alignment.CenterVertically,
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Icon(
                            imageVector = Icons.Default.Lock,
                            contentDescription = null,
                            tint = if (state.unlockError) Color(0xFFFF7B72) else Color(0xFF78BEFF),
                            modifier = Modifier.size(13.dp),
                        )
                        Text(
                            text = when {
                                !state.stats.remoteCanUnlock -> "远端已锁屏（需被控端运行系统服务）"
                                state.unlockStatusText.isNotEmpty() -> state.unlockStatusText
                                state.hasUnlockSecret -> "远端已锁定（已保存本地凭据）"
                                else -> "远端已锁定（未设置解锁凭据）"
                            },
                            color = Color.White,
                            fontSize = 11.sp,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    if (state.stats.remoteCanUnlock && state.hasUnlockSecret) {
                        FrostedKeyPill(
                            label = if (state.unlockBusy) "解锁中…" else "一键解锁",
                            active = !state.unlockBusy,
                            monospace = false,
                            onClick = { if (!state.unlockBusy) viewModel.unlockRemoteNow(false) },
                        )
                    }
                    if (state.stats.remoteCanUnlock) {
                        FrostedKeyPill(
                            label = if (state.hasUnlockSecret) "改密" else "设置解锁",
                            active = false,
                            monospace = false,
                            onClick = { if (!state.unlockBusy) showUnlockDialog = true },
                        )
                        FrostedKeyPill(
                            label = "Ctrl+Alt+Del",
                            active = false,
                            monospace = true,
                            onClick = { viewModel.sendRemoteCtrlAltDel() },
                        )
                    }
                }
            }
        }

        // 6) Zone 2: 左上全悬浮毛玻璃菜单圆球 -> C3 原地灵动舒展为 C1 2×4 网格毛玻璃面板
        val menuOrbSizeDp = 38.dp
        val menuOrbSizePx = with(density) { menuOrbSizeDp.toPx() }
        val menuEdgeXGapPx = with(density) { 12.dp.toPx() }
        val menuEdgeYGapPx = with(density) { 12.dp.toPx() }
        val menuDragThresholdPx = with(density) { 8.dp.toPx() }
        val menuPanelWidthDp = minOf(252.dp, maxWidth - 24.dp).coerceAtLeast(216.dp)
        val menuPanelWidthPx = with(density) { menuPanelWidthDp.toPx() }
        val maxMenuHeightDp = (maxHeight - 24.dp).coerceAtLeast(180.dp)
        val desiredMenuHeightDp = when (inlineSection) {
            "resolution" -> 420.dp
            "bitrate" -> 390.dp
            "codec", "display", "shortcuts" -> 300.dp
            else -> 250.dp
        }
        val menuEstHeightPx = with(density) { minOf(desiredMenuHeightDp, maxMenuHeightDp).toPx() }

        var menuPosX by remember { mutableFloatStateOf(with(density) { 16.dp.toPx() }) }
        var menuPosY by remember { mutableFloatStateOf(with(density) { 12.dp.toPx() }) }
        var isMenuDragging by remember { mutableStateOf(false) }

        val activeMenuW = if (menuOpen) menuPanelWidthPx else menuOrbSizePx
        val activeMenuH = if (menuOpen) menuEstHeightPx else menuOrbSizePx
        val clampedMenuX = menuPosX.coerceIn(menuEdgeXGapPx, maxOf(menuEdgeXGapPx, containerWPx - activeMenuW - menuEdgeXGapPx))
        val clampedMenuY = menuPosY.coerceIn(menuEdgeYGapPx, maxOf(menuEdgeYGapPx, containerHPx - activeMenuH - menuEdgeYGapPx))

        val animMenuX by animateFloatAsState(
            targetValue = clampedMenuX,
            animationSpec = if (isMenuDragging) snap() else spring(dampingRatio = 0.85f, stiffness = Spring.StiffnessMediumLow),
            label = "menuOrbX",
        )
        val animMenuY by animateFloatAsState(
            targetValue = clampedMenuY,
            animationSpec = if (isMenuDragging) snap() else spring(dampingRatio = 0.85f, stiffness = Spring.StiffnessMediumLow),
            label = "menuOrbY",
        )
        val renderMenuX = if (isMenuDragging) clampedMenuX else animMenuX
        val renderMenuY = if (isMenuDragging) clampedMenuY else animMenuY

        val currentContainerWPx by rememberUpdatedState(containerWPx)
        val currentContainerHPx by rememberUpdatedState(containerHPx)
        val currentOnOpenMenu by rememberUpdatedState {
            if (state.agentState.barExpanded) viewModel.toggleAgentExpand()
            menuOpen = true
        }

        Box(
            modifier = Modifier.offset { IntOffset(renderMenuX.roundToInt(), renderMenuY.roundToInt()) },
        ) {
            AnimatedContent(
                targetState = menuOpen,
                transitionSpec = {
                    (fadeIn(tween(180)) + scaleIn(
                        initialScale = 0.25f,
                        transformOrigin = TransformOrigin(0f, 0f),
                        animationSpec = spring(dampingRatio = 0.82f, stiffness = Spring.StiffnessMedium),
                    )) togetherWith (fadeOut(tween(120)) + scaleOut(
                        targetScale = 0.35f,
                        transformOrigin = TransformOrigin(0f, 0f),
                    ))
                },
                label = "menuOrbToGridMorph",
            ) { expanded ->
                if (!expanded) {
                    Box(
                        modifier = Modifier
                            .size(menuOrbSizeDp)
                            .pointerInput(Unit) {
                                awaitEachGesture {
                                    val down = awaitFirstDown(requireUnconsumed = false)
                                    down.consume()
                                    val startLocalPos = down.position
                                    var totalDx = 0f
                                    var totalDy = 0f
                                    var maxMove = 0f
                                    var draggingNow = false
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
                                            if (maxMove >= menuDragThresholdPx) {
                                                if (!draggingNow) {
                                                    draggingNow = true
                                                    isMenuDragging = true
                                                }
                                                menuPosX = (menuPosX + delta.x).coerceIn(
                                                    menuEdgeXGapPx,
                                                    maxOf(menuEdgeXGapPx, currentContainerWPx - menuOrbSizePx - menuEdgeXGapPx),
                                                )
                                                menuPosY = (menuPosY + delta.y).coerceIn(
                                                    menuEdgeYGapPx,
                                                    maxOf(menuEdgeYGapPx, currentContainerHPx - menuOrbSizePx - menuEdgeYGapPx),
                                                )
                                                change.consume()
                                            }
                                        }
                                    } finally {
                                        isMenuDragging = false
                                    }
                                    if (!draggingNow && maxMove < menuDragThresholdPx) {
                                        currentOnOpenMenu()
                                    }
                                }
                            }
                            .frostedGlass(shape = CircleShape, strong = false),
                        contentAlignment = Alignment.Center,
                    ) {
                        MenuGlyphIcon(color = Color.White.copy(alpha = 0.92f))
                    }
                } else {
                    val panelShape = RoundedCornerShape(24.dp)
                    val availableCodecs = buildList {
                        val mask = state.stats.commonFormatMask
                        if ((mask and SessionStatsSnapshot.FORMAT_BIT_AV1) != 0) add(SessionStatsSnapshot.CODEC_AV1 to "AV1")
                        if ((mask and SessionStatsSnapshot.FORMAT_BIT_HEVC) != 0) add(SessionStatsSnapshot.CODEC_HEVC to "HEVC")
                        if ((mask and SessionStatsSnapshot.FORMAT_BIT_H264) != 0) add(SessionStatsSnapshot.CODEC_H264 to "H.264")
                    }
                    val isRelay = state.activeForceRelay || state.stats.connectionMode == SessionStatsSnapshot.CONN_RELAY
                    val hostTitle = state.stats.peerHostName.ifBlank { state.targetLabel.ifBlank { "远程画面" } }

                    Column(
                        modifier = Modifier
                            .width(menuPanelWidthDp)
                            .heightIn(max = maxMenuHeightDp)
                            .frostedGlass(shape = panelShape, strong = true)
                            .verticalScroll(rememberScrollState())
                            .padding(10.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        // 一体式面板顶栏（左上圆标收起 + 远端主机名 + 编码徽标 + 剪贴板小图标）
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(30.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(28.dp)
                                    .clip(CircleShape)
                                    .background(Color.White.copy(alpha = 0.10f))
                                    .border(1.dp, Color.White.copy(alpha = 0.16f), CircleShape)
                                    .clickable {
                                        menuOpen = false
                                        inlineSection = ""
                                    },
                                contentAlignment = Alignment.Center,
                            ) {
                                Icon(
                                    imageVector = Icons.Default.Close,
                                    contentDescription = "收起菜单",
                                    tint = Color.White.copy(alpha = 0.90f),
                                    modifier = Modifier.size(14.dp),
                                )
                            }
                            Text(
                                text = hostTitle,
                                color = Color(0xFFF5F7FB).copy(alpha = 0.92f),
                                fontSize = 11.5.sp,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                modifier = Modifier.weight(1f),
                            )
                            val canPickCodec = availableCodecs.size > 1
                            Box(
                                modifier = Modifier
                                    .clip(RoundedCornerShape(999.dp))
                                    .background(
                                        if (inlineSection == "codec") Color(0xFF0A84FF).copy(alpha = 0.34f)
                                        else Color.White.copy(alpha = 0.09f),
                                    )
                                    .border(
                                        1.dp,
                                        if (inlineSection == "codec") Color(0xFF78BEFF).copy(alpha = 0.65f)
                                        else Color.White.copy(alpha = 0.14f),
                                        RoundedCornerShape(999.dp),
                                    )
                                    .clickable(enabled = canPickCodec) {
                                        inlineSection = if (inlineSection == "codec") "" else "codec"
                                    }
                                    .padding(horizontal = 7.dp, vertical = 3.dp),
                            ) {
                                Text(
                                    text = state.stats.codecLabel,
                                    color = Color(0xFFE6EEFA),
                                    fontSize = 10.sp,
                                    fontWeight = FontWeight.SemiBold,
                                    fontFamily = FontFamily.Monospace,
                                )
                            }
                            PanelMicroIcon(
                                icon = Icons.Default.ContentCopy,
                                desc = "推送本机剪贴板",
                                onClick = { viewModel.pushLocalClipboard(silent = false) },
                            )
                            PanelMicroIcon(
                                icon = Icons.Default.ContentPaste,
                                desc = "拉取远端剪贴板",
                                onClick = { viewModel.pullRemoteClipboard() },
                            )
                            if (!state.agentState.isConfigured) {
                                PanelMicroIcon(
                                    icon = Icons.Default.AutoAwesome,
                                    desc = "配置 AI 助手",
                                    tint = Color(0xFF8CC8FF),
                                    onClick = {
                                        menuOpen = false
                                        inlineSection = ""
                                        showAgentSettingsDialog = true
                                    },
                                )
                            }
                        }

                        // 画质快捷芯片条（分辨率 / 码率 / 编码格式）
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                        ) {
                            val resBadgeLabel = when (state.resolutionMode) {
                                "adaptive" -> "自适应"
                                "cap_2160p" -> "4K"
                                "cap_1440p" -> "2K"
                                "cap_1080p" -> "1080p"
                                "cap_720p" -> "720p"
                                else -> "原生"
                            }
                            val brMbps = (state.bitrateKbps / 1000).coerceIn(2, 100)
                            val brBadgeLabel = if (state.bitrateMode == "fixed") "固定 ${brMbps}M" else "${brMbps}M"

                            FrostedKeyPill(
                                label = "分辨率·$resBadgeLabel",
                                active = inlineSection == "resolution" || state.displayModeModified,
                                monospace = false,
                                onClick = {
                                    inlineSection = if (inlineSection == "resolution") "" else "resolution"
                                },
                            )
                            FrostedKeyPill(
                                label = "码率·$brBadgeLabel",
                                active = inlineSection == "bitrate" || state.bitrateMode == "fixed",
                                monospace = false,
                                onClick = {
                                    inlineSection = if (inlineSection == "bitrate") "" else "bitrate"
                                },
                            )
                        }

                        // 内联子展开区（编码 / 分辨率 / 码率 / 显示器 / 组合快捷键）
                        AnimatedVisibility(visible = inlineSection.isNotEmpty()) {
                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(13.dp))
                                    .background(Color.White.copy(alpha = 0.05f))
                                    .border(1.dp, Color.White.copy(alpha = 0.10f), RoundedCornerShape(13.dp))
                                    .padding(8.dp),
                                verticalArrangement = Arrangement.spacedBy(7.dp),
                            ) {
                                when (inlineSection) {
                                    "codec" -> FlowRow(
                                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                                        verticalArrangement = Arrangement.spacedBy(6.dp),
                                    ) {
                                        availableCodecs.forEach { (code, name) ->
                                            FrostedKeyPill(
                                                label = name,
                                                active = state.stats.negotiatedCodec == code,
                                                onClick = {
                                                    inlineSection = ""
                                                    viewModel.selectCodec(code)
                                                },
                                            )
                                        }
                                    }
                                    "resolution" -> {
                                        Text(
                                            text = "画面分辨率模式",
                                            color = Color.White.copy(alpha = 0.65f),
                                            fontSize = 10.sp,
                                        )
                                        FlowRow(
                                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                                            verticalArrangement = Arrangement.spacedBy(5.dp),
                                        ) {
                                            listOf(
                                                "native" to "原生物理",
                                                "adaptive" to "自适应窗口",
                                                "cap_2160p" to "上限 4K",
                                                "cap_1440p" to "上限 2K",
                                                "cap_1080p" to "上限 1080p",
                                                "cap_720p" to "上限 720p",
                                            ).forEach { (id, label) ->
                                                FrostedKeyPill(
                                                    label = label,
                                                    active = state.resolutionMode == id,
                                                    monospace = false,
                                                    onClick = { viewModel.setResolutionMode(id) },
                                                )
                                            }
                                        }
                                        if (state.displayModes.isNotEmpty()) {
                                            val activeDisp = state.displays.firstOrNull { it.index == state.activeDisplayIndex }
                                            val physW = activeDisp?.width ?: state.stats.frameWidth
                                            val physH = activeDisp?.height ?: state.stats.frameHeight
                                            Text(
                                                text = "远端系统分辨率（断连自动恢复）",
                                                color = Color.White.copy(alpha = 0.65f),
                                                fontSize = 10.sp,
                                            )
                                            FlowRow(
                                                horizontalArrangement = Arrangement.spacedBy(5.dp),
                                                verticalArrangement = Arrangement.spacedBy(5.dp),
                                            ) {
                                                val matchedLocal = state.displayModes.firstOrNull {
                                                    it.width == state.localScreenWidth && it.height == state.localScreenHeight
                                                }
                                                if (matchedLocal != null && (matchedLocal.width != physW || matchedLocal.height != physH)) {
                                                    FrostedKeyPill(
                                                        label = "适配本机 ${matchedLocal.width}×${matchedLocal.height}",
                                                        active = true,
                                                        monospace = false,
                                                        onClick = {
                                                            viewModel.setRemoteDisplayMode(
                                                                matchedLocal.width,
                                                                matchedLocal.height,
                                                                matchedLocal.refreshHz,
                                                            )
                                                        },
                                                    )
                                                }
                                                if (state.displayModeModified) {
                                                    val origTag = if (state.originalPhysicalWidth > 0 && state.originalPhysicalHeight > 0) {
                                                        "恢复原分辨率 ${state.originalPhysicalWidth}×${state.originalPhysicalHeight}"
                                                    } else {
                                                        "恢复原分辨率"
                                                    }
                                                    FrostedKeyPill(
                                                        label = origTag,
                                                        active = true,
                                                        monospace = false,
                                                        onClick = { viewModel.restoreRemoteDisplayMode() },
                                                    )
                                                }
                                                state.displayModes.take(10).forEach { mode ->
                                                    FrostedKeyPill(
                                                        label = "${mode.width}×${mode.height}",
                                                        active = mode.width == physW && mode.height == physH,
                                                        onClick = {
                                                            viewModel.setRemoteDisplayMode(
                                                                mode.width,
                                                                mode.height,
                                                                mode.refreshHz,
                                                            )
                                                        },
                                                    )
                                                }
                                            }
                                        }
                                    }
                                    "bitrate" -> {
                                        var sliderMbps by remember(state.bitrateKbps) {
                                            mutableFloatStateOf((state.bitrateKbps / 1000f).coerceIn(2f, 100f))
                                        }
                                        Row(
                                            modifier = Modifier.fillMaxWidth(),
                                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                                        ) {
                                            FrostedKeyPill(
                                                label = "自适应 ABR",
                                                active = state.bitrateMode != "fixed",
                                                monospace = false,
                                                onClick = { viewModel.setRemoteBitrate(state.bitrateKbps, fixedMode = false) },
                                            )
                                            FrostedKeyPill(
                                                label = "固定码率",
                                                active = state.bitrateMode == "fixed",
                                                monospace = false,
                                                onClick = { viewModel.setRemoteBitrate(state.bitrateKbps, fixedMode = true) },
                                            )
                                        }
                                        FlowRow(
                                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                                            verticalArrangement = Arrangement.spacedBy(5.dp),
                                        ) {
                                            listOf(
                                                4000 to "4M",
                                                8000 to "8M",
                                                15000 to "15M",
                                                20000 to "20M",
                                                35000 to "35M",
                                                50000 to "50M",
                                            ).forEach { (kbps, tag) ->
                                                FrostedKeyPill(
                                                    label = tag,
                                                    active = (state.bitrateKbps / 1000) == (kbps / 1000),
                                                    onClick = {
                                                        sliderMbps = kbps / 1000f
                                                        viewModel.setRemoteBitrate(kbps, state.bitrateMode == "fixed")
                                                    },
                                                )
                                            }
                                        }
                                        Row(
                                            modifier = Modifier.fillMaxWidth(),
                                            verticalAlignment = Alignment.CenterVertically,
                                            horizontalArrangement = Arrangement.SpaceBetween,
                                        ) {
                                            Text(
                                                text = if (state.bitrateMode == "fixed") "固定目标" else "码率上限",
                                                color = Color.White.copy(alpha = 0.72f),
                                                fontSize = 10.sp,
                                            )
                                            val rxSuffix = if (state.stats.rxBitrateKbps > 0) {
                                                " · 实时 ${"%.1f".format(state.stats.rxBitrateKbps / 1000f)}M"
                                            } else {
                                                ""
                                            }
                                            Text(
                                                text = "${sliderMbps.roundToInt()} Mbps$rxSuffix",
                                                color = Color.White,
                                                fontSize = 10.5.sp,
                                                fontWeight = FontWeight.SemiBold,
                                                fontFamily = FontFamily.Monospace,
                                            )
                                        }
                                        Slider(
                                            value = sliderMbps,
                                            onValueChange = { sliderMbps = it },
                                            onValueChangeFinished = {
                                                viewModel.setRemoteBitrate(
                                                    sliderMbps.roundToInt() * 1000,
                                                    state.bitrateMode == "fixed",
                                                )
                                            },
                                            valueRange = 2f..100f,
                                            steps = 97,
                                            colors = SliderDefaults.colors(
                                                thumbColor = Color(0xFF0A84FF),
                                                activeTrackColor = Color(0xFF0A84FF),
                                                inactiveTrackColor = Color.White.copy(alpha = 0.22f),
                                            ),
                                            modifier = Modifier.fillMaxWidth().height(26.dp),
                                        )
                                    }
                                    "display" -> FlowRow(
                                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                                        verticalArrangement = Arrangement.spacedBy(6.dp),
                                    ) {
                                        state.displays.forEach { disp ->
                                            val label = "屏${disp.index + 1}" + if (disp.primary) " 主屏" else ""
                                            FrostedKeyPill(
                                                label = label,
                                                active = disp.index == state.activeDisplayIndex,
                                                monospace = false,
                                                onClick = {
                                                    inlineSection = ""
                                                    viewModel.selectDisplay(disp.index)
                                                },
                                            )
                                        }
                                    }
                                    "shortcuts" -> FlowRow(
                                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                                        verticalArrangement = Arrangement.spacedBy(6.dp),
                                    ) {
                                        FrostedKeyPill(label = "Alt+Tab", onClick = {
                                            viewModel.sendKeyCombo(HidKeyMap.SC_LALT, HidKeyMap.SC_TAB)
                                            menuOpen = false
                                            inlineSection = ""
                                        })
                                        FrostedKeyPill(label = "Win+D", onClick = {
                                            viewModel.sendKeyCombo(HidKeyMap.SC_LGUI, HidKeyMap.SC_D)
                                            menuOpen = false
                                            inlineSection = ""
                                        })
                                        FrostedKeyPill(label = "C-A-Del", onClick = {
                                            if (state.stats.remoteCanUnlock) {
                                                viewModel.sendRemoteCtrlAltDel()
                                            } else {
                                                viewModel.sendKeyCombo(HidKeyMap.SC_LCTRL, HidKeyMap.SC_LALT, HidKeyMap.SC_DELETE)
                                            }
                                            menuOpen = false
                                            inlineSection = ""
                                        })
                                    }
                                }
                            }
                        }

                        // C1 2×4 圆角毛玻璃网格主体
                        Column(verticalArrangement = Arrangement.spacedBy(7.dp)) {
                            Row(horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                                FrostedGridTile(
                                    label = if (state.touchMode == TouchMode.TOUCHPAD) "触控板" else "直触",
                                    icon = if (state.touchMode == TouchMode.TOUCHPAD) Icons.Default.Mouse else Icons.Default.TouchApp,
                                    active = state.touchMode == TouchMode.TOUCHPAD,
                                    onClick = { viewModel.toggleTouchMode() },
                                    modifier = Modifier.weight(1f),
                                )
                                FrostedGridTile(
                                    label = "键盘",
                                    icon = Icons.Default.Keyboard,
                                    active = showKeyboardBar,
                                    onClick = {
                                        showKeyboardBar = !showKeyboardBar
                                        menuOpen = false
                                        inlineSection = ""
                                    },
                                    modifier = Modifier.weight(1f),
                                )
                            }

                            Row(horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                                if (state.displays.size > 1) {
                                    FrostedGridTile(
                                        label = "屏 ${state.activeDisplayIndex + 1}/${state.displays.size}",
                                        icon = Icons.Default.DisplaySettings,
                                        active = inlineSection == "display",
                                        onClick = {
                                            inlineSection = if (inlineSection == "display") "" else "display"
                                        },
                                        modifier = Modifier.weight(1f),
                                    )
                                } else {
                                    val zoomed = state.viewport.scale > 1.05f
                                    FrostedGridTile(
                                        label = if (zoomed) "${"%.1f".format(state.viewport.scale)}x" else "适应窗口",
                                        icon = Icons.Default.ZoomOutMap,
                                        active = zoomed,
                                        onClick = { viewModel.resetZoom() },
                                        modifier = Modifier.weight(1f),
                                    )
                                }
                                FrostedGridTile(
                                    label = "1:1",
                                    icon = Icons.Default.FullscreenExit,
                                    active = viewModel.isOneToOneZoom(),
                                    onClick = { viewModel.toggleOneToOneZoom() },
                                    modifier = Modifier.weight(1f),
                                )
                            }

                            Row(horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                                FrostedGridTile(
                                    label = if (state.muted) "已静音" else "声音",
                                    icon = if (state.muted) Icons.AutoMirrored.Filled.VolumeOff else Icons.AutoMirrored.Filled.VolumeUp,
                                    active = state.muted,
                                    onClick = { viewModel.toggleMute() },
                                    modifier = Modifier.weight(1f),
                                )
                                FrostedGridTile(
                                    label = "快捷键",
                                    icon = Icons.Default.Bolt,
                                    active = inlineSection == "shortcuts",
                                    onClick = {
                                        inlineSection = if (inlineSection == "shortcuts") "" else "shortcuts"
                                    },
                                    modifier = Modifier.weight(1f),
                                )
                            }

                            Row(horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                                val relayLabel = when {
                                    !state.isServerMode -> "IP直连"
                                    state.connectionSwitching -> "切换中…"
                                    isRelay -> "切直连"
                                    else -> "切中继"
                                }
                                FrostedGridTile(
                                    label = relayLabel,
                                    icon = Icons.Default.SwapHoriz,
                                    active = state.isServerMode && isRelay,
                                    enabled = state.isServerMode && !state.connectionSwitching,
                                    onClick = {
                                        menuOpen = false
                                        inlineSection = ""
                                        viewModel.switchConnectionPath(forceRelay = !isRelay)
                                    },
                                    modifier = Modifier.weight(1f),
                                )
                                FrostedGridTile(
                                    label = "断开",
                                    icon = Icons.Default.PowerSettingsNew,
                                    danger = true,
                                    onClick = {
                                        menuOpen = false
                                        inlineSection = ""
                                        showCloseConfirm = true
                                    },
                                    modifier = Modifier.weight(1f),
                                )
                            }
                        }
                    }
                }
            }
        }

        // 7) Zone 3: 左侧全悬浮毛玻璃 AI 圆球 / 原地单行输入胶囊
        AgentFloatingOrbAndCapsule(
            agentState = state.agentState,
            containerWidthPx = containerWPx,
            containerHeightPx = containerHPx,
            onWillExpand = {
                menuOpen = false
                inlineSection = ""
            },
            onToggleExpand = { viewModel.toggleAgentExpand() },
            onToggleLive = onRequestMicPermissionAndToggleLive,
            onStartPushToTalk = onRequestMicPermissionAndStartPtt,
            onFinishPushToTalk = { cancelled -> viewModel.finishAgentPushToTalk(cancelled = cancelled) },
            onSendText = { viewModel.sendAgentText(it) },
            onSetGoal = { text, startNow -> viewModel.setAgentGoal(text, startNow) },
            onToggleGoalRunning = { viewModel.toggleAgentGoalRunning() },
            onClearGoal = { viewModel.clearAgentGoal() },
            onStopActiveTask = { viewModel.stopAgentTask(pauseLive = false) },
            onOpenHistory = { showAgentHistoryDialog = true },
            onInputFocusChanged = { focused ->
                aiInputFocused = focused
            },
            onUndoPlaybookToast = { viewModel.undoAgentPlaybookToast() },
            onDismissPlaybookToast = { viewModel.dismissAgentPlaybookToast() },
        )

        // 8) Zone 4: 底部居中透明羽化悬浮字幕（100% 点击穿透）
        AgentFloatingSubtitle(
            agentState = state.agentState,
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .imePadding()
                .padding(horizontal = 24.dp)
                .padding(bottom = if (showKeyboardBar) 102.dp else 46.dp),
        )

        // 9) 按需呼出的全悬浮圆角毛玻璃软键盘修饰条与单行输入胶囊（仅点击“键盘”时出现）
        AnimatedVisibility(
            visible = showKeyboardBar,
            enter = fadeIn(tween(170)) + scaleIn(initialScale = 0.96f),
            exit = fadeOut(tween(140)) + scaleOut(targetScale = 0.96f),
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .fillMaxWidth()
                .imePadding()
                .padding(horizontal = 12.dp, vertical = 12.dp),
        ) {
            DisposableEffect(Unit) {
                onDispose { kbdInputFocused = false }
            }
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                // 上层：Sticky 修饰键与方向/功能键胶囊条
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .frostedGlass(shape = RoundedCornerShape(999.dp), strong = true)
                        .padding(horizontal = 8.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(5.dp),
                ) {
                    Row(
                        modifier = Modifier
                            .weight(1f)
                            .horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(5.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        FrostedKeyPill("Ctrl", state.stickyCtrl, onClick = { viewModel.toggleStickyModifier(HidKeyMap.SC_LCTRL) })
                        FrostedKeyPill("Alt", state.stickyAlt, onClick = { viewModel.toggleStickyModifier(HidKeyMap.SC_LALT) })
                        FrostedKeyPill("Shift", state.stickyShift, onClick = { viewModel.toggleStickyModifier(HidKeyMap.SC_LSHIFT) })
                        FrostedKeyPill("Win", state.stickyWin, onClick = { viewModel.toggleStickyModifier(HidKeyMap.SC_LGUI) })
                        FrostedKeyPill("Esc", onClick = { viewModel.tapHidKey(HidKeyMap.SC_ESCAPE) })
                        FrostedKeyPill("Tab", onClick = { viewModel.tapHidKey(HidKeyMap.SC_TAB) })
                        FrostedKeyPill("⌫", onClick = { viewModel.tapHidKey(HidKeyMap.SC_BACKSPACE) })
                        FrostedKeyPill("Del", onClick = { viewModel.tapHidKey(HidKeyMap.SC_DELETE) })
                        FrostedKeyPill("↵", onClick = { viewModel.tapHidKey(HidKeyMap.SC_ENTER) })
                        FrostedKeyPill("←", onClick = { viewModel.tapHidKey(HidKeyMap.SC_LEFT) })
                        FrostedKeyPill("↑", onClick = { viewModel.tapHidKey(HidKeyMap.SC_UP) })
                        FrostedKeyPill("↓", onClick = { viewModel.tapHidKey(HidKeyMap.SC_DOWN) })
                        FrostedKeyPill("→", onClick = { viewModel.tapHidKey(HidKeyMap.SC_RIGHT) })
                    }
                    Box(
                        modifier = Modifier
                            .size(28.dp)
                            .clip(CircleShape)
                            .background(Color.White.copy(alpha = 0.12f))
                            .clickable { showKeyboardBar = false },
                        contentAlignment = Alignment.Center,
                    ) {
                        Icon(
                            imageVector = Icons.Default.Close,
                            contentDescription = "收起键盘",
                            tint = Color.White,
                            modifier = Modifier.size(15.dp),
                        )
                    }
                }

                // 下层：紧凑圆角毛玻璃输入胶囊（支持纯 ASCII 直打与中文剪贴板上屏）
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(40.dp)
                        .frostedGlass(shape = RoundedCornerShape(999.dp), strong = true)
                        .padding(start = 14.dp, end = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Box(modifier = Modifier.weight(1f), contentAlignment = Alignment.CenterStart) {
                        if (textInput.isEmpty()) {
                            Text(
                                text = "输入中英文或命令，回车上屏…",
                                color = Color(0xFFF0F5FF).copy(alpha = 0.52f),
                                fontSize = 12.5.sp,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                        BasicTextField(
                            value = textInput,
                            onValueChange = { textInput = it },
                            singleLine = true,
                            textStyle = TextStyle(color = Color(0xFFF5F7FB), fontSize = 13.sp),
                            cursorBrush = SolidColor(Color(0xFF0A84FF)),
                            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                            keyboardActions = KeyboardActions(
                                onSend = {
                                    if (textInput.isNotEmpty()) {
                                        viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = false)
                                        textInput = ""
                                    }
                                },
                                onDone = {
                                    if (textInput.isNotEmpty()) {
                                        viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = false)
                                        textInput = ""
                                    }
                                },
                            ),
                            modifier = Modifier
                                .fillMaxWidth()
                                .focusRequester(kbdFocusRequester)
                                .onFocusChanged { focusState ->
                                    kbdInputFocused = focusState.isFocused
                                }
                                .onPreviewKeyEvent { ev ->
                                    if (ev.type == KeyEventType.KeyDown &&
                                        (ev.key == Key.Enter || ev.key == Key.NumPadEnter)
                                    ) {
                                        if (textInput.isNotEmpty()) {
                                            viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = false)
                                            textInput = ""
                                        }
                                        true
                                    } else {
                                        false
                                    }
                                },
                        )
                    }
                    FrostedKeyPill(
                        label = "粘贴",
                        monospace = false,
                        onClick = {
                            if (textInput.isNotEmpty()) {
                                viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = true)
                                textInput = ""
                            }
                        },
                    )
                    Box(
                        modifier = Modifier
                            .size(28.dp)
                            .clip(CircleShape)
                            .background(Color(0xFF0A84FF).copy(alpha = 0.90f))
                            .border(1.dp, Color.White.copy(alpha = 0.24f), CircleShape)
                            .clickable {
                                if (textInput.isNotEmpty()) {
                                    viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = false)
                                    textInput = ""
                                }
                            },
                        contentAlignment = Alignment.Center,
                    ) {
                        Icon(
                            imageVector = Icons.Default.ArrowUpward,
                            contentDescription = "发送",
                            tint = Color.White,
                            modifier = Modifier.size(15.dp),
                        )
                    }
                }
            }
        }

        if (showAgentSettingsDialog) {
            AgentSettingsDialog(
                settings = state.agentSettings,
                saveNotice = state.agentState.saveNotice,
                saveNoticeOk = state.agentState.saveNoticeOk,
                saving = state.agentState.savingConfig,
                onDismiss = {
                    showAgentSettingsDialog = false
                },
                onSave = { req -> viewModel.saveAgentSettings(req) },
                playbookCount = state.agentState.playbookCount,
                onClearPlaybook = { viewModel.clearAgentPlaybook() },
                onResolveSavedChannelKey = { cid -> viewModel.resolveSavedAgentChannelKey(cid) },
            )
        }

        if (showAgentHistoryDialog) {
            AgentHistoryDialog(
                agentState = state.agentState,
                onDismiss = { showAgentHistoryDialog = false },
                onClearCompleted = { viewModel.clearAgentCompletedTasks() },
                onRerunTask = {
                    showAgentHistoryDialog = false
                    viewModel.rerunAgentTask(it)
                },
                onStopActiveTask = { viewModel.stopAgentTask(pauseLive = false) },
            )
        }

        // 断开远程连接二次确认弹窗（严格对齐桌面 app/CloseRemoteDialog.qml）
        if (showUnlockDialog) {
            var secret by remember { mutableStateOf("") }
            var showSecret by remember { mutableStateOf(false) }
            var kind by remember { mutableStateOf(state.unlockKind.ifBlank { "password" }) }
            var saveLocal by remember { mutableStateOf(true) }
            var unlockInputError by remember { mutableStateOf("") }
            AlertDialog(
                onDismissRequest = { showUnlockDialog = false },
                containerColor = palette.panel,
                title = { Text("远程锁屏解锁", color = palette.ink, fontWeight = FontWeight.SemiBold) },
                text = {
                    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                        Text(
                            "仅通过 Android Keystore 加密保存在本机，绝不保存在被控端。",
                            fontSize = 12.sp,
                            color = palette.muted,
                        )
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            listOf("password" to "系统密码", "pin" to "PIN 码").forEach { (id, label) ->
                                val selected = kind == id
                                Box(
                                    modifier = Modifier
                                        .weight(1f)
                                        .clip(RoundedCornerShape(8.dp))
                                        .background(if (selected) palette.accent.copy(alpha = 0.18f) else palette.inset)
                                        .border(
                                            if (selected) 1.5.dp else 1.dp,
                                            if (selected) palette.accent else palette.line,
                                            RoundedCornerShape(8.dp),
                                        )
                                        .clickable { kind = id }
                                        .padding(vertical = 7.dp),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    Text(label, fontSize = 12.sp, color = if (selected) palette.accent else palette.ink)
                                }
                            }
                        }
                        OutlinedTextField(
                            value = secret,
                            onValueChange = {
                                secret = it.take(256)
                                unlockInputError = ""
                            },
                            singleLine = true,
                            label = { Text(if (kind == "pin") "输入 PIN 码" else "输入登录密码") },
                            visualTransformation = if (showSecret) VisualTransformation.None else PasswordVisualTransformation(),
                            trailingIcon = {
                                IconButton(onClick = { showSecret = !showSecret }) {
                                    Icon(
                                        imageVector = if (showSecret) Icons.Default.Visibility else Icons.Default.VisibilityOff,
                                        contentDescription = if (showSecret) "隐藏密码" else "显示密码",
                                        tint = palette.muted,
                                    )
                                }
                            },
                            modifier = Modifier.fillMaxWidth(),
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            Text("保存在本机并默认自动解锁", fontSize = 12.sp, color = palette.ink)
                            Switch(checked = saveLocal, onCheckedChange = { saveLocal = it })
                        }
                        if (unlockInputError.isNotEmpty()) {
                            Text(unlockInputError, fontSize = 12.sp, color = palette.dangerInk)
                        }
                    }
                },
                confirmButton = {
                    Button(
                        enabled = secret.isNotEmpty(),
                        onClick = {
                            val utf8Bytes = secret.toByteArray(Charsets.UTF_8).size
                            if (utf8Bytes > 128) {
                                unlockInputError = "解锁密码/PIN UTF-8 长度不能超过 128 字节（当前 $utf8Bytes 字节）"
                                return@Button
                            }
                            if (!DeviceHistoryLogic.isValidUnlockSecret(secret)) {
                                unlockInputError = "解锁密码/PIN 格式无效（不可包含换行或控制字符，且不超过 128 字节）"
                                return@Button
                            }
                            val s = secret
                            secret = ""
                            unlockInputError = ""
                            showUnlockDialog = false
                            viewModel.unlockRemoteWithSecret(s, kind, saveLocal, saveLocal, false)
                        },
                        colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                    ) { Text("立即解锁") }
                },
                dismissButton = {
                    TextButton(onClick = { showUnlockDialog = false }) { Text("取消", color = palette.muted) }
                },
            )
        }

    if (showCloseConfirm) {
            AlertDialog(
                onDismissRequest = { showCloseConfirm = false },
                containerColor = palette.panel,
                title = { Text("断开远程连接", color = palette.ink) },
                text = {
                    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                        Text("确定要结束当前远程会话吗？", fontSize = 13.sp, color = palette.muted)
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(10.dp))
                                .background(palette.inset)
                                .border(1.dp, palette.line, RoundedCornerShape(10.dp))
                                .padding(12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(10.dp),
                        ) {
                            PlatformGlyphIcon(
                                platform = state.stats.peerPlatform,
                                tint = palette.accent,
                                modifier = Modifier.size(22.dp),
                            )
                            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                                Text(
                                    text = state.stats.peerHostName.ifBlank { state.targetLabel.ifBlank { "远程画面" } },
                                    fontSize = 14.sp,
                                    fontWeight = FontWeight.SemiBold,
                                    color = palette.ink,
                                )
                                Text(
                                    text = if (state.stats.connected) "已连接" else "正在连接…",
                                    fontSize = 12.sp,
                                    color = palette.muted,
                                )
                            }
                        }
                    }
                },
                confirmButton = {
                    Button(
                        onClick = {
                            showCloseConfirm = false
                            onDisconnect()
                        },
                        colors = ButtonDefaults.buttonColors(containerColor = palette.dangerFill, contentColor = Color.White),
                    ) {
                        Text("断开连接")
                    }
                },
                dismissButton = {
                    TextButton(onClick = { showCloseConfirm = false }) {
                        Text("取消", color = palette.muted)
                    }
                },
            )
        }
    }
}

@Composable
private fun StatusSep(shadow: Shadow) {
    Text(
        text = "·",
        style = TextStyle(
            color = Color(0xFFF8FAFF).copy(alpha = 0.40f),
            fontSize = 11.sp,
            fontFamily = FontFamily.Monospace,
            shadow = shadow,
        ),
    )
}

@Composable
private fun FrostedBannerPill(text: String, accentColor: Color) {
    Box(
        modifier = Modifier
            .frostedGlass(
                shape = RoundedCornerShape(999.dp),
                strong = true,
                tintOverride = Color(0xFF141824).copy(alpha = 0.72f),
            )
            .padding(horizontal = 13.dp, vertical = 5.dp),
    ) {
        Text(
            text = text,
            color = accentColor,
            fontSize = 11.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 2,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
private fun PanelMicroIcon(
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    desc: String,
    tint: Color = Color(0xFFE6EEFA).copy(alpha = 0.85f),
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .size(26.dp)
            .clip(CircleShape)
            .background(Color.White.copy(alpha = 0.08f))
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Icon(
            imageVector = icon,
            contentDescription = desc,
            tint = tint,
            modifier = Modifier.size(13.dp),
        )
    }
}

@Composable
private fun MenuGlyphIcon(color: Color) {
    Canvas(modifier = Modifier.size(16.dp)) {
        val stroke = 1.8.dp.toPx()
        val left = size.width * 0.14f
        val right = size.width * 0.86f
        val shortRight = size.width * 0.62f
        drawLine(color, Offset(left, size.height * 0.25f), Offset(right, size.height * 0.25f), stroke, StrokeCap.Round)
        drawLine(color, Offset(left, size.height * 0.50f), Offset(right, size.height * 0.50f), stroke, StrokeCap.Round)
        drawLine(color, Offset(left, size.height * 0.75f), Offset(shortRight, size.height * 0.75f), stroke, StrokeCap.Round)
    }
}

/**
 * 原生 SurfaceView 封装：绑定 SurfaceHolder.Callback 实现零拷贝与旋转/切后台热换绑。
 */
private class RemoteTouchSurfaceView(
    context: Context,
    private val onSurfaceReady: (Surface, Int, Int) -> Unit,
    private val onSurfaceLost: () -> Unit,
    private val touchEngine: TouchInputEngine,
    private val onRawRelativeMouse: (Float, Float) -> Unit,
    private val onRawMouseButton: (Int, Boolean) -> Unit,
    private val onRawMouseWheel: (Float, Float) -> Unit,
) : SurfaceView(context), SurfaceHolder.Callback {

    private var lastMouseButtons = 0
    private val longPressCheck = Runnable {
        touchEngine.checkLongPress(System.currentTimeMillis())
        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
    }

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        holder.addCallback(this)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        val surface = holder.surface
        if (surface.isValid) {
            runCatching { surface.setFrameRate(120f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT) }
            onSurfaceReady(surface, width.coerceAtLeast(1), height.coerceAtLeast(1))
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        val surface = holder.surface
        if (surface.isValid && width > 0 && height > 0) {
            onSurfaceReady(surface, width, height)
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        removeCallbacks(longPressCheck)
        onSurfaceLost()
    }

    override fun onCapturedPointerEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_MOVE -> onRawRelativeMouse(event.x, event.y)
            MotionEvent.ACTION_SCROLL -> {
                onRawMouseWheel(event.getAxisValue(MotionEvent.AXIS_HSCROLL), event.getAxisValue(MotionEvent.AXIS_VSCROLL))
            }
            MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                val nowBtns = event.buttonState
                val diff = nowBtns xor lastMouseButtons
                lastMouseButtons = nowBtns
                if ((diff and MotionEvent.BUTTON_PRIMARY) != 0) onRawMouseButton(PlayfastNative.MOUSE_LEFT, (nowBtns and MotionEvent.BUTTON_PRIMARY) != 0)
                if ((diff and MotionEvent.BUTTON_SECONDARY) != 0) onRawMouseButton(PlayfastNative.MOUSE_RIGHT, (nowBtns and MotionEvent.BUTTON_SECONDARY) != 0)
                if ((diff and MotionEvent.BUTTON_TERTIARY) != 0) onRawMouseButton(PlayfastNative.MOUSE_MIDDLE, (nowBtns and MotionEvent.BUTTON_TERTIARY) != 0)
            }
        }
        return true
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val now = System.currentTimeMillis()
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                touchEngine.onSingleDown(event.x, event.y, now)
                removeCallbacks(longPressCheck)
                postDelayed(longPressCheck, 430L)
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                removeCallbacks(longPressCheck)
                if (event.pointerCount >= 2) {
                    touchEngine.onSecondDown(event.getX(0), event.getY(0), event.getX(1), event.getY(1))
                }
            }
            MotionEvent.ACTION_MOVE -> {
                if (event.pointerCount >= 2) {
                    touchEngine.onTwoPointerMove(event.getX(0), event.getY(0), event.getX(1), event.getY(1))
                } else {
                    touchEngine.onSingleMove(event.x, event.y, now)
                }
            }
            MotionEvent.ACTION_UP -> {
                removeCallbacks(longPressCheck)
                touchEngine.onUp(now)
            }
            MotionEvent.ACTION_CANCEL -> {
                removeCallbacks(longPressCheck)
                touchEngine.onCancel()
            }
        }
        return true
    }

    override fun performClick(): Boolean {
        super.performClick()
        return true
    }
}
