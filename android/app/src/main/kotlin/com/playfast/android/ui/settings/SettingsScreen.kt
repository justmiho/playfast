package com.playfast.android.ui.settings

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.view.WindowManager
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AppUpdateLogic
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.ServerPreferences
import com.playfast.android.nativebridge.HardwareCodecReport
import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.agent.AgentSettingsForm
import com.playfast.android.ui.agent.AgentSettingsSaveRequest
import com.playfast.android.ui.agent.UnsavedAiChangesDialog
import com.playfast.android.ui.agent.rememberAgentSettingsFormController
import com.playfast.android.ui.components.PfAvatar
import com.playfast.android.ui.components.PfBrandMark
import com.playfast.android.ui.components.PfButtonSize
import com.playfast.android.ui.components.PfChip
import com.playfast.android.ui.components.PfCtaButton
import com.playfast.android.ui.components.PfGlassButton
import com.playfast.android.ui.components.PfHairline
import com.playfast.android.ui.components.PfIcon
import com.playfast.android.ui.components.PfIconButton
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfInput
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.PfProgressBar
import com.playfast.android.ui.components.PfSectionTitle
import com.playfast.android.ui.components.PfSegmentedControl
import com.playfast.android.ui.components.PfSelect
import com.playfast.android.ui.components.PfSemanticKind
import com.playfast.android.ui.components.PfSpinner
import com.playfast.android.ui.components.PfStatusDot
import com.playfast.android.ui.components.PfSwitch
import com.playfast.android.ui.components.PfThemePreviewPicker
import com.playfast.android.ui.components.PfWallpaper
import com.playfast.android.ui.components.pfBackdropBlur
import com.playfast.android.ui.components.pfGlass
import com.playfast.android.ui.components.pfInset
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.ThemeMode
import com.playfast.android.ui.theme.tabular
import kotlin.math.roundToInt

internal fun resolveLocalDeviceLandscapePixels(context: Context): Pair<Int, Int> {
    val wm = context.getSystemService(WindowManager::class.java)
    val bounds = wm?.currentWindowMetrics?.bounds
    val rawW = bounds?.width()?.takeIf { it > 0 } ?: context.resources.displayMetrics.widthPixels
    val rawH = bounds?.height()?.takeIf { it > 0 } ?: context.resources.displayMetrics.heightPixels
    return maxOf(rawW, rawH).coerceAtLeast(640) to minOf(rawW, rawH).coerceAtLeast(360)
}

internal data class MobileSettingsCategory(
    val id: String,
    val icon: PfIconName,
    val label: String,
)

internal fun buildSettingsCategories(capabilities: PlatformCapabilities): List<MobileSettingsCategory> = buildList {
    add(MobileSettingsCategory("display", PfIconName.MONITOR, "显示"))
    add(MobileSettingsCategory("control", PfIconName.KBD, "控制"))
    add(MobileSettingsCategory("network", PfIconName.GLOBE, "网络"))
    add(MobileSettingsCategory("agent", PfIconName.SPARK, "AI 助手"))
    if (capabilities.supportsWindowsService) {
        add(MobileSettingsCategory("service", PfIconName.SHIELD, "系统服务"))
    }
    add(MobileSettingsCategory("about", PfIconName.INFO, "关于"))
}

/**
 * 1:1 复刻原型 `mSettingsList()`（Tab 2 根页面：标题 `设置` + 顶部账号卡 + 5 行分类列表）。
 */
@Composable
fun SettingsRootContent(
    prefs: ServerPreferences,
    appUpdate: AppUpdateUiState,
    capabilities: PlatformCapabilities = PlatformCapabilities.AndroidController,
    onOpenSubPage: (subPageId: String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val categories = remember(capabilities) { buildSettingsCategories(capabilities) }
    val hasUpdateDot = appUpdate.updateAvailable || appUpdate.readyToInstall

    Column(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(bottom = 116.dp),
    ) {
        // .m-top
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(start = 2.dp, end = 2.dp, top = 8.dp, bottom = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = "设置",
                color = g.ink,
                fontSize = g.type.pageTitle,
                fontWeight = FontWeight.Bold,
                letterSpacing = (-0.6).sp,
            )
        }

        // Top Account Card -> opens "network" sub-page
        val accountShape = RoundedCornerShape(g.radii.card)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .pfGlass(shape = accountShape, strong = false)
                .clip(accountShape)
                .clickable { onOpenSubPage("network") }
                .padding(horizontal = 14.dp, vertical = 15.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            PfAvatar(
                letter = if (prefs.isAccountLoggedIn) prefs.accountUsername.ifBlank { "A" } else "?",
                size = 44.dp,
                inactive = !prefs.isAccountLoggedIn,
                statusDot = if (prefs.isAccountLoggedIn) PfSemanticKind.OK else null,
            )
            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Text(
                    text = if (prefs.isAccountLoggedIn) prefs.accountUsername else "未登录",
                    color = g.ink,
                    fontSize = g.type.accountTitle,
                    fontWeight = FontWeight.SemiBold,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = if (prefs.hasConfiguredServer) prefs.displayServerAddress else "请先填写中转服务器",
                    color = g.muted,
                    fontSize = g.type.label,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            PfIcon(name = PfIconName.CHEV, tint = g.faint, size = 16.dp)
        }

        Spacer(Modifier.height(14.dp))

        // 5-Row Category List (.glass.m-list)
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .pfGlass(shape = RoundedCornerShape(g.radii.card), strong = false)
                .padding(vertical = 4.dp),
        ) {
            categories.forEachIndexed { index, cat ->
                if (index > 0) {
                    PfHairline(startIndent = 60.dp, endIndent = 14.dp)
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clickable { onOpenSubPage(cat.id) }
                        .padding(horizontal = 14.dp, vertical = 11.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(34.dp)
                            .pfInset(shape = RoundedCornerShape(g.radii.glyphSm)),
                        contentAlignment = Alignment.Center,
                    ) {
                        PfIcon(name = cat.icon, tint = g.ink, size = 17.dp)
                    }
                    Text(
                        text = cat.label,
                        color = g.ink,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.SemiBold,
                        modifier = Modifier.weight(1f),
                    )
                    if (cat.id == "about" && hasUpdateDot) {
                        PfStatusDot(kind = PfSemanticKind.ACCENT)
                    }
                    PfIcon(name = PfIconName.CHEV, tint = g.faint, size = 15.dp)
                }
            }
        }
    }
}

/**
 * 1:1 复刻原型 `mSettingsPage(title, badge, sections)`（隐藏底部 TabBar 的设置二级页面）。
 */
@Composable
fun SettingsSubPageContent(
    subPageId: String,
    prefs: ServerPreferences,
    codecReport: HardwareCodecReport,
    appVersion: String,
    appUpdate: AppUpdateUiState = AppUpdateUiState(),
    serverAuthBusy: Boolean = false,
    serverProbeBusy: Boolean = false,
    serverProbeError: String = "",
    focusServerInput: Boolean = false,
    onConsumedServerInputFocus: () -> Unit = {},
    agentSettings: AgentSettings,
    agentSaveNotice: String,
    agentSaveNoticeOk: Boolean,
    agentSaving: Boolean = false,
    playbookCount: Int = 0,
    sessionActive: Boolean = false,
    capabilities: PlatformCapabilities = PlatformCapabilities.AndroidController,
    onBack: () -> Unit,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (resolutionMode: String, bitrateMode: String, bitrateKbps: Int) -> Unit = { _, _, _ -> },
    onUpdateControlDefaults: (defaultTouchpad: Boolean, defaultMuted: Boolean) -> Unit,
    onSaveServerConfig: (rawServerInput: String) -> Unit = {},
    onRequestServerAuth: (mode: String) -> Unit = {},
    onLogoutServerAccount: () -> Unit = {},
    onRequestDeleteAccountDialog: () -> Unit = {},
    onClearServerAuthNotice: () -> Unit = {},
    onUpdateForceRelay: (Boolean) -> Unit = {},
    onSaveAgentSettings: (AgentSettingsSaveRequest) -> Unit,
    onClearAgentPlaybook: () -> Unit = {},
    onResolveSavedAgentChannelKey: (String) -> String = { "" },
    onSelectUpdateSource: (sourceId: String, customUrl: String) -> Unit = { _, _ -> },
    onCheckForUpdates: () -> Unit = {},
    onStartAppUpdate: () -> Unit = {},
    onCancelAppUpdate: () -> Unit = {},
    onInstallDownloadedUpdate: () -> Unit = {},
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    val isAiSubPage = subPageId == "agent" || subPageId == "ai"
    val aiController = rememberAgentSettingsFormController()
    var showAiUnsavedDialog by remember { mutableStateOf(false) }
    val guardedBack = {
        if (isAiSubPage && aiController.isDirty && !agentSaving) {
            showAiUnsavedDialog = true
        } else {
            onBack()
        }
    }
    BackHandler(onBack = guardedBack)

    val title = when (subPageId) {
        "display" -> "显示"
        "control" -> "控制"
        "network" -> "网络"
        "agent", "ai" -> "AI 助手"
        "about" -> "关于"
        else -> "显示"
    }

    Box(modifier = modifier.fillMaxSize()) {
        Column(modifier = Modifier.fillMaxSize()) {
        // .m-back
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 6.dp, bottom = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            PfIconButton(
                icon = PfIconName.BACK,
                onClick = guardedBack,
                buttonSize = 34.dp,
                iconSize = 20.dp,
                tintOverride = g.ink,
                contentDescription = "返回",
                modifier = Modifier.offset(x = (-6).dp),
            )
            Text(
                text = title,
                color = g.ink,
                fontSize = g.type.subPageTitle,
                fontWeight = FontWeight.Bold,
            )
            if (isAiSubPage && !aiController.isDirty &&
                (aiController.savedTick || (agentSaveNoticeOk && agentSaveNotice.isNotEmpty()))
            ) {
                Text(
                    text = "已保存",
                    color = g.ok,
                    fontSize = g.type.label,
                    fontWeight = FontWeight.SemiBold,
                    modifier = Modifier.padding(start = 6.dp),
                )
            }
            Spacer(Modifier.weight(1f))
            if (isAiSubPage) {
                PfCtaButton(
                    text = if (agentSaving) "保存中…" else "保存",
                    size = PfButtonSize.SMALL,
                    busy = agentSaving,
                    enabled = aiController.isDirty && !agentSaving,
                    onClick = { aiController.triggerSave() },
                )
            }
            if (subPageId == "network") {
                when {
                    serverProbeBusy || serverAuthBusy -> PfChip(
                        text = "正在连接…",
                        kind = PfSemanticKind.NEUTRAL,
                        small = true,
                        busy = true,
                    )
                    prefs.isAccountLoggedIn -> PfChip(
                        text = "已登录",
                        kind = PfSemanticKind.OK,
                        small = true,
                    )
                    prefs.hasConfiguredServer -> PfChip(
                        text = "未登录",
                        kind = PfSemanticKind.NEUTRAL,
                        small = true,
                    )
                    else -> PfChip(
                        text = "未填写",
                        kind = PfSemanticKind.WARN,
                        small = true,
                    )
                }
            }
        }

        Column(
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
                .padding(bottom = 40.dp),
        ) {
            when (subPageId) {
                "display" -> DisplaySettingsSubPage(
                    prefs = prefs,
                    onThemeModeChange = onThemeModeChange,
                    onUpdateStreamDefaults = onUpdateStreamDefaults,
                )
                "control" -> ControlSettingsSubPage(
                    prefs = prefs,
                    capabilities = capabilities,
                    onUpdateControlDefaults = onUpdateControlDefaults,
                )
                "network" -> NetworkSettingsSubPage(
                    prefs = prefs,
                    serverAuthBusy = serverAuthBusy,
                    serverProbeBusy = serverProbeBusy,
                    serverProbeError = serverProbeError,
                    focusServerInput = focusServerInput,
                    onConsumedServerInputFocus = onConsumedServerInputFocus,
                    onSaveServerConfig = onSaveServerConfig,
                    onRequestServerAuth = onRequestServerAuth,
                    onLogoutServerAccount = onLogoutServerAccount,
                    onRequestDeleteAccountDialog = onRequestDeleteAccountDialog,
                    onClearServerAuthNotice = onClearServerAuthNotice,
                    onUpdateForceRelay = onUpdateForceRelay,
                )
                "agent", "ai" -> AgentSettingsForm(
                    settings = agentSettings,
                    saveNotice = agentSaveNotice,
                    saveNoticeOk = agentSaveNoticeOk,
                    saving = agentSaving,
                    onSave = onSaveAgentSettings,
                    controller = aiController,
                    playbookCount = playbookCount,
                    canClearPlaybook = sessionActive,
                    onClearPlaybook = onClearAgentPlaybook,
                    onResolveSavedChannelKey = onResolveSavedAgentChannelKey,
                )
                "about" -> AboutSettingsSubPage(
                    prefs = prefs,
                    codecReport = codecReport,
                    appVersion = appVersion,
                    updateState = appUpdate,
                    onSelectUpdateSource = onSelectUpdateSource,
                    onCheckForUpdates = onCheckForUpdates,
                    onStartAppUpdate = onStartAppUpdate,
                    onCancelAppUpdate = onCancelAppUpdate,
                    onInstallDownloadedUpdate = onInstallDownloadedUpdate,
                )
            }
        }
        }

        if (showAiUnsavedDialog) {
            UnsavedAiChangesDialog(
                centered = false,
                saving = agentSaving,
                onDiscard = {
                    showAiUnsavedDialog = false
                    onBack()
                },
                onCancel = { showAiUnsavedDialog = false },
                onSaveAndLeave = {
                    if (aiController.triggerSave()) {
                        showAiUnsavedDialog = false
                        onBack()
                    } else {
                        showAiUnsavedDialog = false
                    }
                },
            )
        }
    }
}

/**
 * 1:1 复刻原型 `d-del-account` 注销账号模态弹窗。
 */
@Composable
fun DeleteAccountModalDialog(
    serverAuthBusy: Boolean,
    serverAuthNotice: String,
    onDismiss: () -> Unit,
    onConfirmDelete: (currentPassword: String) -> Unit,
) {
    val g = LocalPlayfastGlass.current
    var password by remember { mutableStateOf("") }
    var showPassword by remember { mutableStateOf(false) }

    PfModalDialog(
        title = "注销账号",
        subtitle = "账号和设备绑定将被永久删除。",
        onDismiss = { if (!serverAuthBusy) onDismiss() },
        dismissEnabled = !serverAuthBusy,
        centered = false,
        actions = {
            PfGlassButton(
                text = "取消",
                size = PfButtonSize.SMALL,
                enabled = !serverAuthBusy,
                onClick = onDismiss,
            )
            PfCtaButton(
                text = if (serverAuthBusy) "正在注销…" else "确认注销",
                size = PfButtonSize.SMALL,
                danger = true,
                busy = serverAuthBusy,
                enabled = !serverAuthBusy && password.isNotEmpty(),
                onClick = { onConfirmDelete(password) },
            )
        },
    ) {
        Spacer(Modifier.height(14.dp))
        PfInput(
            value = password,
            onValueChange = { password = it },
            placeholder = "当前密码",
            leadingIcon = PfIconName.LOCK,
            isPassword = true,
            passwordVisible = showPassword,
            onTogglePasswordVisible = { showPassword = !showPassword },
            enabled = !serverAuthBusy,
            isError = serverAuthNotice.isNotEmpty(),
            modifier = Modifier.fillMaxWidth(),
        )
        if (serverAuthNotice.isNotEmpty()) {
            Text(
                text = serverAuthNotice,
                color = g.err,
                fontSize = g.type.label,
                modifier = Modifier.padding(start = 4.dp, top = 8.dp),
            )
        }
    }
}

/**
 * 独立入口封装（供外部直接打开某个设置子页时使用）。
 */
@Composable
fun SettingsScreen(
    initialTab: String,
    prefs: ServerPreferences,
    codecReport: HardwareCodecReport,
    appVersion: String,
    appUpdate: AppUpdateUiState = AppUpdateUiState(),
    serverAuthBusy: Boolean = false,
    serverAuthNotice: String = "",
    serverProbeBusy: Boolean = false,
    serverProbeError: String = "",
    agentSettings: AgentSettings,
    agentSaveNotice: String,
    agentSaveNoticeOk: Boolean,
    playbookCount: Int = 0,
    sessionActive: Boolean = false,
    capabilities: PlatformCapabilities = PlatformCapabilities.AndroidController,
    onBack: () -> Unit,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (resolutionMode: String, bitrateMode: String, bitrateKbps: Int) -> Unit = { _, _, _ -> },
    onUpdateControlDefaults: (defaultTouchpad: Boolean, defaultMuted: Boolean) -> Unit,
    onSaveServerConfig: (rawServerInput: String) -> Unit = {},
    onRequestServerAuth: (mode: String) -> Unit = {},
    onLogoutServerAccount: () -> Unit = {},
    onDeleteServerAccount: (currentPassword: String) -> Unit = {},
    onClearServerAuthNotice: () -> Unit = {},
    onUpdateForceRelay: (Boolean) -> Unit = {},
    onSaveAgentSettings: (AgentSettingsSaveRequest) -> Unit,
    onClearAgentPlaybook: () -> Unit = {},
    onResolveSavedAgentChannelKey: (String) -> String = { "" },
    onSelectUpdateSource: (sourceId: String, customUrl: String) -> Unit = { _, _ -> },
    onCheckForUpdates: () -> Unit = {},
    onStartAppUpdate: () -> Unit = {},
    onCancelAppUpdate: () -> Unit = {},
    onInstallDownloadedUpdate: () -> Unit = {},
) {
    var activeSubPage by remember(initialTab) { mutableStateOf(initialTab.ifEmpty { null }) }
    var deleteDialogOpen by remember { mutableStateOf(false) }

    LaunchedEffect(prefs.isAccountLoggedIn) {
        if (!prefs.isAccountLoggedIn && deleteDialogOpen) {
            deleteDialogOpen = false
        }
    }

    Box(modifier = Modifier.fillMaxSize()) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .pfBackdropBlur(blurred = deleteDialogOpen),
        ) {
            PfWallpaper(scaleFactor = 0.62f)
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .statusBarsPadding()
                    .padding(horizontal = 18.dp),
            ) {
                val sub = activeSubPage
                if (sub == null) {
                    BackHandler(onBack = onBack)
                    SettingsRootContent(
                        prefs = prefs,
                        appUpdate = appUpdate,
                        capabilities = capabilities,
                        onOpenSubPage = { activeSubPage = it },
                    )
                } else {
                    SettingsSubPageContent(
                        subPageId = sub,
                        prefs = prefs,
                        codecReport = codecReport,
                        appVersion = appVersion,
                        appUpdate = appUpdate,
                        serverAuthBusy = serverAuthBusy,
                        serverProbeBusy = serverProbeBusy,
                        serverProbeError = serverProbeError,
                        agentSettings = agentSettings,
                        agentSaveNotice = agentSaveNotice,
                        agentSaveNoticeOk = agentSaveNoticeOk,
                        playbookCount = playbookCount,
                        sessionActive = sessionActive,
                        capabilities = capabilities,
                        onBack = {
                            if (initialTab.isNotEmpty()) onBack() else activeSubPage = null
                        },
                        onThemeModeChange = onThemeModeChange,
                        onUpdateStreamDefaults = onUpdateStreamDefaults,
                        onUpdateControlDefaults = onUpdateControlDefaults,
                        onSaveServerConfig = onSaveServerConfig,
                        onRequestServerAuth = onRequestServerAuth,
                        onLogoutServerAccount = onLogoutServerAccount,
                        onRequestDeleteAccountDialog = {
                            onClearServerAuthNotice()
                            deleteDialogOpen = true
                        },
                        onClearServerAuthNotice = onClearServerAuthNotice,
                        onUpdateForceRelay = onUpdateForceRelay,
                        onSaveAgentSettings = onSaveAgentSettings,
                        onClearAgentPlaybook = onClearAgentPlaybook,
                        onResolveSavedAgentChannelKey = onResolveSavedAgentChannelKey,
                        onSelectUpdateSource = onSelectUpdateSource,
                        onCheckForUpdates = onCheckForUpdates,
                        onStartAppUpdate = onStartAppUpdate,
                        onCancelAppUpdate = onCancelAppUpdate,
                        onInstallDownloadedUpdate = onInstallDownloadedUpdate,
                    )
                }
            }
        }

        if (deleteDialogOpen && prefs.isAccountLoggedIn) {
            DeleteAccountModalDialog(
                serverAuthBusy = serverAuthBusy,
                serverAuthNotice = serverAuthNotice,
                onDismiss = { deleteDialogOpen = false },
                onConfirmDelete = onDeleteServerAccount,
            )
        }
    }
}

/* ═══════════════════════ 1. 显示 (`SET.display(false)`) ═══════════════════════ */
@Composable
private fun DisplaySettingsSubPage(
    prefs: ServerPreferences,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (String, String, Int) -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val context = LocalContext.current
    val (deviceLandW, deviceLandH) = remember(context) { resolveLocalDeviceLandscapePixels(context) }
    val activeMode = ThemeMode.fromId(prefs.themeMode)

    SettingsGlassCard {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Text(
                text = "颜色模式",
                color = g.ink,
                fontSize = g.type.rowTitle,
                fontWeight = FontWeight.SemiBold,
            )
            PfThemePreviewPicker(
                activeMode = activeMode,
                onSelect = { onThemeModeChange(it.id) },
            )
        }
    }

    PfSectionTitle(title = "远程画面")
    SettingsGlassCard {
        SettingsBlockRow(title = "默认分辨率") {
            PfSelect(
                items = listOf(
                    "match_device" to "匹配本设备 ${deviceLandW}×${deviceLandH}",
                    "native" to "原生",
                    "adaptive" to "自适应窗口",
                    "cap_2160p" to "最高 4K",
                    "cap_1440p" to "最高 2K",
                    "cap_1080p" to "最高 1080p",
                    "cap_720p" to "最高 720p",
                ),
                selected = prefs.resolutionMode,
                onSelect = { mode -> onUpdateStreamDefaults(mode, prefs.bitrateMode, prefs.bitrateKbps) },
            )
        }
        PfHairline()
        SettingsBlockRow(title = "默认码率") {
            PfSegmentedControl(
                options = listOf("自适应", "固定"),
                selectedIndex = if (prefs.bitrateMode == "fixed") 1 else 0,
                minItemWidth = 68.dp,
                onSelect = { idx ->
                    val nextMode = if (idx == 1) "fixed" else "auto"
                    onUpdateStreamDefaults(prefs.resolutionMode, nextMode, prefs.bitrateKbps)
                },
            )
            if (prefs.bitrateMode == "fixed") {
                val presetOptions = listOf(
                    4000 to "4 Mbps",
                    8000 to "8 Mbps",
                    15000 to "15 Mbps",
                    20000 to "20 Mbps",
                    35000 to "35 Mbps",
                    50000 to "50 Mbps",
                )
                val currentMbps = presetOptions.minByOrNull { kotlin.math.abs(it.first - prefs.bitrateKbps) }?.first ?: 20000
                PfSelect(
                    items = presetOptions,
                    selected = currentMbps,
                    onSelect = { kbps -> onUpdateStreamDefaults(prefs.resolutionMode, "fixed", kbps) },
                )
            }
        }
    }
}

/* ═══════════════════════ 2. 控制 (`SET.control(false)`) ═══════════════════════ */
@Composable
private fun ControlSettingsSubPage(
    prefs: ServerPreferences,
    capabilities: PlatformCapabilities,
    onUpdateControlDefaults: (Boolean, Boolean) -> Unit,
) {
    val g = LocalPlayfastGlass.current

    PfSectionTitle(title = "控制远端时", modifier = Modifier.padding(top = 4.dp))
    SettingsGlassCard {
        SettingsInlineRow(title = "默认触控板模式") {
            PfSwitch(
                checked = prefs.defaultTouchpadMode,
                onCheckedChange = { onUpdateControlDefaults(it, prefs.defaultMuted) },
            )
        }
        PfHairline()
        SettingsInlineRow(title = "默认静音") {
            PfSwitch(
                checked = prefs.defaultMuted,
                onCheckedChange = { onUpdateControlDefaults(prefs.defaultTouchpadMode, it) },
            )
        }
    }

    if (capabilities.isTouchDevice) {
        PfSectionTitle(title = "手势")
        SettingsGlassCard {
            val gestures = listOf(
                "单指滑动" to "移动光标",
                "单指轻点" to "左键",
                "双指轻点" to "右键",
                "长按后拖动" to "拖动",
                "双指滑动" to "滚动",
                "双指捏合" to "缩放",
            )
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 10.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                gestures.forEach { (gesture, action) ->
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            text = gesture,
                            color = g.muted,
                            fontSize = g.type.body,
                        )
                        Text(
                            text = action,
                            color = g.ink,
                            fontSize = g.type.meta,
                            fontWeight = FontWeight.SemiBold,
                        )
                    }
                }
            }
        }
    }
}

/* ═══════════════════════ 3. 网络 (`SET.network(false)`) ═══════════════════════ */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun NetworkSettingsSubPage(
    prefs: ServerPreferences,
    serverAuthBusy: Boolean,
    serverProbeBusy: Boolean,
    serverProbeError: String,
    focusServerInput: Boolean,
    onConsumedServerInputFocus: () -> Unit,
    onSaveServerConfig: (String) -> Unit,
    onRequestServerAuth: (String) -> Unit,
    onLogoutServerAccount: () -> Unit,
    onRequestDeleteAccountDialog: () -> Unit,
    onClearServerAuthNotice: () -> Unit,
    onUpdateForceRelay: (Boolean) -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val context = LocalContext.current
    val focusRequester = remember { FocusRequester() }
    var serverAddrText by remember(prefs.displayServerAddress) { mutableStateOf(prefs.displayServerAddress) }
    var forceRelay by remember(prefs.forceRelay) { mutableStateOf(prefs.forceRelay) }

    LaunchedEffect(focusServerInput) {
        if (focusServerInput) {
            runCatching { focusRequester.requestFocus() }
            onConsumedServerInputFocus()
        }
    }

    PfSectionTitle(title = "中转服务器", modifier = Modifier.padding(top = 4.dp))
    SettingsGlassCard {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                PfInput(
                    value = serverAddrText,
                    onValueChange = {
                        serverAddrText = it
                        onClearServerAuthNotice()
                    },
                    placeholder = "pf.example.com",
                    leadingIcon = PfIconName.GLOBE,
                    enabled = !serverProbeBusy && !serverAuthBusy,
                    isError = serverProbeError.isNotEmpty(),
                    tabularNums = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                    focusRequester = focusRequester,
                    modifier = Modifier.weight(1f),
                )

                val trimmedAddr = serverAddrText.trim()
                val canSave = !serverProbeBusy && !serverAuthBusy && trimmedAddr.isNotEmpty()
                PfCtaButton(
                    text = "保存",
                    size = PfButtonSize.SMALL,
                    busy = serverProbeBusy,
                    enabled = canSave,
                    onClick = { onSaveServerConfig(trimmedAddr) },
                    modifier = Modifier.height(46.dp),
                )

                if (prefs.hasConfiguredServer) {
                    PfGlassButton(
                        text = "清空",
                        size = PfButtonSize.SMALL,
                        enabled = !serverProbeBusy && !serverAuthBusy,
                        onClick = {
                            serverAddrText = ""
                            onSaveServerConfig("")
                        },
                        modifier = Modifier.height(46.dp),
                    )
                }
            }
            if (serverProbeError.isNotEmpty()) {
                Text(
                    text = serverProbeError,
                    color = g.err,
                    fontSize = g.type.label,
                    modifier = Modifier.padding(start = 4.dp),
                )
            }
        }
    }

    PfSectionTitle(title = "账号")
    SettingsGlassCard {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                PfAvatar(
                    letter = if (prefs.isAccountLoggedIn) prefs.accountUsername.ifBlank { "A" } else "?",
                    size = 40.dp,
                    inactive = !prefs.isAccountLoggedIn,
                )
                Column(
                    modifier = Modifier.weight(1f),
                    verticalArrangement = Arrangement.spacedBy(2.dp),
                ) {
                    Text(
                        text = if (prefs.isAccountLoggedIn) prefs.accountUsername else "未登录",
                        color = g.ink,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.SemiBold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        text = if (prefs.hasConfiguredServer) prefs.displayServerAddress else "请先填写中转服务器",
                        color = g.muted,
                        fontSize = g.type.label,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
            }

            if (prefs.hasConfiguredServer) {
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    PfGlassButton(
                        text = "打开网页",
                        size = PfButtonSize.SMALL,
                        leadingIcon = PfIconName.EXT,
                        enabled = !serverAuthBusy,
                        onClick = {
                            val url = PlayfastClientNative.buildServerWebPortalUrlStr(prefs.displayServerAddress)
                            if (url.isNotEmpty()) {
                                runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) }
                            }
                        },
                    )
                    if (!prefs.isAccountLoggedIn) {
                        PfCtaButton(
                            text = "登录",
                            size = PfButtonSize.SMALL,
                            enabled = !serverAuthBusy,
                            onClick = { onRequestServerAuth("login") },
                        )
                    } else {
                        PfGlassButton(
                            text = "退出登录",
                            size = PfButtonSize.SMALL,
                            enabled = !serverAuthBusy,
                            onClick = onLogoutServerAccount,
                        )
                        if (prefs.accountRole != "admin" && prefs.accountUsername != "admin") {
                            PfGlassButton(
                                text = "注销账号",
                                size = PfButtonSize.SMALL,
                                danger = true,
                                enabled = !serverAuthBusy,
                                onClick = onRequestDeleteAccountDialog,
                            )
                        }
                    }
                }
            }
        }
    }

    PfSectionTitle(title = "连接")
    SettingsGlassCard {
        SettingsInlineRow(title = "始终使用中继") {
            PfSwitch(
                checked = forceRelay,
                onCheckedChange = {
                    forceRelay = it
                    onUpdateForceRelay(it)
                },
            )
        }
    }
}

/* ═══════════════════════ 5. 关于 (`SET.about(false)`) ═══════════════════════ */
@Composable
private fun AboutSettingsSubPage(
    prefs: ServerPreferences,
    codecReport: HardwareCodecReport,
    appVersion: String,
    updateState: AppUpdateUiState,
    onSelectUpdateSource: (String, String) -> Unit,
    onCheckForUpdates: () -> Unit,
    onStartAppUpdate: () -> Unit,
    onCancelAppUpdate: () -> Unit,
    onInstallDownloadedUpdate: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    var customUrlText by remember(prefs.customUpdateUrl) { mutableStateOf(prefs.customUpdateUrl) }
    val targetVer = updateState.latestVersion.removePrefix("v").ifBlank { appVersion }

    // Brand card
    SettingsGlassCard {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            PfBrandMark(size = 48.dp, cornerRadius = 15.dp)
            Column {
                Text(
                    text = "Playfast",
                    color = g.ink,
                    fontSize = g.type.brandTitle,
                    fontWeight = FontWeight.Bold,
                )
                Text(
                    text = "v${appVersion.removePrefix("v")}",
                    style = TextStyle(
                        color = g.muted,
                        fontSize = g.type.meta,
                    ).tabular(),
                    modifier = Modifier.padding(top = 3.dp),
                )
            }
        }
    }

    // Update card (6 states from SET.about)
    PfSectionTitle(title = "更新")
    SettingsGlassCard {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 12.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                when {
                    updateState.checking -> {
                        Row(
                            modifier = Modifier.weight(1f),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            PfSpinner(size = 15.dp)
                            Text(
                                text = "正在检查更新…",
                                color = g.muted,
                                fontSize = g.type.panelTitle,
                                fontWeight = FontWeight.SemiBold,
                            )
                        }
                        PfGlassButton(
                            text = "检查更新",
                            size = PfButtonSize.SMALL,
                            enabled = false,
                            onClick = {},
                        )
                    }
                    updateState.downloading -> {
                        val pct = (updateState.progress.coerceIn(0f, 1f) * 100f).roundToInt()
                        Text(
                            text = "正在下载 v$targetVer · $pct%",
                            style = TextStyle(
                                color = g.ink,
                                fontSize = g.type.panelTitle,
                                fontWeight = FontWeight.SemiBold,
                            ).tabular(),
                            modifier = Modifier.weight(1f),
                        )
                        PfGlassButton(
                            text = "取消",
                            size = PfButtonSize.SMALL,
                            onClick = onCancelAppUpdate,
                        )
                    }
                    updateState.readyToInstall -> {
                        Row(
                            modifier = Modifier.weight(1f),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            PfIcon(name = PfIconName.CHECK, tint = g.ok, size = 15.dp)
                            Text(
                                text = "v$targetVer 已就绪",
                                style = TextStyle(
                                    color = g.ok,
                                    fontSize = g.type.panelTitle,
                                    fontWeight = FontWeight.SemiBold,
                                ).tabular(),
                            )
                        }
                        PfCtaButton(
                            text = "安装 v$targetVer",
                            size = PfButtonSize.SMALL,
                            onClick = onInstallDownloadedUpdate,
                        )
                    }
                    updateState.error -> {
                        Row(
                            modifier = Modifier.weight(1f),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            PfIcon(name = PfIconName.ALERT, tint = g.err, size = 15.dp)
                            Text(
                                text = updateState.statusText.ifBlank { "更新包校验失败" },
                                color = g.err,
                                fontSize = g.type.panelTitle,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                        PfGlassButton(
                            text = "重试",
                            size = PfButtonSize.SMALL,
                            onClick = {
                                if (updateState.updateAvailable) onStartAppUpdate() else onCheckForUpdates()
                            },
                        )
                    }
                    updateState.updateAvailable -> {
                        Text(
                            text = "新版本 v$targetVer",
                            style = TextStyle(
                                color = g.accent,
                                fontSize = g.type.panelTitle,
                                fontWeight = FontWeight.SemiBold,
                            ).tabular(),
                            modifier = Modifier.weight(1f),
                        )
                        PfGlassButton(
                            text = "检查更新",
                            size = PfButtonSize.SMALL,
                            onClick = onCheckForUpdates,
                        )
                        PfCtaButton(
                            text = "更新",
                            size = PfButtonSize.SMALL,
                            onClick = onStartAppUpdate,
                        )
                    }
                    else -> {
                        Row(
                            modifier = Modifier.weight(1f),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            PfIcon(name = PfIconName.CHECK, tint = g.ok, size = 15.dp)
                            Text(
                                text = "已是最新版本",
                                color = g.ok,
                                fontSize = g.type.panelTitle,
                                fontWeight = FontWeight.SemiBold,
                            )
                        }
                        PfGlassButton(
                            text = "检查更新",
                            size = PfButtonSize.SMALL,
                            onClick = onCheckForUpdates,
                        )
                    }
                }
            }

            if (updateState.downloading) {
                PfProgressBar(
                    progress = updateState.progress,
                    modifier = Modifier.padding(top = 12.dp),
                )
            }

            Text(
                text = "下载源",
                color = g.muted,
                fontSize = g.type.label,
                modifier = Modifier.padding(top = 14.dp, bottom = 8.dp),
            )
            PfSelect(
                items = AppUpdateLogic.SOURCE_PRESETS.map { it.id to it.label },
                selected = prefs.updateSourceId,
                enabled = !updateState.checking && !updateState.downloading,
                onSelect = { sourceId -> onSelectUpdateSource(sourceId, customUrlText) },
            )

            if (prefs.updateSourceId == "custom") {
                PfInput(
                    value = customUrlText,
                    onValueChange = {
                        customUrlText = it
                        onSelectUpdateSource("custom", it)
                    },
                    placeholder = "https://mirror.example.com",
                    leadingIcon = PfIconName.GLOBE,
                    enabled = !updateState.checking && !updateState.downloading,
                    tabularNums = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 10.dp),
                )
            }
        }
    }

    // Hardware decoding card (`SET.about(false)` -> `.spec.mono`)
    PfSectionTitle(title = "硬件解码")
    SettingsGlassCard {
        val specs = listOf(
            "AV1" to codecReport.av1Decoder.ifEmpty { "不支持" },
            "HEVC" to codecReport.hevcDecoder.ifEmpty { "不支持" },
            "H.264" to codecReport.h264Decoder.ifEmpty { "不支持" },
        )
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(9.dp),
        ) {
            specs.forEach { (codec, decoder) ->
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(
                        text = codec,
                        color = g.muted,
                        fontSize = g.type.label,
                        fontFamily = FontFamily.Monospace,
                        modifier = Modifier.width(84.dp),
                    )
                    Text(
                        text = decoder,
                        color = g.ink,
                        fontSize = g.type.label,
                        fontWeight = FontWeight.SemiBold,
                        fontFamily = FontFamily.Monospace,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f),
                    )
                }
            }
        }
    }
}

@Composable
private fun SettingsGlassCard(
    content: @Composable ColumnScope.() -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .pfGlass(shape = RoundedCornerShape(g.radii.card), strong = false)
            .padding(horizontal = 16.dp, vertical = 4.dp),
        content = content,
    )
}

@Composable
private fun SettingsInlineRow(
    title: String,
    trailing: @Composable () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 13.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(
            text = title,
            color = g.ink,
            fontSize = g.type.rowTitle,
            fontWeight = FontWeight.SemiBold,
            modifier = Modifier.weight(1f),
        )
        trailing()
    }
}

@Composable
private fun SettingsBlockRow(
    title: String,
    content: @Composable ColumnScope.() -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 13.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(
            text = title,
            color = g.ink,
            fontSize = g.type.rowTitle,
            fontWeight = FontWeight.SemiBold,
        )
        content()
    }
}
