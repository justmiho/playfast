package com.playfast.android.ui.home

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.data.SavedDevice
import com.playfast.android.data.ServerBundleParser
import com.playfast.android.data.ServerPreferences
import com.playfast.android.nativebridge.HardwareCodecReport
import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.agent.AgentSettingsSaveRequest
import com.playfast.android.ui.components.ControlCodeVisualTransformation
import com.playfast.android.ui.components.PfBanner
import com.playfast.android.ui.components.PfBottomSheet
import com.playfast.android.ui.components.PfBottomTabBar
import com.playfast.android.ui.components.PfButtonSize
import com.playfast.android.ui.components.PfChip
import com.playfast.android.ui.components.PfCtaButton
import com.playfast.android.ui.components.PfDeviceGlyph
import com.playfast.android.ui.components.PfFieldLabel
import com.playfast.android.ui.components.PfFloatingToast
import com.playfast.android.ui.components.PfGlassButton
import com.playfast.android.ui.components.PfHairline
import com.playfast.android.ui.components.PfIcon
import com.playfast.android.ui.components.PfIconButton
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfInput
import com.playfast.android.ui.components.PfLinkButton
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.PfSearchBar
import com.playfast.android.ui.components.PfSectionTitle
import com.playfast.android.ui.components.PfSegmentedControl
import com.playfast.android.ui.components.PfSemanticKind
import com.playfast.android.ui.components.PfSpinner
import com.playfast.android.ui.components.PfStatusDot
import com.playfast.android.ui.components.PfSwitch
import com.playfast.android.ui.components.PfWallpaper
import com.playfast.android.ui.components.pfBackdropBlur
import com.playfast.android.ui.components.pfGlass
import com.playfast.android.ui.components.pfInset
import com.playfast.android.ui.settings.DeleteAccountModalDialog
import com.playfast.android.ui.settings.SettingsRootContent
import com.playfast.android.ui.settings.SettingsSubPageContent
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.tabular
import kotlinx.coroutines.delay
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

data class HomeUiState(
    val serverPrefs: ServerPreferences,
    val hasBuiltinServer: Boolean,
    val builtinServerAddress: String,
    val codecReport: HardwareCodecReport,
    val devices: List<SavedDevice>,
    val searchQuery: String = "",
    val relayStatus: String = "unconfigured", // "unconfigured" | "connecting" | "online" | "unavailable"
    val relayUnavailable: Boolean = false,
    val connecting: Boolean = false,
    val connectingDeviceId: String = "",
    val connectionStage: String = "idle", // "idle" | "connecting" | "loading_frame" | "connected"
    val errorMessage: String = "",
    val lastErrorDeviceId: String = "",
    val lastErrorCategory: String = "",
    val lastDisconnectDeviceId: String = "",
    val lastDisconnectReason: String = "",
    val authRetryDevice: SavedDevice? = null,
    val authDialogOpen: Boolean = false,
    val authDialogMode: String = "login",
    val serverAuthBusy: Boolean = false,
    val serverAuthNotice: String = "",
    val serverAuthError: Boolean = false,
    val probedServerRegMode: String = "",
    val probedServerAddress: String = "",
    val probedEmailVerify: Boolean = false,
    val serverProbeError: String = "",
    val serverProbeBusy: Boolean = false,
    val emailCodeSending: Boolean = false,
    val emailCodeCooldown: Int = 0,
    val emailCodeNotice: String = "",
    val accountOnlineCount: Int = 0,
    val accountTotalCount: Int = 0,
    val agentSettings: AgentSettings = AgentSettings(),
    val agentSaveNotice: String = "",
    val agentSaveNoticeOk: Boolean = true,
    val agentFetchingModels: Boolean = false,
    val agentModelsFetchStatus: String = "",
    val agentModelsFetchOk: Boolean = true,
    val agentFetchedModels: List<String> = emptyList(),
    val settingsOpen: Boolean = false,
    val settingsTab: String = "display",
    val appVersion: String = "0.1.0",
    val appUpdate: AppUpdateUiState = AppUpdateUiState(),
) {
    val filteredAccountDevices: List<SavedDevice>
        get() = devices.filter { d ->
            d.sameAccount && PlayfastClientNative.deviceMatchesQueryStr(d.deviceId, d.hostName, searchQuery)
        }

    val filteredRecentDevices: List<SavedDevice>
        get() = devices.filter { d ->
            !d.sameAccount && PlayfastClientNative.deviceMatchesQueryStr(d.deviceId, d.hostName, searchQuery)
        }
}

/**
 * 1:1 复刻 playfast_c_full_prototype.html 手机竖屏三 Tab 液态玻璃外壳 (`mShell`)：
 * Tab 0 `设备` (`mHome`) / Tab 1 `连接` (`mConnect`) / Tab 2 `设置` (`mSettingsList` & `mSettingsPage`)
 * + `mSheet` / `mLogin` / `d-unlock` / `d-delete` / `h-pair-expired` / `d-del-account` / `h-disconnected`。
 */
@Composable
fun HomeScreen(
    state: HomeUiState,
    capabilities: PlatformCapabilities = PlatformCapabilities.AndroidController,
    onConnect: (target: String, accessCode: String, serverMode: Boolean, certFingerprint: String) -> Unit,
    onCancelConnecting: () -> Unit = {},
    onQuickConnectDevice: (SavedDevice) -> Unit,
    onUpdateDeviceCode: (SavedDevice, String) -> Unit,
    onDismissAuthRetry: () -> Unit,
    onRemoveDevice: (SavedDevice) -> Unit,
    onSaveDeviceUnlock: (deviceId: String, plainSecret: String, unlockKind: String, autoUnlock: Boolean) -> Unit = { _, _, _, _ -> },
    onClearDeviceUnlock: (deviceId: String) -> Unit = {},
    onSearchQueryChange: (String) -> Unit = {},
    onRequestServerAuth: (mode: String) -> Unit = {},
    onCloseServerAuth: () -> Unit = {},
    onLoginServerAccount: (serverInput: String, username: String, password: String) -> Unit = { _, _, _ -> },
    onRegisterServerAccount: (serverInput: String, email: String, password: String, inviteCode: String, emailCode: String) -> Unit = { _, _, _, _, _ -> },
    onSendServerEmailCode: (serverInput: String, email: String, inviteCode: String) -> Unit = { _, _, _ -> },
    onProbeServerPublicInfo: (serverInput: String) -> Unit = {},
    onLogoutServerAccount: () -> Unit = {},
    onDeleteServerAccount: (currentPassword: String) -> Unit = {},
    onClearServerAuthNotice: () -> Unit = {},
    onOpenSettings: (tab: String) -> Unit = {},
    onCloseSettings: () -> Unit = {},
    onThemeModeChange: (String) -> Unit = {},
    onUpdateStreamDefaults: (resolutionMode: String, bitrateMode: String, bitrateKbps: Int) -> Unit = { _, _, _ -> },
    onUpdateControlDefaults: (defaultTouchpad: Boolean, defaultMuted: Boolean) -> Unit = { _, _ -> },
    onSaveServerConfig: (rawServerInput: String) -> Unit = {},
    onUpdateForceRelay: (Boolean) -> Unit = {},
    onSaveAgentSettings: (AgentSettingsSaveRequest) -> Unit = {},
    onClearAgentPlaybook: () -> Unit = {},
    onResolveSavedAgentChannelKey: (String) -> String = { "" },
    onSelectUpdateSource: (sourceId: String, customUrl: String) -> Unit = { _, _ -> },
    onCheckForUpdates: () -> Unit = {},
    onStartAppUpdate: () -> Unit = {},
    onCancelAppUpdate: () -> Unit = {},
    onInstallDownloadedUpdate: () -> Unit = {},
    onClearError: () -> Unit,
    onClearDisconnect: () -> Unit = {},
) {
    var activeTab by remember { mutableIntStateOf(0) }
    var settingsSubPage by remember { mutableStateOf<String?>(null) }
    var focusServerInput by remember { mutableStateOf(false) }

    var sheetDeviceId by remember { mutableStateOf<String?>(null) }
    var unlockEditDeviceId by remember { mutableStateOf<String?>(null) }
    var deleteConfirmDeviceId by remember { mutableStateOf<String?>(null) }
    var manualPairDeviceId by remember { mutableStateOf<String?>(null) }
    var deleteAccountDialogOpen by remember { mutableStateOf(false) }

    val navigateToSettingsSubPage = { subId: String, focusServer: Boolean ->
        activeTab = 2
        settingsSubPage = subId
        focusServerInput = focusServer
    }

    // Respond to external openSettings("network" / "display" / ...) commands from ViewModel
    LaunchedEffect(state.settingsOpen, state.settingsTab) {
        if (state.settingsOpen) {
            activeTab = 2
            settingsSubPage = state.settingsTab.ifBlank { null }
            onCloseSettings()
        }
    }

    // When a quick-connect on a specific device fails (e.g. `h-err-busy` "对方正被其他设备控制"),
    // surface the device detail bottom sheet inline on Tab 0 rather than silently swallowing it.
    LaunchedEffect(state.errorMessage, state.lastErrorDeviceId) {
        if (activeTab == 0 && state.errorMessage.isNotEmpty() && state.lastErrorDeviceId.isNotEmpty()) {
            if (state.devices.any { it.deviceId == state.lastErrorDeviceId }) {
                sheetDeviceId = state.lastErrorDeviceId
            }
        }
    }

    // Auto-dismiss post-disconnect floating toast after 4.5s
    LaunchedEffect(state.lastDisconnectReason) {
        if (state.lastDisconnectReason.isNotEmpty()) {
            delay(4500L)
            onClearDisconnect()
        }
    }

    LaunchedEffect(state.serverPrefs.isAccountLoggedIn) {
        if (!state.serverPrefs.isAccountLoggedIn && deleteAccountDialogOpen) {
            deleteAccountDialogOpen = false
        }
    }

    // Return to Tab 0 easily with hardware Back when on Tab 1 or Tab 2 root
    BackHandler(enabled = activeTab != 0 && settingsSubPage == null) {
        activeTab = 0
    }

    val sheetDevice = remember(sheetDeviceId, state.devices) {
        sheetDeviceId?.let { id -> state.devices.firstOrNull { it.deviceId == id } }
    }
    val unlockEditDevice = remember(unlockEditDeviceId, state.devices) {
        unlockEditDeviceId?.let { id -> state.devices.firstOrNull { it.deviceId == id } }
    }
    val deleteConfirmDevice = remember(deleteConfirmDeviceId, state.devices) {
        deleteConfirmDeviceId?.let { id -> state.devices.firstOrNull { it.deviceId == id } }
    }
    val pairPromptDevice = state.authRetryDevice ?: remember(manualPairDeviceId, state.devices) {
        manualPairDeviceId?.let { id -> state.devices.firstOrNull { it.deviceId == id } }
    }

    val hasModalOverlay = state.authDialogOpen ||
        pairPromptDevice != null ||
        unlockEditDevice != null ||
        deleteConfirmDevice != null ||
        (deleteAccountDialogOpen && state.serverPrefs.isAccountLoggedIn) ||
        sheetDevice != null

    val hideBottomTab = activeTab == 2 && settingsSubPage != null

    Box(modifier = Modifier.fillMaxSize()) {
        // ───── Backdrop Layer (blurred on API 31+ when any sheet/dialog is active)
        Box(
            modifier = Modifier
                .fillMaxSize()
                .pfBackdropBlur(blurred = hasModalOverlay),
        ) {
            PfWallpaper(scaleFactor = 0.62f)

            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .statusBarsPadding()
                    .padding(horizontal = 18.dp),
            ) {
                when (activeTab) {
                    0 -> MobileHomeTab(
                        state = state,
                        onSwitchToConnectTab = {
                            onClearError()
                            activeTab = 1
                        },
                        onSearchQueryChange = onSearchQueryChange,
                        onOpenLogin = { onRequestServerAuth("login") },
                        onOpenNetworkSettings = { navigateToSettingsSubPage("network", true) },
                        onSelectDeviceRow = { dev ->
                            onClearDisconnect()
                            sheetDeviceId = dev.deviceId
                        },
                        onConnectDeviceAction = { dev ->
                            onClearError()
                            onClearDisconnect()
                            if (dev.canOneClickConnect) {
                                onQuickConnectDevice(dev)
                            } else {
                                manualPairDeviceId = dev.deviceId
                            }
                        },
                    )
                    1 -> MobileConnectTab(
                        state = state,
                        onConnect = onConnect,
                        onOpenLogin = { onRequestServerAuth("login") },
                        onOpenNetworkSettings = { navigateToSettingsSubPage("network", true) },
                        onClearError = onClearError,
                    )
                    2 -> {
                        val sub = settingsSubPage
                        if (sub == null) {
                            SettingsRootContent(
                                prefs = state.serverPrefs,
                                appUpdate = state.appUpdate,
                                capabilities = capabilities,
                                onOpenSubPage = { nextSub -> settingsSubPage = nextSub },
                            )
                        } else {
                            SettingsSubPageContent(
                                subPageId = sub,
                                prefs = state.serverPrefs,
                                codecReport = state.codecReport,
                                appVersion = state.appVersion,
                                appUpdate = state.appUpdate,
                                serverAuthBusy = state.serverAuthBusy,
                                serverProbeBusy = state.serverProbeBusy,
                                serverProbeError = state.serverProbeError,
                                focusServerInput = focusServerInput,
                                onConsumedServerInputFocus = { focusServerInput = false },
                                agentSettings = state.agentSettings,
                                agentSaveNotice = state.agentSaveNotice,
                                agentSaveNoticeOk = state.agentSaveNoticeOk,
                                capabilities = capabilities,
                                onBack = { settingsSubPage = null },
                                onThemeModeChange = onThemeModeChange,
                                onUpdateStreamDefaults = onUpdateStreamDefaults,
                                onUpdateControlDefaults = onUpdateControlDefaults,
                                onSaveServerConfig = onSaveServerConfig,
                                onRequestServerAuth = onRequestServerAuth,
                                onLogoutServerAccount = onLogoutServerAccount,
                                onRequestDeleteAccountDialog = {
                                    onClearServerAuthNotice()
                                    deleteAccountDialogOpen = true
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
            }

            if (!hideBottomTab) {
                PfBottomTabBar(
                    selectedTab = activeTab,
                    onSelectTab = { next ->
                        activeTab = next
                        if (next != 2) {
                            settingsSubPage = null
                        }
                    },
                    modifier = Modifier.align(Alignment.BottomCenter),
                )
            }

            if (state.lastDisconnectReason.isNotEmpty() && !hasModalOverlay) {
                PfFloatingToast(
                    text = state.lastDisconnectReason,
                    icon = PfIconName.INFO,
                    bottomOffset = if (hideBottomTab) 32.dp else 104.dp,
                )
            }
        }

        // ───── Modal & Bottom Sheet Overlay Layer (strictly 1 active modal at top priority)
        when {
            state.authDialogOpen -> {
                ServerAuthBottomSheet(
                    initialMode = state.authDialogMode,
                    state = state,
                    onDismiss = onCloseServerAuth,
                    onLogin = onLoginServerAccount,
                    onRegister = onRegisterServerAccount,
                    onSendEmailCode = onSendServerEmailCode,
                    onProbePublicInfo = onProbeServerPublicInfo,
                    onClearNotice = onClearServerAuthNotice,
                )
            }
            pairPromptDevice != null -> {
                PairExpiredModalDialog(
                    device = pairPromptDevice,
                    isExpired = state.authRetryDevice != null,
                    onDismiss = {
                        manualPairDeviceId = null
                        onDismissAuthRetry()
                    },
                    onSubmitCode = { code ->
                        val targetDev = pairPromptDevice
                        manualPairDeviceId = null
                        onDismissAuthRetry()
                        onUpdateDeviceCode(targetDev, code)
                    },
                )
            }
            unlockEditDevice != null -> {
                DeviceUnlockModalDialog(
                    device = unlockEditDevice,
                    onDismiss = { unlockEditDeviceId = null },
                    onSave = { secret, kind, autoUnlock ->
                        onSaveDeviceUnlock(unlockEditDevice.deviceId, secret, kind, autoUnlock)
                        unlockEditDeviceId = null
                    },
                    onClear = {
                        onClearDeviceUnlock(unlockEditDevice.deviceId)
                        unlockEditDeviceId = null
                    },
                )
            }
            deleteConfirmDevice != null -> {
                DeleteDeviceModalDialog(
                    device = deleteConfirmDevice,
                    onDismiss = { deleteConfirmDeviceId = null },
                    onConfirmDelete = {
                        val targetDev = deleteConfirmDevice
                        deleteConfirmDeviceId = null
                        if (sheetDeviceId == targetDev.deviceId) {
                            sheetDeviceId = null
                        }
                        onRemoveDevice(targetDev)
                    },
                )
            }
            deleteAccountDialogOpen && state.serverPrefs.isAccountLoggedIn -> {
                DeleteAccountModalDialog(
                    serverAuthBusy = state.serverAuthBusy,
                    serverAuthNotice = state.serverAuthNotice,
                    onDismiss = { deleteAccountDialogOpen = false },
                    onConfirmDelete = onDeleteServerAccount,
                )
            }
            sheetDevice != null -> {
                DeviceDetailBottomSheet(
                    device = sheetDevice,
                    isConnectingThis = state.connecting && state.connectingDeviceId == sheetDevice.deviceId,
                    globalConnecting = state.connecting,
                    relayUnavailable = state.relayUnavailable,
                    deviceError = if (state.lastErrorDeviceId == sheetDevice.deviceId) state.errorMessage else "",
                    onDismiss = {
                        if (!(state.connecting && state.connectingDeviceId == sheetDevice.deviceId)) {
                            sheetDeviceId = null
                        }
                    },
                    onConnect = {
                        onClearError()
                        if (sheetDevice.canOneClickConnect) {
                            onQuickConnectDevice(sheetDevice)
                        } else {
                            manualPairDeviceId = sheetDevice.deviceId
                        }
                    },
                    onCancelConnecting = onCancelConnecting,
                    onOpenUnlockSettings = { unlockEditDeviceId = sheetDevice.deviceId },
                    onOpenDeleteConfirm = { deleteConfirmDeviceId = sheetDevice.deviceId },
                )
            }
        }
    }
}

/* ═══════════════════════ Tab 0: 我的设备 (`mHome`) ═══════════════════════ */
@Composable
private fun MobileHomeTab(
    state: HomeUiState,
    onSwitchToConnectTab: () -> Unit,
    onSearchQueryChange: (String) -> Unit,
    onOpenLogin: () -> Unit,
    onOpenNetworkSettings: () -> Unit,
    onSelectDeviceRow: (SavedDevice) -> Unit,
    onConnectDeviceAction: (SavedDevice) -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val isCompletelyEmpty = state.devices.isEmpty() && state.searchQuery.isEmpty()
    val isSearchEmpty = state.searchQuery.isNotEmpty() &&
        state.filteredAccountDevices.isEmpty() &&
        state.filteredRecentDevices.isEmpty()

    val loggedIn = state.serverPrefs.isAccountLoggedIn
    val hasServer = state.serverPrefs.hasConfiguredServer || state.hasBuiltinServer

    Column(modifier = Modifier.fillMaxSize()) {
        // .m-top
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(start = 2.dp, end = 2.dp, top = 8.dp, bottom = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = "我的设备",
                color = g.ink,
                fontSize = g.type.pageTitle,
                fontWeight = FontWeight.Bold,
                letterSpacing = (-0.6).sp,
            )
            PfIconButton(
                icon = PfIconName.PLUS,
                onClick = onSwitchToConnectTab,
                buttonSize = 42.dp,
                iconSize = 20.dp,
                glassy = true,
                contentDescription = "新建连接",
            )
        }

        // .glass.m-search
        if (!isCompletelyEmpty) {
            PfSearchBar(
                query = state.searchQuery,
                onQueryChange = onSearchQueryChange,
                placeholder = "搜索设备",
            )
        }

        // Account / Server Banner (`h-loggedout` / `h-noserver`)
        when {
            !loggedIn && hasServer -> {
                PfBanner(
                    kind = PfSemanticKind.INFO,
                    icon = PfIconName.USER,
                    text = "未登录",
                    modifier = Modifier.padding(top = 8.dp),
                    trailing = {
                        PfCtaButton(
                            text = "登录",
                            size = PfButtonSize.MINI,
                            onClick = onOpenLogin,
                        )
                    },
                )
            }
            !loggedIn && !hasServer -> {
                PfBanner(
                    kind = PfSemanticKind.WARN,
                    icon = PfIconName.GLOBE,
                    text = "未填写中转服务器",
                    modifier = Modifier.padding(top = 8.dp),
                    trailing = {
                        PfGlassButton(
                            text = "去设置",
                            size = PfButtonSize.MINI,
                            onClick = onOpenNetworkSettings,
                        )
                    },
                )
            }
        }

        // Scrollable device sections / empty states
        Column(
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
                .padding(bottom = 120.dp),
        ) {
            when {
                isSearchEmpty -> {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 10.dp)
                            .pfGlass(shape = RoundedCornerShape(g.radii.cardLg), strong = false)
                            .padding(horizontal = 24.dp, vertical = 30.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                    ) {
                        Box(
                            modifier = Modifier
                                .size(68.dp)
                                .pfGlass(shape = RoundedCornerShape(22.dp), strong = false, glowColor = g.accent),
                            contentAlignment = Alignment.Center,
                        ) {
                            PfIcon(name = PfIconName.SEARCH, tint = g.ink, size = 28.dp)
                        }
                        Spacer(Modifier.height(14.dp))
                        Text(
                            text = "无匹配设备",
                            color = g.ink,
                            fontSize = g.type.accountTitle,
                            fontWeight = FontWeight.Bold,
                        )
                        Spacer(Modifier.height(16.dp))
                        PfGlassButton(
                            text = "清除搜索",
                            fullWidth = true,
                            onClick = { onSearchQueryChange("") },
                        )
                    }
                }
                isCompletelyEmpty -> {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 10.dp)
                            .pfGlass(shape = RoundedCornerShape(g.radii.cardLg), strong = false)
                            .padding(horizontal = 24.dp, vertical = 30.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                    ) {
                        Box(
                            modifier = Modifier
                                .size(76.dp)
                                .pfGlass(shape = RoundedCornerShape(24.dp), strong = false, glowColor = g.accent),
                            contentAlignment = Alignment.Center,
                        ) {
                            PfIcon(name = PfIconName.MONITOR, tint = g.ink, size = 32.dp)
                        }
                        Spacer(Modifier.height(16.dp))
                        Text(
                            text = "暂无设备",
                            color = g.ink,
                            fontSize = g.type.emptyTitle,
                            fontWeight = FontWeight.Bold,
                        )
                        Spacer(Modifier.height(18.dp))
                        PfCtaButton(
                            text = "新建连接",
                            leadingIcon = PfIconName.PLUS,
                            fullWidth = true,
                            onClick = onSwitchToConnectTab,
                        )
                        if (!loggedIn) {
                            PfLinkButton(
                                text = "登录",
                                onClick = { if (hasServer) onOpenLogin() else onOpenNetworkSettings() },
                                modifier = Modifier.padding(top = 14.dp),
                            )
                        }
                    }
                }
                else -> {
                    if (loggedIn && state.filteredAccountDevices.isNotEmpty()) {
                        PfSectionTitle(
                            title = "我的账号",
                            count = state.filteredAccountDevices.size,
                        )
                        DeviceListGlassCard(
                            devices = state.filteredAccountDevices,
                            connecting = state.connecting,
                            connectingDeviceId = state.connectingDeviceId,
                            relayUnavailable = state.relayUnavailable,
                            onSelectRow = onSelectDeviceRow,
                            onConnectClick = onConnectDeviceAction,
                        )
                    }
                    if (state.filteredRecentDevices.isNotEmpty()) {
                        PfSectionTitle(
                            title = "最近连接",
                            count = state.filteredRecentDevices.size,
                        )
                        DeviceListGlassCard(
                            devices = state.filteredRecentDevices,
                            connecting = state.connecting,
                            connectingDeviceId = state.connectingDeviceId,
                            relayUnavailable = state.relayUnavailable,
                            onSelectRow = onSelectDeviceRow,
                            onConnectClick = onConnectDeviceAction,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun DeviceListGlassCard(
    devices: List<SavedDevice>,
    connecting: Boolean,
    connectingDeviceId: String,
    relayUnavailable: Boolean,
    onSelectRow: (SavedDevice) -> Unit,
    onConnectClick: (SavedDevice) -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .pfGlass(shape = RoundedCornerShape(g.radii.card), strong = false)
            .padding(vertical = 4.dp),
    ) {
        devices.forEachIndexed { idx, device ->
            if (idx > 0) {
                PfHairline(startIndent = 64.dp, endIndent = 14.dp)
            }
            MobileDeviceRow(
                device = device,
                isConnectingThis = connecting && connectingDeviceId == device.deviceId,
                globalConnecting = connecting,
                relayUnavailable = relayUnavailable,
                onSelectRow = { onSelectRow(device) },
                onConnectClick = { onConnectClick(device) },
            )
        }
    }
}

@Composable
private fun MobileDeviceRow(
    device: SavedDevice,
    isConnectingThis: Boolean,
    globalConnecting: Boolean,
    relayUnavailable: Boolean,
    onSelectRow: () -> Unit,
    onConnectClick: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val rowDisabled = (globalConnecting && !isConnectingThis) || (relayUnavailable && device.sameAccount)
    val subLine = remember(device.sameAccount, device.online, device.lastConnectedEpochMs) {
        formatDeviceStatusLine(device)
    }

    Row(
        modifier = Modifier
            .fillMaxWidth()
            .alpha(if (rowDisabled) 0.45f else 1f)
            .clickable(enabled = !globalConnecting, onClick = onSelectRow)
            .padding(horizontal = 14.dp, vertical = 11.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        PfDeviceGlyph(
            platform = device.platform,
            boxSize = 38.dp,
            cornerRadius = 12.dp,
            iconSize = 17.dp,
            sameAccount = device.sameAccount,
            online = device.online,
        )
        Column(
            modifier = Modifier.weight(1f),
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            Text(
                text = device.hostName.ifBlank { "远程设备" },
                color = g.ink,
                fontSize = g.type.rowTitle,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Text(
                text = device.formattedId,
                style = TextStyle(
                    color = g.muted,
                    fontSize = g.type.label,
                ).tabular(),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Text(
                text = subLine,
                style = TextStyle(
                    color = if (device.sameAccount && device.online) g.ok else g.faint,
                    fontSize = g.type.caption,
                ).tabular(),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }

        when {
            isConnectingThis -> {
                PfSpinner(color = g.accent, size = 18.dp)
            }
            device.sameAccount -> {
                if (device.online) {
                    PfCtaButton(
                        text = "连接",
                        size = PfButtonSize.MINI,
                        enabled = !globalConnecting && !relayUnavailable,
                        onClick = onConnectClick,
                    )
                } else {
                    Text(
                        text = "离线",
                        color = g.faint,
                        fontSize = g.type.label,
                    )
                }
            }
            else -> {
                PfGlassButton(
                    text = "连接",
                    size = PfButtonSize.MINI,
                    enabled = !globalConnecting,
                    onClick = onConnectClick,
                )
            }
        }
    }
}

/* ═══════════════════════ Tab 1: 新建连接 (`mConnect`) ═══════════════════════ */
@Composable
private fun MobileConnectTab(
    state: HomeUiState,
    onConnect: (target: String, accessCode: String, serverMode: Boolean, certFingerprint: String) -> Unit,
    onOpenLogin: () -> Unit,
    onOpenNetworkSettings: () -> Unit,
    onClearError: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val loggedIn = state.serverPrefs.isAccountLoggedIn
    val hasServer = state.serverPrefs.hasConfiguredServer || state.hasBuiltinServer

    var userPickedIpMode by remember(loggedIn, state.serverPrefs.serverMode) {
        mutableStateOf(if (loggedIn) !state.serverPrefs.serverMode else !hasServer)
    }
    val effectiveIpMode = state.relayUnavailable || userPickedIpMode

    var targetInput by remember { mutableStateOf("") }
    var codeInput by remember { mutableStateOf("") }
    var showCode by remember { mutableStateOf(false) }

    val codeVisualTransformation = remember { ControlCodeVisualTransformation() }
    val cleanControlId = remember(targetInput, effectiveIpMode) {
        if (!effectiveIpMode) DeviceHistoryLogic.normalizeDeviceId(targetInput) else ""
    }
    val matchedSameAccountDevice = remember(cleanControlId, state.devices, loggedIn, effectiveIpMode) {
        if (!effectiveIpMode && loggedIn && DeviceHistoryLogic.isValidDeviceId(cleanControlId)) {
            state.devices.firstOrNull {
                it.sameAccount && it.unsealedOwnerSecret.isNotEmpty() && it.deviceId == cleanControlId
            }
        } else {
            null
        }
    }

    val targetReady = if (!effectiveIpMode) {
        DeviceHistoryLogic.isValidDeviceId(cleanControlId) && loggedIn
    } else {
        targetInput.trim().isNotEmpty()
    }
    val codeReady = DeviceHistoryLogic.isValidAccessCode(codeInput) ||
        (!effectiveIpMode && codeInput.isEmpty() && matchedSameAccountDevice != null)
    val canSubmit = !state.connecting && targetReady && codeReady

    val triggerConnect = {
        if (canSubmit) {
            val cleanTarget = if (!effectiveIpMode) cleanControlId else targetInput.trim()
            val effectiveCode = if (!effectiveIpMode && codeInput.isEmpty() && matchedSameAccountDevice != null) {
                matchedSameAccountDevice.unsealedOwnerSecret
            } else {
                codeInput.uppercase(Locale.ROOT)
            }
            val effectiveFp = if (!effectiveIpMode && codeInput.isEmpty() && matchedSameAccountDevice != null) {
                matchedSameAccountDevice.certFingerprint
            } else {
                ""
            }
            onConnect(cleanTarget, effectiveCode, !effectiveIpMode, effectiveFp)
        }
    }

    val hasFormError = state.errorMessage.isNotEmpty()
    val badPairField = hasFormError && state.lastErrorCategory == "auth_failed"
    val badTargetField = hasFormError && !badPairField

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(bottom = 120.dp),
    ) {
        // .m-top
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(start = 2.dp, end = 2.dp, top = 8.dp, bottom = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = "新建连接",
                color = g.ink,
                fontSize = g.type.pageTitle,
                fontWeight = FontWeight.Bold,
                letterSpacing = (-0.6).sp,
            )
        }

        // .glass form card (--r: 28dp, padding: 22dp)
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .pfGlass(shape = RoundedCornerShape(g.radii.cardLg), strong = false)
                .padding(22.dp),
        ) {
            if (state.relayUnavailable) {
                PfChip(
                    text = "仅 IP 直连",
                    kind = PfSemanticKind.WARN,
                    showDot = true,
                )
                Spacer(Modifier.height(14.dp))
                PfBanner(
                    kind = PfSemanticKind.WARN,
                    icon = PfIconName.WARN,
                    text = "中转服务器不可用，仅支持 IP 直连",
                )
                Spacer(Modifier.height(14.dp))
            } else {
                PfSegmentedControl(
                    options = listOf("控制码", "IP 直连"),
                    selectedIndex = if (effectiveIpMode) 1 else 0,
                    modifier = Modifier.fillMaxWidth(),
                    onSelect = { idx ->
                        val nextIp = (idx == 1)
                        if (userPickedIpMode != nextIp) {
                            userPickedIpMode = nextIp
                            targetInput = ""
                            onClearError()
                        }
                    },
                )
                Spacer(Modifier.height(16.dp))
            }

            // Field 1: 伙伴的控制码 / 伙伴的 IP 地址
            PfFieldLabel(
                label = if (effectiveIpMode) "伙伴的 IP 地址" else "伙伴的控制码",
                trailing = if (!effectiveIpMode && !loggedIn) {
                    {
                        if (hasServer) {
                            PfLinkButton(text = "登录", onClick = onOpenLogin)
                        } else {
                            PfLinkButton(text = "去设置", onClick = onOpenNetworkSettings)
                        }
                    }
                } else {
                    null
                },
            )
            PfInput(
                value = targetInput,
                onValueChange = { raw ->
                    onClearError()
                    targetInput = if (!effectiveIpMode) {
                        raw.filter(Char::isDigit).take(32)
                    } else {
                        raw.trim()
                    }
                },
                placeholder = if (effectiveIpMode) "192.168.1.10" else "输入 9 位控制码",
                leadingIcon = PfIconName.MONITOR,
                isError = badTargetField,
                enabled = !state.connecting,
                tabularNums = true,
                visualTransformation = if (!effectiveIpMode) codeVisualTransformation else null,
                keyboardOptions = KeyboardOptions(
                    keyboardType = if (!effectiveIpMode) KeyboardType.Number else KeyboardType.Uri,
                    imeAction = ImeAction.Next,
                ),
                modifier = Modifier.fillMaxWidth(),
            )

            Spacer(Modifier.height(14.dp))

            // Field 2: 伙伴的配对码
            PfFieldLabel(label = "伙伴的配对码")
            PfInput(
                value = codeInput,
                onValueChange = { raw ->
                    onClearError()
                    codeInput = raw
                        .filter { it in '0'..'9' || it in 'a'..'z' || it in 'A'..'Z' }
                        .uppercase(Locale.ROOT)
                        .take(8)
                },
                placeholder = "8 位配对码",
                leadingIcon = PfIconName.KEY,
                isPassword = true,
                passwordVisible = showCode,
                onTogglePasswordVisible = { showCode = !showCode },
                isError = badPairField,
                enabled = !state.connecting,
                tabularNums = true,
                keyboardOptions = KeyboardOptions(
                    keyboardType = KeyboardType.Ascii,
                    imeAction = ImeAction.Done,
                ),
                keyboardActions = KeyboardActions(onDone = { triggerConnect() }),
                modifier = Modifier.fillMaxWidth(),
            )
            if (!effectiveIpMode && loggedIn) {
                Text(
                    text = "同账号设备可留空",
                    color = g.faint,
                    fontSize = g.type.label,
                    modifier = Modifier.padding(start = 4.dp, top = 6.dp),
                )
            }

            if (hasFormError) {
                Spacer(Modifier.height(14.dp))
                PfBanner(
                    kind = PfSemanticKind.ERR,
                    icon = PfIconName.ALERT,
                    text = state.errorMessage,
                )
            }

            Spacer(Modifier.height(18.dp))
            PfCtaButton(
                text = if (state.connecting) "正在连接…" else "连接",
                fullWidth = true,
                busy = state.connecting,
                enabled = canSubmit,
                onClick = triggerConnect,
            )
        }
    }
}

/* ═══════════════════════ 设备详情底部抽屉 (`mSheet`) ═══════════════════════ */
@Composable
private fun DeviceDetailBottomSheet(
    device: SavedDevice,
    isConnectingThis: Boolean,
    globalConnecting: Boolean,
    relayUnavailable: Boolean,
    deviceError: String,
    onDismiss: () -> Unit,
    onConnect: () -> Unit,
    onCancelConnecting: () -> Unit,
    onOpenUnlockSettings: () -> Unit,
    onOpenDeleteConfirm: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val isOffline = device.sameAccount && !device.online
    val statusLine = remember(device.sameAccount, device.online, device.lastConnectedEpochMs) {
        formatDeviceStatusLine(device)
    }

    PfBottomSheet(
        onDismiss = onDismiss,
        dismissEnabled = !isConnectingThis,
    ) {
        PfDeviceGlyph(
            platform = device.platform,
            boxSize = 84.dp,
            cornerRadius = 27.dp,
            iconSize = 36.dp,
            glassSurface = true,
            connectingRing = isConnectingThis,
            modifier = Modifier
                .align(Alignment.CenterHorizontally)
                .padding(top = 6.dp, bottom = 14.dp)
                .alpha(if (isOffline && !isConnectingThis) 0.72f else 1f),
        )

        Text(
            text = device.hostName.ifBlank { "远程设备" },
            color = g.ink,
            fontSize = g.type.sheetTitle,
            fontWeight = FontWeight.Bold,
            textAlign = TextAlign.Center,
            modifier = Modifier.fillMaxWidth(),
        )
        Text(
            text = device.formattedId,
            style = TextStyle(
                color = g.muted,
                fontSize = g.type.body,
                textAlign = TextAlign.Center,
            ).tabular(),
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 4.dp, bottom = 12.dp),
        )

        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.Center,
        ) {
            if (device.sameAccount) {
                PfChip(
                    text = if (device.online) "在线" else "离线",
                    kind = if (device.online) PfSemanticKind.OK else PfSemanticKind.NEUTRAL,
                    showDot = true,
                )
            } else {
                PfChip(
                    text = statusLine,
                    kind = PfSemanticKind.NEUTRAL,
                )
            }
        }

        if (isConnectingThis) {
            Text(
                text = "正在连接…",
                color = g.muted,
                fontSize = g.type.rowTitle,
                textAlign = TextAlign.Center,
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = 18.dp),
            )
            PfGlassButton(
                text = "取消",
                fullWidth = true,
                onClick = onCancelConnecting,
                modifier = Modifier.padding(top = 18.dp),
            )
        } else {
            if (deviceError.isNotEmpty()) {
                PfBanner(
                    kind = PfSemanticKind.ERR,
                    icon = PfIconName.ALERT,
                    text = deviceError,
                    modifier = Modifier.padding(top = 16.dp),
                )
            }

            PfCtaButton(
                text = "连接",
                leadingIcon = PfIconName.PLAY,
                fullWidth = true,
                enabled = !isOffline && !globalConnecting && !(relayUnavailable && device.sameAccount),
                onClick = onConnect,
                modifier = Modifier.padding(top = 20.dp),
            )

            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = 14.dp)
                    .pfGlass(shape = RoundedCornerShape(g.radii.cardSm), strong = false)
                    .padding(vertical = 4.dp),
            ) {
                val unlockLabel = when {
                    device.hasUnlockSecret && device.autoUnlock -> "自动解锁"
                    device.hasUnlockSecret -> "已保存"
                    else -> "未设置"
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clickable(onClick = onOpenUnlockSettings)
                        .padding(horizontal = 14.dp, vertical = 12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    PfIcon(name = PfIconName.KEY, tint = g.muted, size = 18.dp)
                    Text(
                        text = "解锁密码",
                        color = g.ink,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.Medium,
                        modifier = Modifier.weight(1f),
                    )
                    Text(
                        text = unlockLabel,
                        color = g.faint,
                        fontSize = g.type.label,
                    )
                    PfIcon(name = PfIconName.CHEV, tint = g.faint, size = 15.dp)
                }

                PfHairline(startIndent = 46.dp, endIndent = 14.dp)

                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clickable(onClick = onOpenDeleteConfirm)
                        .padding(horizontal = 14.dp, vertical = 12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    PfIcon(name = PfIconName.TRASH, tint = g.err, size = 18.dp)
                    Text(
                        text = if (device.sameAccount) "解绑并移除设备" else "删除设备",
                        color = g.err,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.Medium,
                        modifier = Modifier.weight(1f),
                    )
                }
            }
        }
    }
}

/* ═══════════════════════ 解锁密码弹窗 (`d-unlock`) ═══════════════════════ */
@Composable
private fun DeviceUnlockModalDialog(
    device: SavedDevice,
    onDismiss: () -> Unit,
    onSave: (plainSecret: String, unlockKind: String, autoUnlock: Boolean) -> Unit,
    onClear: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    var kind by remember(device.deviceId) { mutableStateOf(device.unlockKind.ifBlank { "password" }) }
    var secretInput by remember(device.deviceId) { mutableStateOf("") }
    var showSecret by remember(device.deviceId) { mutableStateOf(false) }
    var autoUnlock by remember(device.deviceId) { mutableStateOf(device.autoUnlock) }
    var errMsg by remember(device.deviceId) { mutableStateOf("") }

    PfModalDialog(
        title = "解锁密码 · ${device.hostName.ifBlank { device.formattedId }}",
        subtitle = "密码仅加密保存在本机。",
        onDismiss = onDismiss,
        centered = false,
        actions = {
            if (device.hasUnlockSecret) {
                PfGlassButton(
                    text = "清除",
                    size = PfButtonSize.SMALL,
                    danger = true,
                    onClick = onClear,
                )
                Spacer(Modifier.weight(1f))
            }
            PfGlassButton(
                text = "取消",
                size = PfButtonSize.SMALL,
                onClick = onDismiss,
            )
            PfCtaButton(
                text = "保存",
                size = PfButtonSize.SMALL,
                onClick = {
                    if (secretInput.isEmpty() && !device.hasUnlockSecret) {
                        errMsg = "请输入密码"
                        return@PfCtaButton
                    }
                    if (secretInput.isNotEmpty() && !DeviceHistoryLogic.isValidUnlockSecret(secretInput)) {
                        errMsg = "密码格式无效或长度超出上限"
                        return@PfCtaButton
                    }
                    onSave(secretInput, kind, autoUnlock)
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
            value = secretInput,
            onValueChange = {
                secretInput = it.take(256)
                errMsg = ""
            },
            placeholder = if (device.hasUnlockSecret) "已保存，留空不修改" else "远端电脑的登录密码",
            leadingIcon = PfIconName.LOCK,
            isPassword = true,
            passwordVisible = showSecret,
            onTogglePasswordVisible = { showSecret = !showSecret },
            isError = errMsg.isNotEmpty(),
            modifier = Modifier.fillMaxWidth(),
        )
        if (errMsg.isNotEmpty()) {
            Text(
                text = errMsg,
                color = g.err,
                fontSize = g.type.label,
                modifier = Modifier.padding(start = 4.dp, top = 6.dp),
            )
        }
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 14.dp, start = 2.dp, end = 2.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = "锁屏时自动解锁",
                color = g.ink,
                fontSize = g.type.rowTitle,
                fontWeight = FontWeight.SemiBold,
            )
            PfSwitch(
                checked = autoUnlock,
                onCheckedChange = { autoUnlock = it },
            )
        }
    }
}

/* ═══════════════════════ 删除/解绑设备弹窗 (`d-delete`) ═══════════════════════ */
@Composable
private fun DeleteDeviceModalDialog(
    device: SavedDevice,
    onDismiss: () -> Unit,
    onConfirmDelete: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    PfModalDialog(
        title = if (device.sameAccount) "解绑并移除设备" else "删除设备",
        subtitle = if (device.sameAccount) "将从当前账号解绑并移除该设备。" else "将清除该设备的连接记录和配对码。",
        onDismiss = onDismiss,
        centered = false,
        actions = {
            PfGlassButton(
                text = "取消",
                size = PfButtonSize.SMALL,
                onClick = onDismiss,
            )
            PfCtaButton(
                text = "删除",
                size = PfButtonSize.SMALL,
                danger = true,
                onClick = onConfirmDelete,
            )
        },
    ) {
        DevicePreviewInsetCard(
            device = device,
            modifier = Modifier.padding(top = 14.dp),
        )
    }
}

/* ═══════════════════════ 配对码已失效弹窗 (`h-pair-expired`) ═══════════════════════ */
@Composable
private fun PairExpiredModalDialog(
    device: SavedDevice,
    isExpired: Boolean,
    onDismiss: () -> Unit,
    onSubmitCode: (String) -> Unit,
) {
    var newCode by remember(device.deviceId) { mutableStateOf("") }
    var showCode by remember(device.deviceId) { mutableStateOf(false) }
    val valid = DeviceHistoryLogic.isValidAccessCode(newCode)

    PfModalDialog(
        title = if (isExpired) "配对码已失效" else "输入配对码",
        subtitle = "请重新输入。",
        onDismiss = onDismiss,
        centered = false,
        actions = {
            PfGlassButton(
                text = "取消",
                size = PfButtonSize.SMALL,
                onClick = onDismiss,
            )
            PfCtaButton(
                text = "连接",
                size = PfButtonSize.SMALL,
                enabled = valid,
                onClick = { onSubmitCode(newCode.uppercase(Locale.ROOT)) },
            )
        },
    ) {
        DevicePreviewInsetCard(
            device = device,
            modifier = Modifier.padding(top = 14.dp, bottom = 12.dp),
        )
        PfInput(
            value = newCode,
            onValueChange = { raw ->
                newCode = raw
                    .filter { it in '0'..'9' || it in 'a'..'z' || it in 'A'..'Z' }
                    .uppercase(Locale.ROOT)
                    .take(8)
            },
            placeholder = "8 位配对码",
            leadingIcon = PfIconName.KEY,
            isPassword = true,
            passwordVisible = showCode,
            onTogglePasswordVisible = { showCode = !showCode },
            tabularNums = true,
            keyboardOptions = KeyboardOptions(
                keyboardType = KeyboardType.Ascii,
                imeAction = ImeAction.Done,
            ),
            keyboardActions = KeyboardActions(
                onDone = {
                    if (valid) onSubmitCode(newCode.uppercase(Locale.ROOT))
                },
            ),
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

@Composable
private fun DevicePreviewInsetCard(
    device: SavedDevice,
    modifier: Modifier = Modifier,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = modifier
            .fillMaxWidth()
            .pfInset(shape = RoundedCornerShape(g.radii.banner))
            .padding(horizontal = 14.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        PfDeviceGlyph(
            platform = device.platform,
            boxSize = 38.dp,
            cornerRadius = 12.dp,
            iconSize = 18.dp,
        )
        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(
                text = device.hostName.ifBlank { "远程设备" },
                color = g.ink,
                fontSize = g.type.rowTitle,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Text(
                text = device.formattedId,
                style = TextStyle(
                    color = g.muted,
                    fontSize = g.type.label,
                ).tabular(),
                maxLines = 1,
            )
        }
    }
}

/* ═══════════════════════ 登录/注册底部抽屉 (`mLogin`) ═══════════════════════ */
@Composable
fun ServerAuthBottomSheet(
    initialMode: String,
    state: HomeUiState,
    onDismiss: () -> Unit,
    onLogin: (serverInput: String, username: String, password: String) -> Unit,
    onRegister: (serverInput: String, email: String, password: String, inviteCode: String, emailCode: String) -> Unit,
    onSendEmailCode: (serverInput: String, email: String, inviteCode: String) -> Unit,
    onProbePublicInfo: (serverInput: String) -> Unit,
    onClearNotice: () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    val context = LocalContext.current
    var authMode by remember(initialMode) { mutableStateOf(if (initialMode == "register") "register" else "login") }
    val configuredAddr = state.serverPrefs.displayServerAddress.trim()
    var username by remember { mutableStateOf(state.serverPrefs.accountUsername) }
    var emailCode by remember { mutableStateOf("") }
    var password by remember { mutableStateOf("") }
    var inviteCode by remember { mutableStateOf("") }
    var passwordVisible by remember { mutableStateOf(false) }
    var localError by remember { mutableStateOf("") }
    var errField by remember { mutableStateOf("") }

    val parsedAddr = remember(configuredAddr) { ServerBundleParser.parseBundle(configuredAddr) }
    val currentNormalizedAddr = if (parsedAddr.ok && parsedAddr.normalizedAddress.isNotEmpty()) {
        parsedAddr.normalizedAddress
    } else {
        configuredAddr
    }
    val probedMatch = currentNormalizedAddr.isNotEmpty() && currentNormalizedAddr == state.probedServerAddress
    val activeRegMode = if (probedMatch && state.probedServerRegMode.isNotEmpty()) state.probedServerRegMode else "invite_only"
    val activeEmailVerify = probedMatch && state.probedEmailVerify
    val isReg = authMode == "register"
    val regClosed = isReg && activeRegMode == "closed"
    val needInvite = isReg && !regClosed && activeRegMode == "invite_only"
    val webUrl = remember(configuredAddr) { PlayfastClientNative.buildServerWebPortalUrlStr(configuredAddr) }
    val formDisabled = regClosed || state.serverProbeBusy || state.serverAuthBusy

    LaunchedEffect(configuredAddr) {
        if (configuredAddr.isNotEmpty()) {
            onProbePublicInfo(configuredAddr)
        }
    }

    LaunchedEffect(state.serverPrefs.isAccountLoggedIn, state.serverAuthBusy) {
        if (state.serverPrefs.isAccountLoggedIn && !state.serverAuthBusy) {
            onDismiss()
        }
    }

    val requestCode = {
        if (!state.emailCodeSending && state.emailCodeCooldown <= 0 && !state.serverAuthBusy && !state.serverProbeBusy) {
            localError = ""
            errField = ""
            onClearNotice()
            val mail = username.trim()
            if (!mail.contains('@') || !mail.contains('.')) {
                localError = "请输入有效的邮箱地址"
                errField = "mail"
            } else {
                onSendEmailCode(configuredAddr, mail, inviteCode.trim())
            }
        }
    }

    val submitAuth = {
        if (!formDisabled) {
            val u = username.trim()
            val inv = inviteCode.trim()
            val code = emailCode.trim()
            when {
                configuredAddr.isEmpty() -> {
                    localError = "请先在网络设置中填写中转服务器"
                    errField = ""
                }
                isReg -> {
                    when {
                        !u.contains('@') || !u.contains('.') -> {
                            localError = "请输入有效的邮箱地址"
                            errField = "mail"
                        }
                        activeEmailVerify && code.length != 6 -> {
                            localError = "请输入 6 位验证码"
                            errField = "code"
                        }
                        password.length < 8 -> {
                            localError = "密码至少 8 位"
                            errField = "pw"
                        }
                        needInvite && inv.isEmpty() -> {
                            localError = "请输入邀请码"
                            errField = "invite"
                        }
                        else -> {
                            localError = ""
                            errField = ""
                            onClearNotice()
                            onRegister(configuredAddr, u, password, inv, code)
                        }
                    }
                }
                else -> {
                    when {
                        u.length < 3 -> {
                            localError = "请输入有效的邮箱地址"
                            errField = "mail"
                        }
                        password.length < 8 -> {
                            localError = "密码至少 8 位"
                            errField = "pw"
                        }
                        else -> {
                            localError = ""
                            errField = ""
                            onClearNotice()
                            onLogin(configuredAddr, u, password)
                        }
                    }
                }
            }
        }
    }

    PfBottomSheet(
        onDismiss = { if (!state.serverAuthBusy && !state.serverProbeBusy) onDismiss() },
        dismissEnabled = !state.serverAuthBusy && !state.serverProbeBusy,
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = if (isReg) "注册账号" else "登录账号",
                color = g.ink,
                fontSize = g.type.subPageTitle,
                fontWeight = FontWeight.Bold,
            )
            PfIconButton(
                icon = PfIconName.X,
                onClick = onDismiss,
                buttonSize = 34.dp,
                iconSize = 18.dp,
                enabled = !state.serverAuthBusy && !state.serverProbeBusy,
                contentDescription = "关闭",
            )
        }

        if (configuredAddr.isNotEmpty()) {
            Row(
                modifier = Modifier.padding(top = 6.dp, bottom = 18.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                if (state.serverProbeBusy) {
                    PfSpinner(size = 14.dp)
                } else {
                    PfStatusDot(kind = PfSemanticKind.OK)
                }
                Text(
                    text = configuredAddr + if (state.serverProbeBusy) " · 正在连接…" else "",
                    color = g.muted,
                    fontSize = g.type.meta,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        } else {
            Spacer(Modifier.height(14.dp))
        }

        if (regClosed) {
            PfBanner(
                kind = PfSemanticKind.WARN,
                icon = PfIconName.WARN,
                text = "当前服务器已关闭注册",
            )
            Spacer(Modifier.height(14.dp))
        }

        PfFieldLabel(label = "邮箱")
        PfInput(
            value = username,
            onValueChange = {
                username = it
                localError = ""
                errField = ""
            },
            placeholder = "name@example.com",
            leadingIcon = PfIconName.MAIL,
            enabled = !formDisabled,
            isError = errField == "mail",
            keyboardOptions = KeyboardOptions(
                keyboardType = KeyboardType.Email,
                imeAction = ImeAction.Next,
            ),
            modifier = Modifier.fillMaxWidth(),
        )

        if (isReg && !regClosed && activeEmailVerify) {
            Spacer(Modifier.height(13.dp))
            PfFieldLabel(label = "邮箱验证码")
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                PfInput(
                    value = emailCode,
                    onValueChange = { raw ->
                        emailCode = raw.filter(Char::isDigit).take(6)
                        localError = ""
                        errField = ""
                    },
                    placeholder = "6 位验证码",
                    enabled = !formDisabled,
                    isError = errField == "code",
                    tabularNums = true,
                    keyboardOptions = KeyboardOptions(
                        keyboardType = KeyboardType.Number,
                        imeAction = ImeAction.Next,
                    ),
                    modifier = Modifier.weight(1f),
                )
                val canSend = !formDisabled && !state.emailCodeSending && state.emailCodeCooldown <= 0
                val codeBtnLabel = when {
                    state.emailCodeSending -> "发送中…"
                    state.emailCodeCooldown > 0 -> "${state.emailCodeCooldown}s"
                    else -> "获取验证码"
                }
                PfGlassButton(
                    text = codeBtnLabel,
                    size = PfButtonSize.SMALL,
                    busy = state.emailCodeSending,
                    enabled = canSend,
                    tabularText = state.emailCodeCooldown > 0,
                    onClick = requestCode,
                    modifier = Modifier
                        .height(46.dp)
                        .widthIn(min = 108.dp),
                )
            }
        }

        Spacer(Modifier.height(13.dp))
        PfFieldLabel(label = "密码")
        PfInput(
            value = password,
            onValueChange = {
                password = it
                localError = ""
                errField = ""
            },
            placeholder = "至少 8 位密码",
            leadingIcon = PfIconName.LOCK,
            isPassword = true,
            passwordVisible = passwordVisible,
            onTogglePasswordVisible = { passwordVisible = !passwordVisible },
            enabled = !formDisabled,
            isError = errField == "pw",
            keyboardOptions = KeyboardOptions(
                keyboardType = KeyboardType.Password,
                imeAction = if (needInvite) ImeAction.Next else ImeAction.Done,
            ),
            keyboardActions = KeyboardActions(onDone = { submitAuth() }),
            modifier = Modifier.fillMaxWidth(),
        )

        if (needInvite) {
            Spacer(Modifier.height(13.dp))
            PfFieldLabel(label = "邀请码")
            PfInput(
                value = inviteCode,
                onValueChange = {
                    inviteCode = it.uppercase(Locale.ROOT)
                    localError = ""
                    errField = ""
                },
                placeholder = "请输入邀请码",
                enabled = !formDisabled,
                isError = errField == "invite",
                tabularNums = true,
                keyboardOptions = KeyboardOptions(
                    keyboardType = KeyboardType.Ascii,
                    imeAction = ImeAction.Done,
                ),
                keyboardActions = KeyboardActions(onDone = { submitAuth() }),
                modifier = Modifier.fillMaxWidth(),
            )
        }

        val feedback = when {
            regClosed -> ""
            localError.isNotEmpty() -> localError
            state.serverAuthNotice.isNotEmpty() -> state.serverAuthNotice
            state.serverProbeError.isNotEmpty() -> state.serverProbeError
            state.emailCodeNotice.isNotEmpty() -> state.emailCodeNotice
            else -> ""
        }
        if (feedback.isNotEmpty()) {
            val isErr = localError.isNotEmpty() || state.serverAuthError || state.serverProbeError.isNotEmpty()
            Text(
                text = feedback,
                color = if (isErr) g.err else g.ok,
                fontSize = g.type.label,
                modifier = Modifier.padding(start = 4.dp, top = 10.dp),
            )
        }

        Spacer(Modifier.height(16.dp))
        val ctaLabel = when {
            state.serverAuthBusy -> "正在连接…"
            state.serverProbeBusy -> "正在检测…"
            isReg -> "注册"
            else -> "登录"
        }
        PfCtaButton(
            text = ctaLabel,
            fullWidth = true,
            busy = state.serverAuthBusy || state.serverProbeBusy,
            enabled = !formDisabled,
            onClick = submitAuth,
        )

        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 16.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            PfLinkButton(
                text = if (isReg) "已有账号？返回登录" else "还没有账号？去注册",
                enabled = !state.serverAuthBusy,
                onClick = {
                    val nextMode = if (isReg) "login" else "register"
                    authMode = nextMode
                    localError = ""
                    errField = ""
                    onClearNotice()
                    if (nextMode == "register" && configuredAddr.isNotEmpty()) {
                        onProbePublicInfo(configuredAddr)
                    }
                },
            )
            if (webUrl.isNotEmpty()) {
                PfLinkButton(
                    text = "打开网页",
                    muted = true,
                    trailingIcon = PfIconName.EXT,
                    enabled = !state.serverAuthBusy,
                    onClick = {
                        runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(webUrl))) }
                    },
                )
            }
        }
    }
}

private fun formatDeviceStatusLine(device: SavedDevice): String {
    if (device.sameAccount) {
        return if (device.online) "在线" else "离线"
    }
    val timeText = if (device.lastConnectedEpochMs <= 0L) {
        "—"
    } else {
        SimpleDateFormat("MM-dd HH:mm", Locale.getDefault()).format(Date(device.lastConnectedEpochMs))
    }
    return "上次连接 $timeText"
}
