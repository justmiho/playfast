package com.playfast.android.ui.session

import android.content.Context
import android.graphics.Matrix
import android.graphics.RectF
import android.graphics.SurfaceTexture
import android.os.Build
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.Surface
import android.view.TextureView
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
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.graphics.rememberGraphicsLayer
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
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
import com.playfast.android.ui.components.FrostedSessionChip
import com.playfast.android.ui.components.LocalSessionBackdrop
import com.playfast.android.ui.components.PfButtonSize
import com.playfast.android.ui.components.PfCtaButton
import com.playfast.android.ui.components.PfDeviceGlyph
import com.playfast.android.ui.components.PfGlassButton
import com.playfast.android.ui.components.PfIcon
import com.playfast.android.ui.components.PfIconButton
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfInput
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.PfOptionPill
import com.playfast.android.ui.components.PfSegmentedControl
import com.playfast.android.ui.components.PfSelect
import com.playfast.android.ui.components.PfSlider
import com.playfast.android.ui.components.PfSwitch
import com.playfast.android.ui.components.PfWallpaper
import com.playfast.android.ui.components.SessionBackdropState
import com.playfast.android.ui.components.buildNdFrostedRenderEffect
import com.playfast.android.ui.components.frostedGlass
import com.playfast.android.ui.components.pfInset
import com.playfast.android.ui.components.sessionOverlayShadow
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.PfGlassOptics
import com.playfast.android.ui.theme.glassLatencyTierColor
import com.playfast.android.ui.theme.tabular
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt
import kotlinx.coroutines.delay

/**
 * 1:1 复刻 playfast_c_full_prototype.html `mSession(o)` 横屏远控会话页：
 * - 底层 AMediaCodec -> SurfaceView (HWC 真零拷贝直出，overlay 层严禁 blur)；
 * - 连接首帧前 `.cover` (`r-connecting`) 液态壁纸加载遮罩；
 * - 顶部居中 `|` 分隔 `.mstat` 状态栏 + 语义胶囊 `.mbanner` (`ok` / `warn` / `info`) + 锁屏暖琥珀胶囊 `.lockbar`；
 * - 左上 40.dp 菜单球 `.mball` -> 原地展开为 420.dp `4×2` 液态玻璃宫格 `.mpanel`；
 * - 左侧 48.dp 水晶 AI 球 `.aiball` -> 原地展开为 480.dp `.mpill` + `.goal.mgoal` + `.memo` + 无框双行字幕 `.mcap`；
 * - 底部按需呼出的悬浮软键盘条 `.mkbd`（独立修饰键胶囊行 `.mods` + 输入胶囊 `.kin`，呼出时隐藏 AI 球）。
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
    val g = LocalPlayfastGlass.current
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

    val hostTitle = state.stats.peerHostName.ifBlank { state.targetLabel.ifBlank { "远程设备" } }
    val showConnectingCover = !state.connectionSwitching && state.connectionStage != "connected"

    val collapseAllOverlays = {
        menuOpen = false
        inlineSection = ""
        if (state.agentState.barExpanded) {
            viewModel.toggleAgentExpand()
        }
    }

    LaunchedEffect(showAgentSettingsDialog, showAgentHistoryDialog, showUnlockDialog, showCloseConfirm, aiInputFocused, kbdInputFocused) {
        viewModel.setLocalInputCaptured(
            showAgentSettingsDialog || showAgentHistoryDialog || showUnlockDialog ||
                showCloseConfirm || aiInputFocused || kbdInputFocused,
        )
    }
    DisposableEffect(Unit) {
        onDispose { viewModel.setLocalInputCaptured(false) }
    }

    LaunchedEffect(showKeyboardBar) {
        if (showKeyboardBar) {
            if (state.agentState.barExpanded) {
                viewModel.toggleAgentExpand()
            }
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
            showUnlockDialog -> showUnlockDialog = false
            showCloseConfirm -> showCloseConfirm = false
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
        val containerWDp = maxWidth
        val containerHDp = maxHeight
        val containerWPx = with(density) { maxWidth.toPx() }
        val containerHPx = with(density) { maxHeight.toPx() }
        val localLandW = maxOf(
            if (state.localScreenWidth > 0) state.localScreenWidth else containerWPx.roundToInt(),
            if (state.localScreenHeight > 0) state.localScreenHeight else containerHPx.roundToInt(),
        ).coerceAtLeast(640)
        val localLandH = minOf(
            if (state.localScreenWidth > 0) state.localScreenWidth else containerWPx.roundToInt(),
            if (state.localScreenHeight > 0) state.localScreenHeight else containerHPx.roundToInt(),
        ).coerceAtLeast(360)

        val rawVideoLayer = rememberGraphicsLayer()
        val blurredVideoLayer = rememberGraphicsLayer()
        var videoRootOffset by remember { mutableStateOf(Offset.Zero) }
        var videoFrameTick by remember { mutableIntStateOf(0) }

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val blurPx = with(density) { PfGlassOptics.SessionOverlayBlur.toPx() }
            val sat = if (g.isDark) PfGlassOptics.DarkOverlaySaturate else PfGlassOptics.LightOverlaySaturate
            val bright = if (g.isDark) PfGlassOptics.DarkOverlayBrightness else PfGlassOptics.LightOverlayBrightness
            val ndEffect = remember(blurPx, sat, bright) {
                buildNdFrostedRenderEffect(blurPx = blurPx, saturate = sat, brightness = bright)
            }
            SideEffect {
                blurredVideoLayer.renderEffect = ndEffect
            }
        }

        // 1) 硬件解码等比居中 TextureView 视频层（Matrix.setRectToRect 严格 AspectFit 绝不拉伸 + 供 GPU RenderEffect 方案 1 采样）
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color.Black)
                .onGloballyPositioned { coords ->
                    videoRootOffset = coords.positionInRoot()
                }
                .drawWithContent {
                    val tick = videoFrameTick
                    if (tick >= 0) {
                        rawVideoLayer.record {
                            this@drawWithContent.drawContent()
                        }
                        drawLayer(rawVideoLayer)
                        if (!showConnectingCover && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                            blurredVideoLayer.record {
                                drawLayer(rawVideoLayer)
                            }
                        }
                    }
                },
        ) {
            AndroidView(
                modifier = Modifier.fillMaxSize(),
                factory = { ctx ->
                    RemoteTouchTextureView(
                        context = ctx,
                        onSurfaceReady = { surface, w, h -> viewModel.onSurfaceAvailable(surface, w, h) },
                        onSurfaceLost = { viewModel.onSurfaceDestroyed() },
                        onFrameUpdated = { videoFrameTick = (videoFrameTick + 1) and 0x3FFFFFFF },
                        touchEngine = viewModel.touchEngine,
                        onRawRelativeMouse = { dx, dy -> viewModel.sendPointerRelative(dx, dy) },
                        onRawMouseButton = { btn, down -> viewModel.sendPointerButton(btn, down) },
                        onRawMouseWheel = { dx, dy -> viewModel.sendPointerWheel(dx, dy) },
                    )
                },
                update = { view ->
                    view.updateVideoTransform(
                        remoteW = state.stats.frameWidth,
                        remoteH = state.stats.frameHeight,
                        viewport = state.viewport,
                    )
                },
            )
        }

        if (showConnectingCover) {
            // ───── `r-connecting` 全屏连接加载遮罩 (`.cover`)
            Box(
                modifier = Modifier.fillMaxSize(),
                contentAlignment = Alignment.Center,
            ) {
                PfWallpaper(scaleFactor = 0.70f)
                Column(
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    PfDeviceGlyph(
                        platform = state.stats.peerPlatform.ifBlank { "windows" },
                        boxSize = 80.dp,
                        cornerRadius = 26.dp,
                        iconSize = 34.dp,
                        glassSurface = true,
                        connectingRing = true,
                        modifier = Modifier.padding(bottom = 16.dp),
                    )
                    Text(
                        text = hostTitle,
                        color = g.ink,
                        fontSize = 20.sp,
                        fontWeight = FontWeight.Bold,
                    )
                    Text(
                        text = if (state.connectionStage == "loading_frame") "正在加载画面…" else "正在连接…",
                        color = g.muted,
                        fontSize = g.type.body,
                        modifier = Modifier.padding(top = 6.dp),
                    )
                    PfGlassButton(
                        text = "取消",
                        size = PfButtonSize.SMALL,
                        onClick = onDisconnect,
                        modifier = Modifier.padding(top = 18.dp),
                    )
                }
            }
        } else {
            val backdropState = SessionBackdropState(
                blurredLayer = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) blurredVideoLayer else null,
                sourceRootOffset = videoRootOffset,
                frameTick = videoFrameTick,
            )
            CompositionLocalProvider(LocalSessionBackdrop provides backdropState) {
            Box(modifier = Modifier.fillMaxSize()) {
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

            // 3) AI 虚拟光标、点击波纹与圈选画笔叠加层
            AgentCanvasOverlay(
                agentState = state.agentState,
                remoteWidth = state.stats.frameWidth,
                remoteHeight = state.stats.frameHeight,
                viewport = state.viewport,
                nowMs = state.nowMs,
            )

            // 4) 浮层展开时的全屏透明收起遮罩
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

            // 5) 顶部居中状态栏 `.mstat` + `.mbanner` + `.lockbar`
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
                    .padding(top = 8.dp, start = 56.dp, end = 56.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                val rttMs = if (state.stats.rttUs >= 0) state.stats.rttUs / 1000 else -1L
                val dotColor = if (!state.stats.connected || state.connectionSwitching) {
                    g.warn
                } else {
                    glassLatencyTierColor(rttMs, g)
                }
                val connLabel = when {
                    state.connectionSwitching -> "切换中…"
                    state.stats.connectionMode == SessionStatsSnapshot.CONN_RELAY -> "中继"
                    state.isServerMode -> "P2P 直连"
                    else -> "IP 直连"
                }
                val resPart = if (state.stats.frameWidth > 0 && state.stats.frameHeight > 0) {
                    "${state.stats.frameWidth}×${state.stats.frameHeight}"
                } else {
                    ""
                }
                val fpsPart = if (state.stats.fps > 0f) "${state.stats.fps.roundToInt()} fps" else ""
                val statusShadow = Shadow(
                    color = g.overlayTextShadow,
                    offset = Offset(0f, 1.5f),
                    blurRadius = 4f,
                )
                val statusTextStyle = TextStyle(
                    color = g.sessionInk,
                    fontSize = 11.sp,
                    fontWeight = FontWeight.SemiBold,
                    fontFamily = FontFamily.Monospace,
                    shadow = statusShadow,
                ).tabular()
                val statusPillShape = RoundedCornerShape(g.radii.pill)
                val multiDisplay = state.displays.size > 1
                val activeDispOrder = (state.displays.indexOfFirst { it.index == state.activeDisplayIndex }
                    .let { if (it >= 0) it else 0 }) + 1

                Row(
                    modifier = Modifier.graphicsLayer {
                        alpha = topStatusAlpha
                        translationY = topStatusShiftYPx
                    },
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    // `.glass.mstat` 顶部毛玻璃状态胶囊
                    Row(
                        modifier = Modifier
                            .height(30.dp)
                            .frostedGlass(shape = statusPillShape, strong = false)
                            .padding(horizontal = 12.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(7.dp),
                    ) {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(7.dp)
                                    .drawBehind {
                                        drawCircle(
                                            color = dotColor.copy(alpha = 0.35f),
                                            radius = size.minDimension * 0.5f + 2.5.dp.toPx(),
                                        )
                                    }
                                    .clip(CircleShape)
                                    .background(dotColor),
                            )
                            Text(
                                text = if (rttMs >= 0L) "$rttMs ms" else "--",
                                style = statusTextStyle,
                            )
                        }
                        PipeStatusSep(statusShadow)
                        Text(connLabel, style = statusTextStyle)
                        PipeStatusSep(statusShadow)
                        Text(state.stats.codecLabel, style = statusTextStyle)
                        if (resPart.isNotEmpty()) {
                            PipeStatusSep(statusShadow)
                            Text(resPart, style = statusTextStyle)
                        }
                        if (fpsPart.isNotEmpty()) {
                            PipeStatusSep(statusShadow)
                            Text(fpsPart, style = statusTextStyle)
                        }
                        if (state.stats.privacyScreenEnabled) {
                            PipeStatusSep(statusShadow)
                            Text(
                                text = "隐私屏",
                                style = statusTextStyle.copy(color = g.activeHighlightInk),
                            )
                        }
                    }

                    // 多屏切换移入顶栏：单击直接循环切换至下一块显示器（单屏隐藏）
                    if (multiDisplay) {
                        Row(
                            modifier = Modifier
                                .height(30.dp)
                                .frostedGlass(shape = statusPillShape, strong = false)
                                .clickable { viewModel.cycleNextDisplay() }
                                .padding(horizontal = 11.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(5.dp),
                        ) {
                            PfIcon(
                                name = PfIconName.MONITOR,
                                tint = g.sessionInk,
                                size = 13.dp,
                            )
                            Text(
                                text = "屏 $activeDispOrder/${state.displays.size}",
                                style = statusTextStyle,
                            )
                        }
                    }
                }

                // Semantic `.mbanner` pills (strictly human-readable copy)
                if (state.stats.remoteInputBlocked && !state.stats.remoteLocked) {
                    val blockMsg = when (state.stats.remoteInputBlockReason) {
                        PlayfastNative.INPUT_BLOCK_LOCAL_USER -> {
                            val sec = (state.stats.remoteInputBlockRemainingMs + 999) / 1000
                            "远端正在本地操作，${sec}s 后恢复"
                        }
                        PlayfastNative.INPUT_BLOCK_VIEW_ONLY -> "当前为仅观看模式"
                        PlayfastNative.INPUT_BLOCK_ELEVATED -> "无法操作管理员窗口，需在被控端启用系统服务"
                        PlayfastNative.INPUT_BLOCK_DESKTOP_INACCESSIBLE -> "远端处于安全桌面，暂无法操作"
                        else -> "远端已暂停接收输入"
                    }
                    MobileSemanticBannerPill(kind = "warn", text = blockMsg)
                }

                if (state.networkNotice.isNotEmpty()) {
                    MobileSemanticBannerPill(
                        kind = state.networkNoticeKind,
                        text = state.networkNotice,
                    )
                } else if (state.statusToast.isNotEmpty()) {
                    MobileSemanticBannerPill(
                        kind = state.statusToastKind,
                        text = state.statusToast,
                    )
                } else if (state.unlockBusy && state.stats.remoteLocked) {
                    MobileSemanticBannerPill(
                        kind = "info",
                        text = "正在解锁…",
                    )
                } else if (state.unlockError && state.unlockStatusText.isNotEmpty() && state.stats.remoteLocked) {
                    MobileSemanticBannerPill(
                        kind = "warn",
                        text = state.unlockStatusText,
                    )
                }

                // `.glass.lockbar` 暖琥珀锁屏浮条
                if (state.stats.remoteLocked) {
                    val lockShape = RoundedCornerShape(g.radii.pill)
                    Row(
                        modifier = Modifier
                            .clip(lockShape)
                            .background(
                                Brush.linearGradient(listOf(g.lockBarA, g.lockBarB)),
                            )
                            .border(1.dp, g.rimC, lockShape)
                            .padding(start = 14.dp, end = 6.dp, top = 6.dp, bottom = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        PfIcon(name = PfIconName.LOCK, tint = g.lockBarInk, size = 14.dp)
                        Text(
                            text = if (!state.stats.remoteCanUnlock) "远端已锁屏，需启用系统服务" else "远端已锁屏",
                            color = g.lockBarInk,
                            fontSize = g.type.meta,
                            fontWeight = FontWeight.Medium,
                        )
                        if (state.stats.remoteCanUnlock) {
                            PfCtaButton(
                                text = if (state.unlockBusy) "解锁中…" else "解锁",
                                size = PfButtonSize.MINI,
                                busy = state.unlockBusy,
                                enabled = !state.unlockBusy,
                                onClick = {
                                    if (state.hasUnlockSecret) {
                                        viewModel.unlockRemoteNow(false)
                                    } else {
                                        showUnlockDialog = true
                                    }
                                },
                            )
                            PfGlassButton(
                                text = "改密",
                                size = PfButtonSize.MINI,
                                enabled = !state.unlockBusy,
                                onClick = { showUnlockDialog = true },
                            )
                            PfGlassButton(
                                text = "Ctrl+Alt+Del",
                                size = PfButtonSize.MINI,
                                tabularText = true,
                                onClick = { viewModel.sendRemoteCtrlAltDel() },
                            )
                        }
                    }
                }
            }

            // 6) 左上 40.dp 菜单球 `.mball` -> 420.dp `4×2` 菜单面板 `.mpanel`
            val menuOrbSizeDp = 40.dp
            val menuOrbSizePx = with(density) { menuOrbSizeDp.toPx() }
            val menuEdgeXGapPx = with(density) { 14.dp.toPx() }
            val menuEdgeYGapPx = with(density) { 12.dp.toPx() }
            val menuDragThresholdPx = with(density) { 8.dp.toPx() }
            val menuPanelWidthDp = minOf(420.dp, containerWDp - 32.dp).coerceAtLeast(280.dp)
            val menuPanelWidthPx = with(density) { menuPanelWidthDp.toPx() }
            val maxMenuHeightDp = (containerHDp - 24.dp).coerceAtLeast(180.dp)
            val desiredMenuHeightDp = when (inlineSection) {
                "resolution" -> 340.dp
                "bitrate" -> 320.dp
                "codec", "display", "shortcuts" -> 230.dp
                else -> 178.dp
            }
            val menuEstHeightPx = with(density) { minOf(desiredMenuHeightDp, maxMenuHeightDp).toPx() }

            var menuPosX by remember { mutableFloatStateOf(with(density) { 24.dp.toPx() }) }
            var menuPosY by remember { mutableFloatStateOf(with(density) { 16.dp.toPx() }) }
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
                            PfIcon(
                                name = PfIconName.GRID,
                                tint = g.sessionInk,
                                size = 18.dp,
                            )
                        }
                    } else {
                        val panelShape = RoundedCornerShape(g.radii.card)
                        val availableCodecs = buildList {
                            val mask = state.stats.commonFormatMask
                            if ((mask and SessionStatsSnapshot.FORMAT_BIT_AV1) != 0) add(SessionStatsSnapshot.CODEC_AV1 to "AV1")
                            if ((mask and SessionStatsSnapshot.FORMAT_BIT_HEVC) != 0) add(SessionStatsSnapshot.CODEC_HEVC to "HEVC")
                            if ((mask and SessionStatsSnapshot.FORMAT_BIT_H264) != 0) add(SessionStatsSnapshot.CODEC_H264 to "H.264")
                        }
                        val isRelay = state.activeForceRelay || state.stats.connectionMode == SessionStatsSnapshot.CONN_RELAY

                        Column(
                            modifier = Modifier
                                .width(menuPanelWidthDp)
                                .heightIn(max = maxMenuHeightDp)
                                .frostedGlass(shape = panelShape, strong = true)
                                .verticalScroll(rememberScrollState())
                                .padding(10.dp),
                            verticalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            // `.mpanel .ph` 面板顶栏
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                PfIconButton(
                                    icon = PfIconName.X,
                                    onClick = {
                                        menuOpen = false
                                        inlineSection = ""
                                    },
                                    buttonSize = 28.dp,
                                    iconSize = 15.dp,
                                    tintOverride = g.sessionInk.copy(alpha = 0.85f),
                                    contentDescription = "收起菜单",
                                )
                                Text(
                                    text = hostTitle,
                                    color = g.sessionInk,
                                    fontSize = g.type.panelTitle,
                                    fontWeight = FontWeight.SemiBold,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier
                                        .weight(1f)
                                        .padding(start = 2.dp),
                                )
                                val canPickCodec = availableCodecs.size > 1
                                Box(
                                    modifier = Modifier
                                        .height(22.dp)
                                        .clip(RoundedCornerShape(g.radii.pill))
                                        .background(
                                            if (inlineSection == "codec") g.sessionTileActiveBg else g.sessionChipBg,
                                        )
                                        .border(
                                            1.dp,
                                            if (inlineSection == "codec") g.sessionTileActiveBorder else g.sessionChipBorder,
                                            RoundedCornerShape(g.radii.pill),
                                        )
                                        .clickable(enabled = canPickCodec) {
                                            inlineSection = if (inlineSection == "codec") "" else "codec"
                                        }
                                        .padding(horizontal = 9.dp),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    Text(
                                        text = state.stats.codecLabel,
                                        color = g.sessionInk,
                                        fontSize = g.type.micro,
                                        fontWeight = FontWeight.SemiBold,
                                    )
                                }
                                PfIconButton(
                                    icon = PfIconName.CLIP_UP,
                                    onClick = { viewModel.pushLocalClipboard(silent = false) },
                                    buttonSize = 28.dp,
                                    iconSize = 15.dp,
                                    tintOverride = g.sessionInk.copy(alpha = 0.85f),
                                    contentDescription = "推送本机剪贴板",
                                )
                                PfIconButton(
                                    icon = PfIconName.CLIP_DOWN,
                                    onClick = { viewModel.pullRemoteClipboard() },
                                    buttonSize = 28.dp,
                                    iconSize = 15.dp,
                                    tintOverride = g.sessionInk.copy(alpha = 0.85f),
                                    contentDescription = "拉取远端剪贴板",
                                )
                                if (!state.agentState.isConfigured) {
                                    PfIconButton(
                                        icon = PfIconName.SPARK,
                                        onClick = {
                                            menuOpen = false
                                            inlineSection = ""
                                            showAgentSettingsDialog = true
                                        },
                                        buttonSize = 28.dp,
                                        iconSize = 15.dp,
                                        tintOverride = g.accent,
                                        contentDescription = "AI 助手设置",
                                    )
                                }
                            }

                            // `.mchips` 快捷芯片行
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .horizontalScroll(rememberScrollState()),
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                val resBadgeLabel = when {
                                    state.resolutionMode == "match_device" -> "本设备"
                                    state.displayModeModified -> "已改"
                                    state.resolutionMode == "adaptive" -> "自适应"
                                    state.resolutionMode == "cap_2160p" -> "4K"
                                    state.resolutionMode == "cap_1440p" -> "2K"
                                    state.resolutionMode == "cap_1080p" -> "1080p"
                                    state.resolutionMode == "cap_720p" -> "720p"
                                    else -> "原生"
                                }
                                val brMbps = (state.bitrateKbps / 1000).coerceIn(2, 100)

                                FrostedSessionChip(
                                    label = "分辨率·$resBadgeLabel",
                                    active = inlineSection == "resolution",
                                    onClick = {
                                        inlineSection = if (inlineSection == "resolution") "" else "resolution"
                                    },
                                )
                                if (state.displayModeModified) {
                                    FrostedSessionChip(
                                        label = "恢复原分辨率",
                                        accentHighlight = true,
                                        onClick = { viewModel.restoreRemoteDisplayMode() },
                                    )
                                }
                                FrostedSessionChip(
                                    label = "码率·${brMbps}M",
                                    active = inlineSection == "bitrate",
                                    onClick = {
                                        inlineSection = if (inlineSection == "bitrate") "" else "bitrate"
                                    },
                                )
                                FrostedSessionChip(
                                    label = "快捷键",
                                    active = inlineSection == "shortcuts",
                                    onClick = {
                                        inlineSection = if (inlineSection == "shortcuts") "" else "shortcuts"
                                    },
                                )
                            }

                            // 内联子展开面板
                            AnimatedVisibility(visible = inlineSection.isNotEmpty()) {
                                Column(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .pfInset(shape = RoundedCornerShape(g.radii.tile))
                                        .padding(10.dp),
                                    verticalArrangement = Arrangement.spacedBy(8.dp),
                                ) {
                                    when (inlineSection) {
                                        "codec" -> FlowRow(
                                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                                            verticalArrangement = Arrangement.spacedBy(6.dp),
                                        ) {
                                            availableCodecs.forEach { (code, name) ->
                                                PfOptionPill(
                                                    label = name,
                                                    selected = state.stats.negotiatedCodec == code,
                                                    height = 30.dp,
                                                    onClick = {
                                                        inlineSection = ""
                                                        viewModel.selectCodec(code)
                                                    },
                                                )
                                            }
                                        }
                                        "resolution" -> {
                                            Text(
                                                text = "画面",
                                                color = g.muted,
                                                fontSize = g.type.micro,
                                                fontWeight = FontWeight.SemiBold,
                                            )
                                            PfSelect(
                                                items = listOf(
                                                    "match_device" to "匹配本设备 ${localLandW}×${localLandH}",
                                                    "native" to "原生",
                                                    "adaptive" to "自适应窗口",
                                                    "cap_2160p" to "最高 4K",
                                                    "cap_1440p" to "最高 2K",
                                                    "cap_1080p" to "最高 1080p",
                                                    "cap_720p" to "最高 720p",
                                                ),
                                                selected = state.resolutionMode,
                                                height = 38.dp,
                                                onSelect = { id -> viewModel.setResolutionMode(id) },
                                            )
                                            if (state.displayModes.isNotEmpty()) {
                                                val activeDisp = state.displays.firstOrNull { it.index == state.activeDisplayIndex }
                                                val physW = activeDisp?.width ?: state.stats.frameWidth
                                                val physH = activeDisp?.height ?: state.stats.frameHeight
                                                Text(
                                                    text = "远端分辨率",
                                                    color = g.muted,
                                                    fontSize = g.type.micro,
                                                    fontWeight = FontWeight.SemiBold,
                                                    modifier = Modifier.padding(top = 4.dp),
                                                )
                                                val remoteModeItems = state.displayModes.map { m ->
                                                    val key = "${m.width}x${m.height}@${m.refreshHz}"
                                                    val hzSuffix = if (m.refreshHz > 0) " · ${m.refreshHz} Hz" else ""
                                                    key to "${m.width}×${m.height}$hzSuffix"
                                                }
                                                val selectedRemoteKey = state.displayModes.firstOrNull {
                                                    it.width == physW && it.height == physH
                                                }?.let { "${it.width}x${it.height}@${it.refreshHz}" }
                                                    ?: remoteModeItems.first().first
                                                PfSelect(
                                                    items = remoteModeItems,
                                                    selected = selectedRemoteKey,
                                                    height = 38.dp,
                                                    onSelect = { key ->
                                                        val picked = state.displayModes.firstOrNull {
                                                            "${it.width}x${it.height}@${it.refreshHz}" == key
                                                        } ?: return@PfSelect
                                                        viewModel.setRemoteDisplayMode(
                                                            picked.width,
                                                            picked.height,
                                                            picked.refreshHz,
                                                        )
                                                    },
                                                )
                                            }
                                        }
                                        "bitrate" -> {
                                            var sliderMbps by remember(state.bitrateKbps) {
                                                mutableFloatStateOf((state.bitrateKbps / 1000f).coerceIn(2f, 100f))
                                            }
                                            Row(
                                                modifier = Modifier.fillMaxWidth(),
                                                verticalAlignment = Alignment.CenterVertically,
                                                horizontalArrangement = Arrangement.SpaceBetween,
                                            ) {
                                                Text(
                                                    text = "码率",
                                                    color = g.sessionInk,
                                                    fontSize = g.type.body,
                                                    fontWeight = FontWeight.SemiBold,
                                                )
                                                if (state.stats.rxBitrateKbps > 0) {
                                                    Text(
                                                        text = "实时 ${"%.1f".format(state.stats.rxBitrateKbps / 1000f)} Mbps",
                                                        style = TextStyle(
                                                            color = g.muted,
                                                            fontSize = g.type.label,
                                                        ).tabular(),
                                                    )
                                                }
                                            }
                                            PfSegmentedControl(
                                                options = listOf("自适应", "固定"),
                                                selectedIndex = if (state.bitrateMode == "fixed") 1 else 0,
                                                minItemWidth = 68.dp,
                                                onSelect = { idx ->
                                                    viewModel.setRemoteBitrate(state.bitrateKbps, fixedMode = idx == 1)
                                                },
                                            )
                                            val brPresets = listOf(
                                                4000 to "4 Mbps",
                                                8000 to "8 Mbps",
                                                15000 to "15 Mbps",
                                                20000 to "20 Mbps",
                                                35000 to "35 Mbps",
                                                50000 to "50 Mbps",
                                            )
                                            val activePreset = brPresets.minByOrNull {
                                                kotlin.math.abs(it.first - state.bitrateKbps)
                                            }?.first ?: 20000
                                            PfSelect(
                                                items = brPresets,
                                                selected = activePreset,
                                                height = 38.dp,
                                                onSelect = { kbps ->
                                                    sliderMbps = kbps / 1000f
                                                    viewModel.setRemoteBitrate(kbps, state.bitrateMode == "fixed")
                                                },
                                            )
                                            Row(
                                                modifier = Modifier.fillMaxWidth(),
                                                verticalAlignment = Alignment.CenterVertically,
                                                horizontalArrangement = Arrangement.SpaceBetween,
                                            ) {
                                                Text(
                                                    text = if (state.bitrateMode == "fixed") "固定" else "上限",
                                                    color = g.muted,
                                                    fontSize = g.type.label,
                                                )
                                                Text(
                                                    text = "${sliderMbps.roundToInt()} Mbps",
                                                    style = TextStyle(
                                                        color = g.sessionInk,
                                                        fontSize = g.type.label,
                                                        fontWeight = FontWeight.SemiBold,
                                                    ).tabular(),
                                                )
                                            }
                                            PfSlider(
                                                value = sliderMbps,
                                                onValueChange = { sliderMbps = it },
                                                onValueChangeFinished = {
                                                    viewModel.setRemoteBitrate(
                                                        sliderMbps.roundToInt() * 1000,
                                                        state.bitrateMode == "fixed",
                                                    )
                                                },
                                                valueRange = 2f..100f,
                                            )
                                        }
                                        "shortcuts" -> FlowRow(
                                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                                            verticalArrangement = Arrangement.spacedBy(6.dp),
                                        ) {
                                            PfOptionPill(
                                                label = "Alt+Tab",
                                                selected = false,
                                                height = 30.dp,
                                                onClick = {
                                                    viewModel.sendKeyCombo(HidKeyMap.SC_LALT, HidKeyMap.SC_TAB)
                                                    menuOpen = false
                                                    inlineSection = ""
                                                },
                                            )
                                            PfOptionPill(
                                                label = "Win+D",
                                                selected = false,
                                                height = 30.dp,
                                                onClick = {
                                                    viewModel.sendKeyCombo(HidKeyMap.SC_LGUI, HidKeyMap.SC_D)
                                                    menuOpen = false
                                                    inlineSection = ""
                                                },
                                            )
                                            PfOptionPill(
                                                label = "Win+L",
                                                selected = false,
                                                height = 30.dp,
                                                onClick = {
                                                    viewModel.sendKeyCombo(HidKeyMap.SC_LGUI, HidKeyMap.SC_L)
                                                    menuOpen = false
                                                    inlineSection = ""
                                                },
                                            )
                                            PfOptionPill(
                                                label = "Alt+F4",
                                                selected = false,
                                                height = 30.dp,
                                                onClick = {
                                                    viewModel.sendKeyCombo(HidKeyMap.SC_LALT, HidKeyMap.SC_F4)
                                                    menuOpen = false
                                                    inlineSection = ""
                                                },
                                            )
                                        }
                                    }
                                }
                            }

                            // `.mgrid` 4 列 × 2 行宫格（严格 1:1 复刻原型 8 枚按钮：隐私屏进入第 1 行第 3 格）
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                // Row 1: 触控板 / 键盘 / 隐私屏 / 1:1
                                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                    FrostedGridTile(
                                        label = if (state.touchMode == TouchMode.TOUCHPAD) "触控板" else "直触",
                                        iconName = if (state.touchMode == TouchMode.TOUCHPAD) PfIconName.PAD else PfIconName.TOUCH,
                                        active = state.touchMode == TouchMode.TOUCHPAD,
                                        onClick = { viewModel.toggleTouchMode() },
                                        modifier = Modifier.weight(1f),
                                    )
                                    FrostedGridTile(
                                        label = "键盘",
                                        iconName = PfIconName.KBD,
                                        active = showKeyboardBar,
                                        onClick = {
                                            showKeyboardBar = !showKeyboardBar
                                            menuOpen = false
                                            inlineSection = ""
                                        },
                                        modifier = Modifier.weight(1f),
                                    )
                                    FrostedGridTile(
                                        label = "隐私屏",
                                        iconName = if (state.stats.privacyScreenEnabled) PfIconName.EYE_OFF else PfIconName.PRIVACY,
                                        active = state.stats.privacyScreenEnabled,
                                        enabled = state.stats.privacyScreenSupported,
                                        onClick = { viewModel.togglePrivacyScreen() },
                                        modifier = Modifier.weight(1f),
                                    )
                                    FrostedGridTile(
                                        label = "1:1",
                                        iconName = PfIconName.ONE,
                                        active = viewModel.isOneToOneZoom(),
                                        onClick = { viewModel.toggleOneToOneZoom() },
                                        modifier = Modifier.weight(1f),
                                    )
                                }

                                // Row 2: 声音 / C-A-Del / 切中继 / 断开
                                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                    FrostedGridTile(
                                        label = if (state.muted) "静音" else "声音",
                                        iconName = if (state.muted) PfIconName.MUTE else PfIconName.VOL,
                                        active = state.muted,
                                        onClick = { viewModel.toggleMute() },
                                        modifier = Modifier.weight(1f),
                                    )
                                    FrostedGridTile(
                                        label = "C-A-Del",
                                        iconName = PfIconName.CMD,
                                        onClick = {
                                            if (state.stats.remoteCanUnlock) {
                                                viewModel.sendRemoteCtrlAltDel()
                                            } else {
                                                viewModel.sendKeyCombo(
                                                    HidKeyMap.SC_LCTRL,
                                                    HidKeyMap.SC_LALT,
                                                    HidKeyMap.SC_DELETE,
                                                )
                                            }
                                            menuOpen = false
                                            inlineSection = ""
                                        },
                                        modifier = Modifier.weight(1f),
                                    )
                                    val relayLabel = when {
                                        !state.isServerMode -> "IP 直连"
                                        state.connectionSwitching -> "切换中…"
                                        isRelay -> "切直连"
                                        else -> "切中继"
                                    }
                                    FrostedGridTile(
                                        label = relayLabel,
                                        iconName = PfIconName.ROUTE,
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
                                        iconName = PfIconName.X,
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

            // 7) 左侧水晶玻璃 AI 圆球 / 单行输入胶囊（软键盘条 `.mkbd` 展开时自动让位隐藏，1:1 对齐 `r-menu-keys` `orb: false`）
            if (!showKeyboardBar) {
                AgentFloatingOrbAndCapsule(
                    agentState = state.agentState,
                    hostTitle = hostTitle,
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
            }

            // 8) 底部居中无框双行悬浮字幕 `.mcap`（100% 点击穿透）
            AgentFloatingSubtitle(
                agentState = state.agentState,
                lastUserUtterance = state.lastUserUtterance,
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .imePadding()
                    .padding(horizontal = 24.dp)
                    .padding(bottom = if (showKeyboardBar) 96.dp else 14.dp),
            )

            // 9) 底部悬浮软键盘条 `.mkbd`（`.mods` 独立修饰键胶囊行 + `.glass.kin` 输入胶囊）
            AnimatedVisibility(
                visible = showKeyboardBar,
                enter = fadeIn(tween(170)) + scaleIn(initialScale = 0.96f),
                exit = fadeOut(tween(140)) + scaleOut(targetScale = 0.96f),
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .fillMaxWidth()
                    .imePadding()
                    .padding(start = 44.dp, end = 44.dp, bottom = 10.dp),
            ) {
                DisposableEffect(Unit) {
                    onDispose { kbdInputFocused = false }
                }
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    // Row 1 `.mods`: horizontal scroll of individual `.kp` key pills
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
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
                        FrostedKeyPill(
                            label = "✕",
                            monospace = false,
                            onClick = { showKeyboardBar = false },
                        )
                    }

                    // Row 2 `.glass.kin`: 42.dp pill (`输入文字` + `粘贴` + 32.dp 蓝圆 `SEND`)
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(42.dp)
                            .frostedGlass(shape = RoundedCornerShape(g.radii.pill), strong = true)
                            .padding(start = 16.dp, end = 5.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Box(
                            modifier = Modifier.weight(1f),
                            contentAlignment = Alignment.CenterStart,
                        ) {
                            if (textInput.isEmpty()) {
                                Text(
                                    text = "输入文字",
                                    color = g.sessionInk.copy(alpha = 0.45f),
                                    fontSize = g.type.panelTitle,
                                    fontWeight = FontWeight.Medium,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                            BasicTextField(
                                value = textInput,
                                onValueChange = { textInput = it },
                                singleLine = true,
                                textStyle = TextStyle(
                                    color = g.sessionInk,
                                    fontSize = g.type.panelTitle,
                                    fontWeight = FontWeight.Medium,
                                ),
                                cursorBrush = SolidColor(g.accent),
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
                        PfGlassButton(
                            text = "粘贴",
                            size = PfButtonSize.MINI,
                            onClick = {
                                if (textInput.isNotEmpty()) {
                                    viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = true)
                                    textInput = ""
                                }
                            },
                        )
                        Box(
                            modifier = Modifier
                                .size(32.dp)
                                .clip(CircleShape)
                                .background(g.accent)
                                .border(1.dp, Color.White.copy(alpha = 0.28f), CircleShape)
                                .clickable {
                                    if (textInput.isNotEmpty()) {
                                        viewModel.sendTextAndPaste(textInput, pasteViaCtrlV = false)
                                        textInput = ""
                                    }
                                },
                            contentAlignment = Alignment.Center,
                        ) {
                            PfIcon(name = PfIconName.SEND, tint = Color.White, size = 15.dp)
                        }
                    }
                }
            }
            }
            }
        }

        // ───── 横屏居中液态玻璃对话框层
        if (showAgentSettingsDialog) {
            AgentSettingsDialog(
                settings = state.agentSettings,
                saveNotice = state.agentState.saveNotice,
                saveNoticeOk = state.agentState.saveNoticeOk,
                saving = state.agentState.savingConfig,
                onDismiss = { showAgentSettingsDialog = false },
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

        // `r-unlock-dlg` 解锁远端对话框 (`D.rUnlock`)
        if (showUnlockDialog) {
            var secret by remember { mutableStateOf("") }
            var showSecret by remember { mutableStateOf(false) }
            var kind by remember { mutableStateOf(state.unlockKind.ifBlank { "password" }) }
            var rememberSecret by remember { mutableStateOf(true) }
            var autoUnlock by remember { mutableStateOf(true) }
            var unlockInputError by remember { mutableStateOf("") }

            PfModalDialog(
                title = "解锁远端",
                onDismiss = { showUnlockDialog = false },
                centered = true,
                maxWidth = 380.dp,
                actions = {
                    PfGlassButton(
                        text = "取消",
                        size = PfButtonSize.SMALL,
                        onClick = { showUnlockDialog = false },
                    )
                    PfCtaButton(
                        text = "解锁",
                        size = PfButtonSize.SMALL,
                        enabled = secret.isNotEmpty(),
                        onClick = {
                            if (!DeviceHistoryLogic.isValidUnlockSecret(secret)) {
                                unlockInputError = "密码格式无效或长度超出上限"
                                return@PfCtaButton
                            }
                            val s = secret
                            secret = ""
                            unlockInputError = ""
                            showUnlockDialog = false
                            viewModel.unlockRemoteWithSecret(
                                plainSecret = s,
                                unlockKind = kind,
                                saveToDevice = rememberSecret,
                                autoUnlock = rememberSecret && autoUnlock,
                                sendSas = false,
                            )
                        },
                    )
                },
            ) {
                PfSegmentedControl(
                    options = listOf("密码", "PIN"),
                    selectedIndex = if (kind == "pin") 1 else 0,
                    onSelect = { idx -> kind = if (idx == 1) "pin" else "password" },
                    modifier = Modifier.padding(top = 14.dp, bottom = 12.dp),
                )
                PfInput(
                    value = secret,
                    onValueChange = {
                        secret = it.take(256)
                        unlockInputError = ""
                    },
                    placeholder = if (kind == "pin") "远端电脑的 PIN" else "远端电脑的登录密码",
                    leadingIcon = PfIconName.LOCK,
                    isPassword = true,
                    passwordVisible = showSecret,
                    onTogglePasswordVisible = { showSecret = !showSecret },
                    isError = unlockInputError.isNotEmpty(),
                    modifier = Modifier.fillMaxWidth(),
                )
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 14.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    PfSwitch(
                        checked = rememberSecret,
                        onCheckedChange = { rememberSecret = it },
                    )
                    Text(
                        text = "记住密码",
                        color = g.ink,
                        fontSize = g.type.body,
                    )
                    Spacer(Modifier.width(8.dp))
                    PfSwitch(
                        checked = rememberSecret && autoUnlock,
                        enabled = rememberSecret,
                        onCheckedChange = { autoUnlock = it },
                    )
                    Text(
                        text = "自动解锁",
                        color = if (rememberSecret) g.ink else g.faint,
                        fontSize = g.type.body,
                    )
                }
                if (unlockInputError.isNotEmpty()) {
                    Text(
                        text = unlockInputError,
                        color = g.err,
                        fontSize = g.type.label,
                        modifier = Modifier.padding(start = 4.dp, top = 10.dp),
                    )
                }
            }
        }

        // `r-close` / `r-close-connecting` 断开远程连接对话框 (`D.close`)
        if (showCloseConfirm) {
            val isStillConnecting = showConnectingCover
            PfModalDialog(
                title = "断开远程连接",
                subtitle = if (isStillConnecting) "确定取消当前连接？" else "确定断开当前连接？",
                onDismiss = { showCloseConfirm = false },
                centered = true,
                maxWidth = 380.dp,
                actions = {
                    PfGlassButton(
                        text = "取消",
                        size = PfButtonSize.SMALL,
                        onClick = { showCloseConfirm = false },
                    )
                    PfCtaButton(
                        text = if (isStillConnecting) "确认关闭" else "断开连接",
                        size = PfButtonSize.SMALL,
                        danger = true,
                        onClick = {
                            showCloseConfirm = false
                            onDisconnect()
                        },
                    )
                },
            ) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 14.dp)
                        .pfInset(shape = RoundedCornerShape(g.radii.banner))
                        .padding(horizontal = 14.dp, vertical = 12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    PfDeviceGlyph(
                        platform = state.stats.peerPlatform.ifBlank { "windows" },
                        boxSize = 38.dp,
                        cornerRadius = 12.dp,
                        iconSize = 18.dp,
                    )
                    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Text(
                            text = hostTitle,
                            color = g.ink,
                            fontSize = g.type.rowTitle,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Text(
                            text = if (isStillConnecting) "正在连接…" else "已连接",
                            color = g.muted,
                            fontSize = g.type.label,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun PipeStatusSep(shadow: Shadow) {
    val g = LocalPlayfastGlass.current
    Text(
        text = "|",
        style = TextStyle(
            color = g.sessionInk.copy(alpha = 0.36f),
            fontSize = 11.sp,
            fontFamily = FontFamily.Monospace,
            shadow = shadow,
        ),
    )
}

/**
 * 1:1 复刻原型 `.mbanner.warn` / `.mbanner.ok` / `.mbanner.info` 顶部语义横幅胶囊。
 */
@Composable
private fun MobileSemanticBannerPill(
    kind: String,
    text: String,
) {
    val g = LocalPlayfastGlass.current
    val (bgColor, borderColor, iconName) = when (kind) {
        "warn" -> Triple(g.toastWarnBg, g.toastWarnBorder, PfIconName.WARN)
        "ok" -> Triple(g.toastOkBg, g.toastOkBorder, PfIconName.CHECK)
        else -> Triple(g.toastInfoBg, g.toastInfoBorder, PfIconName.WIFI)
    }
    val textColor = if (g.isDark) g.sessionInk else g.ink
    val shape = RoundedCornerShape(g.radii.pill)
    Row(
        modifier = Modifier
            .clip(shape)
            .background(bgColor)
            .border(1.dp, borderColor, shape)
            .padding(horizontal = 12.dp, vertical = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        PfIcon(name = iconName, tint = textColor, size = 14.dp)
        Text(
            text = text,
            color = textColor,
            fontSize = 12.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 2,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/**
 * 硬件解码 TextureView 封装（docs/design-system.md §2 & §3.5）：
 * - 通过 `Matrix.setRectToRect` 严格按远端真实宽高比 `AspectFit` 等比居中渲染（绝不拉伸，两侧/上下留纯黑边），
 *   与 `TouchInputEngine.contentRect`、`RemoteCursorOverlay` 及 `AgentCanvasOverlay` 1:1 像素对齐；
 * - 位于 Compose GPU UI 树内，支持 API 31+ `RenderEffect` 实时高斯模糊与方案 1 乘法减光采样。
 */
private class RemoteTouchTextureView(
    context: Context,
    private val onSurfaceReady: (Surface, Int, Int) -> Unit,
    private val onSurfaceLost: () -> Unit,
    private val onFrameUpdated: () -> Unit,
    private val touchEngine: TouchInputEngine,
    private val onRawRelativeMouse: (Float, Float) -> Unit,
    private val onRawMouseButton: (Int, Boolean) -> Unit,
    private val onRawMouseWheel: (Float, Float) -> Unit,
) : TextureView(context), TextureView.SurfaceTextureListener {

    private var boundSurface: Surface? = null
    private var remoteVideoW: Int = 0
    private var remoteVideoH: Int = 0
    private var activeViewport: ViewportTransform = ViewportTransform()
    private val transformMatrix = Matrix()
    private val srcRect = RectF()
    private val dstRect = RectF()
    private var lastMouseButtons = 0
    private val longPressCheck = Runnable {
        touchEngine.checkLongPress(System.currentTimeMillis())
        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
    }

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        isOpaque = false
        surfaceTextureListener = this
    }

    fun updateVideoTransform(remoteW: Int, remoteH: Int, viewport: ViewportTransform) {
        if (remoteVideoW == remoteW && remoteVideoH == remoteH && activeViewport == viewport) return
        remoteVideoW = remoteW
        remoteVideoH = remoteH
        activeViewport = viewport
        applyViewportMatrix()
    }

    private fun applyViewportMatrix() {
        val vw = width.toFloat()
        val vh = height.toFloat()
        if (vw <= 0f || vh <= 0f) return
        val rect = activeViewport.contentRect(vw, vh, remoteVideoW, remoteVideoH)
        srcRect.set(0f, 0f, vw, vh)
        dstRect.set(rect[0], rect[1], rect[2], rect[3])
        transformMatrix.reset()
        transformMatrix.setRectToRect(srcRect, dstRect, Matrix.ScaleToFit.FILL)
        setTransform(transformMatrix)
        invalidate()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        applyViewportMatrix()
        val s = boundSurface
        if (s != null && s.isValid && w > 0 && h > 0) {
            onSurfaceReady(s, w, h)
        }
    }

    override fun onSurfaceTextureAvailable(surfaceTexture: SurfaceTexture, width: Int, height: Int) {
        boundSurface?.release()
        val surface = Surface(surfaceTexture)
        boundSurface = surface
        if (surface.isValid) {
            runCatching { surface.setFrameRate(120f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT) }
            applyViewportMatrix()
            onSurfaceReady(surface, width.coerceAtLeast(1), height.coerceAtLeast(1))
        }
    }

    override fun onSurfaceTextureSizeChanged(surfaceTexture: SurfaceTexture, width: Int, height: Int) {
        applyViewportMatrix()
        val surface = boundSurface
        if (surface != null && surface.isValid && width > 0 && height > 0) {
            onSurfaceReady(surface, width, height)
        }
    }

    override fun onSurfaceTextureDestroyed(surfaceTexture: SurfaceTexture): Boolean {
        removeCallbacks(longPressCheck)
        onSurfaceLost()
        boundSurface?.release()
        boundSurface = null
        return true
    }

    override fun onSurfaceTextureUpdated(surfaceTexture: SurfaceTexture) {
        onFrameUpdated()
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
