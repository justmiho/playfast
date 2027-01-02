package com.playfast.android.ui.session

import android.app.Application
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.view.Surface
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.playfast.android.BuildConfig
import com.playfast.android.agent.AgentProtocolReducer
import com.playfast.android.agent.AgentSideEffect
import com.playfast.android.agent.AgentUiState
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AgentSettingsLogic
import com.playfast.android.data.AgentSettingsRepository
import com.playfast.android.data.AppUpdateClient
import com.playfast.android.data.AppUpdateLogic
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.DeviceHistoryRepository
import com.playfast.android.data.ManifestCheckResult
import com.playfast.android.data.SavedDevice
import com.playfast.android.data.ServerBundleParser
import com.playfast.android.data.ServerPreferencesRepository
import java.io.File
import java.util.concurrent.CancellationException
import java.util.concurrent.atomic.AtomicBoolean
import com.playfast.android.nativebridge.CodecProber
import com.playfast.android.nativebridge.DisplayItem
import com.playfast.android.nativebridge.DisplayModeItem
import com.playfast.android.nativebridge.HardwareCodecReport
import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.nativebridge.PlayfastNative
import com.playfast.android.nativebridge.ServerAccountDeviceItem
import com.playfast.android.nativebridge.SessionStatsSnapshot
import com.playfast.android.ui.agent.AgentSettingsSaveRequest
import com.playfast.android.ui.home.HomeUiState
import org.json.JSONObject
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.withContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

internal fun pickBestMatchingDisplayMode(
    modes: List<DisplayModeItem>,
    targetW: Int,
    targetH: Int,
): DisplayModeItem? {
    if (modes.isEmpty() || targetW <= 0 || targetH <= 0) return null
    modes.firstOrNull { it.width == targetW && it.height == targetH }?.let { return it }
    val targetAspect = targetW.toDouble() / targetH.toDouble()
    val targetArea = targetW.toLong() * targetH.toLong()
    return modes.minWithOrNull(
        compareBy<DisplayModeItem> { mode ->
            val aspect = mode.width.toDouble() / mode.height.coerceAtLeast(1).toDouble()
            val diff = kotlin.math.abs(aspect - targetAspect)
            if (diff < 0.035) 0.0 else diff
        }.thenBy { mode ->
            val area = mode.width.toLong() * mode.height.toLong()
            kotlin.math.abs(area - targetArea)
        },
    )
}

data class SessionUiState(
    val active: Boolean = false,
    val targetLabel: String = "",
    val connectionStage: String = "idle",
    val inputBlockText: String = "",
    val stats: SessionStatsSnapshot = SessionStatsSnapshot(),
    val touchMode: TouchMode = TouchMode.TOUCHPAD,
    val viewport: ViewportTransform = ViewportTransform(),
    val muted: Boolean = false,
    val displays: List<DisplayItem> = emptyList(),
    val activeDisplayIndex: Int = 0,
    val resolutionMode: String = "native",
    val bitrateMode: String = "auto",
    val bitrateKbps: Int = 20000,
    val displayModes: List<DisplayModeItem> = emptyList(),
    val displayModeModified: Boolean = false,
    val originalPhysicalWidth: Int = 0,
    val originalPhysicalHeight: Int = 0,
    val localScreenWidth: Int = 0,
    val localScreenHeight: Int = 0,
    val hasUnlockSecret: Boolean = false,
    val unlockKind: String = "password",
    val autoUnlockEnabled: Boolean = true,
    val unlockBusy: Boolean = false,
    val unlockStatusText: String = "",
    val unlockError: Boolean = false,
    val stickyCtrl: Boolean = false,
    val stickyAlt: Boolean = false,
    val stickyShift: Boolean = false,
    val stickyWin: Boolean = false,
    val cursorVisible: Boolean = false,
    val cursorX: Float = 960f,
    val cursorY: Float = 540f,
    val networkNotice: String = "",
    val networkNoticeKind: String = "info",
    val agentState: AgentUiState = AgentUiState(),
    val agentSettings: AgentSettings = AgentSettings(),
    val lastUserUtterance: String = "",
    val nowMs: Long = 0L,
    val hasWindowFocus: Boolean = true,
    val localInputCaptured: Boolean = false,
    val statusToast: String = "",
    val statusToastKind: String = "ok",
    val isServerMode: Boolean = false,
    val activeForceRelay: Boolean = false,
    val connectionSwitching: Boolean = false,
    val connectionSwitchTarget: Int = SessionStatsSnapshot.CONN_NONE,
)

/**
 * 托管 pf_session 生命周期：
 * 横竖屏旋转与切后台复制 2FA 验证码期间绝不销毁会话，仅热换绑 ANativeWindow*。
 */
class MainSessionViewModel(app: Application) : AndroidViewModel(app) {
    private val historyRepo = DeviceHistoryRepository(app)
    private val prefsRepo = ServerPreferencesRepository(app)
    private val agentSettingsRepo = AgentSettingsRepository(app)
    private val clipboardManager = app.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
    private val connectivityManager = app.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
    private val echoFilter = ClipboardEchoFilter()
    private val agentLock = Any()
    private val agentReducer = AgentProtocolReducer(
        configProvider = {
            val snapshot = agentSettingsRepo.load()
            agentSettingsRepo.buildHydratedPayload(snapshot) to snapshot.deviceTarget
        },
    )
    val cursorBitmapCache = CursorBitmapCache()

    private val codecReport: HardwareCodecReport = runCatching { CodecProber.probeAndRegister() }.getOrDefault(HardwareCodecReport())
    private val appVersion: String = BuildConfig.VERSION_NAME.ifBlank {
        runCatching { PlayfastNative.nativeVersionString() }.getOrDefault("0.1.1")
    }
    private val updatesDir: File = File(app.cacheDir, "updates")
    private var appUpdateCancelFlag: AtomicBoolean? = null
    private val hasBuiltinServer: Boolean = runCatching { PlayfastNative.nativeHasBuiltinServer() }.getOrDefault(false)
    private val builtinServerAddress: String = runCatching {
        if (hasBuiltinServer) PlayfastNative.nativeBuiltinServerAddress() else ""
    }.getOrDefault("")

    private val _homeState = MutableStateFlow(
        run {
            val prefs = prefsRepo.load()
            val agentCfg = agentSettingsRepo.load()
            synchronized(agentLock) {
                agentReducer.updateSettingsMeta(
                    isConfigured = agentCfg.isConfigured,
                    virtualCursor = agentCfg.virtualCursor,
                    routeRepliesToCaptions = agentCfg.routeRepliesToCaptions,
                    ttsEnabled = agentCfg.ttsEnabled,
                    displayTarget = agentCfg.displayTarget,
                )
            }
            val hasRelay = prefs.isAccountLoggedIn
            val hasServerHost = prefs.gatewayAddress.isNotBlank() || hasBuiltinServer
            val initRelayStatus = PlayfastClientNative.computeRelayStatusStr(
                hasServerConfig = hasServerHost,
                signalingOnline = false,
                timedOut = false,
            )
            HomeUiState(
                serverPrefs = if (!hasRelay && prefs.serverMode) prefs.copy(serverMode = false) else prefs,
                hasBuiltinServer = hasBuiltinServer,
                builtinServerAddress = builtinServerAddress,
                codecReport = codecReport,
                devices = historyRepo.load(),
                relayStatus = if (hasRelay) initRelayStatus else if (hasServerHost) "online" else "unconfigured",
                relayUnavailable = false,
                agentSettings = agentCfg,
                appVersion = appVersion,
            )
        },
    )
    val homeState: StateFlow<HomeUiState> = _homeState.asStateFlow()

    private val _sessionState = MutableStateFlow(SessionUiState())
    val sessionState: StateFlow<SessionUiState> = _sessionState.asStateFlow()

    private val sessionLock = Any()
    private val sessionLifecycleMutex = Mutex()
    private val cleanupScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    @Volatile private var sessionHandle: Long = 0L
    @Volatile private var sessionGeneration: Long = 0L
    @Volatile private var currentTarget: String = ""
    @Volatile private var currentAccessCode: String = ""
    @Volatile private var currentCertFingerprint: String = ""
    @Volatile private var currentServerMode: Boolean = true
    @Volatile private var currentForceRelay: Boolean = false
    @Volatile private var currentSavedDeviceId: String = ""
    @Volatile private var confirmedCurrentSession: Boolean = false
    @Volatile private var lastClipboardSerial: Long = 0L
    @Volatile private var lastCursorSerial: Long = 0L
    @Volatile private var pollJob: Job? = null
    @Volatile private var unlockTimeoutJob: Job? = null
    @Volatile private var latestSurface: Surface? = null
    @Volatile private var lastViewW: Int = 0
    @Volatile private var lastViewH: Int = 0
    @Volatile private var lastAppliedEffectiveView: Pair<Int, Int> = -1 to -1
    @Volatile private var lastDisplayModesSerial: Int = 0
    @Volatile private var lastUnlockResultSerial: Int = 0
    @Volatile private var autoUnlockAttemptedForLockCycle: Boolean = false
    @Volatile private var autoMatchDeviceAppliedForSession: Boolean = false
    @Volatile private var currentPeerDeviceId: String = ""
    @Volatile private var currentPeerFingerprint: String = ""
    private val accountWatchLock = Any()
    @Volatile private var accountWatchJob: Job? = null
    @Volatile private var accountWatchGeneration: Long = 0L
    @Volatile private var liveAccountDevices: List<ServerAccountDeviceItem> = emptyList()
    @Volatile private var hostForeground: Boolean = true
    @Volatile private var emailCodeCooldownJob: Job? = null
    @Volatile private var agentModelFetchJob: Job? = null
    private val cursorRgbaScratch = ByteArray(256 * 256 * 4)

    var onSpeakTts: ((text: String, rate: Float) -> Unit)? = null
    var onStopTts: (() -> Unit)? = null
    var onRequestInstallApk: ((apkPath: String) -> Unit)? = null

    val touchEngine = TouchInputEngine(emit = { ev -> dispatchTouchEvent(ev) })

    private val networkCallback = object : ConnectivityManager.NetworkCallback() {
        private var lastTransportTag: String = ""

        override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {
            val tag = when {
                caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) -> "Wi-Fi"
                caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) -> "蜂窝网络"
                caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) -> "有线网络"
                else -> "网络"
            }
            if (lastTransportTag.isNotEmpty() && lastTransportTag != tag && sessionHandle != 0L) {
                _sessionState.update { it.copy(networkNotice = "已切换到 $tag", networkNoticeKind = "info") }
                viewModelScope.launch {
                    delay(3500)
                    _sessionState.update { s ->
                        if (s.networkNotice.contains(tag)) s.copy(networkNotice = "") else s
                    }
                }
            }
            lastTransportTag = tag
        }

        override fun onLost(network: Network) {
            if (sessionHandle != 0L) {
                _sessionState.update { it.copy(networkNotice = "网络已断开，等待重连…", networkNoticeKind = "warn") }
            }
        }
    }

    init {
        viewModelScope.launch(Dispatchers.IO) {
            runCatching { AppUpdateClient.sweepStaleFiles(updatesDir, appVersion) }
        }
        runCatching {
            val req = NetworkRequest.Builder()
                .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .build()
            connectivityManager.registerNetworkCallback(req, networkCallback)
        }
        if (prefsRepo.load().isAccountLoggedIn) {
            startAccountDeviceWatchLoop(verifyFirst = true)
        }
    }

    fun clearHomeError() {
        _homeState.update {
            it.copy(
                errorMessage = "",
                lastErrorDeviceId = "",
                lastErrorCategory = "",
            )
        }
    }

    fun clearLastDisconnect() {
        _homeState.update {
            it.copy(
                lastDisconnectDeviceId = "",
                lastDisconnectReason = "",
            )
        }
    }

    fun setSearchQuery(query: String) {
        _homeState.update { cur ->
            if (cur.searchQuery == query) cur else cur.copy(searchQuery = query)
        }
    }

    fun cancelConnecting() {
        val wasConnecting = _homeState.value.connecting
        if (!wasConnecting) return
        synchronized(sessionLock) {
            ++sessionGeneration
        }
        _homeState.update {
            it.copy(
                connecting = false,
                connectingDeviceId = "",
                connectionStage = "idle",
            )
        }
    }

    private fun updateRelayStatus(hasServerConfig: Boolean, online: Boolean, timedOut: Boolean) {
        val status = PlayfastClientNative.computeRelayStatusStr(hasServerConfig, online, timedOut)
        _homeState.update { cur ->
            val unavail = (status == "unavailable")
            if (cur.relayStatus == status && cur.relayUnavailable == unavail) {
                cur
            } else {
                cur.copy(relayStatus = status, relayUnavailable = unavail)
            }
        }
    }

    fun fetchAgentProviderModels(
        baseUrl: String,
        dialect: String,
        draftApiKey: String,
        channelId: String,
        clearMarked: Boolean = false,
    ) {
        agentModelFetchJob?.cancel()
        _homeState.update {
            it.copy(
                agentFetchingModels = true,
                agentModelsFetchStatus = "正在拉取模型列表…",
                agentModelsFetchOk = false,
            )
        }
        agentModelFetchJob = viewModelScope.launch {
            val result = withContext(Dispatchers.IO) {
                val keyToUse = if (!clearMarked && draftApiKey.isBlank()) {
                    resolveSavedAgentChannelKey(channelId)
                } else {
                    draftApiKey
                }
                AgentSettingsLogic.fetchProviderModelsBlocking(baseUrl, keyToUse, dialect)
            }
            result.onSuccess { list ->
                _homeState.update {
                    it.copy(
                        agentFetchingModels = false,
                        agentModelsFetchOk = true,
                        agentFetchedModels = list,
                        agentModelsFetchStatus = "已拉取 ${list.size} 个模型，点击勾选启用",
                    )
                }
            }.onFailure { err ->
                _homeState.update {
                    it.copy(
                        agentFetchingModels = false,
                        agentModelsFetchOk = false,
                        agentModelsFetchStatus = err.message ?: "拉取模型失败",
                    )
                }
            }
        }
    }

    fun clearAgentModelsFetch() {
        agentModelFetchJob?.cancel()
        _homeState.update {
            it.copy(
                agentFetchingModels = false,
                agentModelsFetchStatus = "",
                agentModelsFetchOk = true,
                agentFetchedModels = emptyList(),
            )
        }
    }

    fun dismissAuthRetry() {
        _homeState.update { it.copy(authRetryDevice = null) }
    }

    fun openSettings(tab: String = "display") {
        _homeState.update { it.copy(settingsOpen = true, settingsTab = tab) }
    }

    fun closeSettings() {
        _homeState.update { it.copy(settingsOpen = false) }
    }

    fun setThemeMode(mode: String) {
        val next = prefsRepo.saveThemeMode(mode)
        _homeState.update { it.copy(serverPrefs = next) }
    }

    fun updateStreamDefaults(resolutionMode: String, bitrateMode: String, bitrateKbps: Int) {
        val next = prefsRepo.saveStreamDefaults(resolutionMode, bitrateMode, bitrateKbps)
        _homeState.update { it.copy(serverPrefs = next) }
        if (sessionHandle != 0L) {
            setResolutionMode(next.resolutionMode)
            setRemoteBitrate(next.bitrateKbps, next.bitrateMode == "fixed")
        }
    }

    private fun computeEffectiveView(
        mode: String,
        scale: Float = 1f,
        displaysOverride: List<DisplayItem>? = null,
        activeIdxOverride: Int? = null,
    ): Pair<Int, Int> {
        val vpW = if (lastViewW > 0) (lastViewW * scale.coerceAtLeast(1f)).toInt().coerceAtLeast(320) else 0
        val vpH = if (lastViewH > 0) (lastViewH * scale.coerceAtLeast(1f)).toInt().coerceAtLeast(240) else 0
        val list = displaysOverride ?: _sessionState.value.displays
        val idx = activeIdxOverride ?: _sessionState.value.activeDisplayIndex
        val activeDisp = list.firstOrNull { it.index == idx }
        return PlayfastClientNative.computeEffectiveViewPair(
            mode = mode,
            viewportW = vpW,
            viewportH = vpH,
            remotePhysW = activeDisp?.width ?: 0,
            remotePhysH = activeDisp?.height ?: 0,
        )
    }

    fun setResolutionMode(mode: String) {
        val norm = PlayfastClientNative.normalizeResolutionModeStr(mode)
        val curPrefs = prefsRepo.load()
        val saved = prefsRepo.saveStreamDefaults(norm, curPrefs.bitrateMode, curPrefs.bitrateKbps)
        _homeState.update { it.copy(serverPrefs = saved) }
        _sessionState.update { it.copy(resolutionMode = norm) }
        val h = sessionHandle
        if (h != 0L) {
            val eff = computeEffectiveView(norm, touchEngine.viewport.scale)
            lastAppliedEffectiveView = eff
            PlayfastNative.nativeSetViewSize(h, eff.first, eff.second)
            if (norm == "match_device") {
                applyMatchDeviceDisplayMode(_sessionState.value.displayModes)
            }
        }
    }

    fun applyMatchDeviceDisplayMode(modesOverride: List<DisplayModeItem>? = null) {
        val h = sessionHandle
        if (h == 0L) return
        val rawW = if (lastViewW > 0) lastViewW else _sessionState.value.localScreenWidth
        val rawH = if (lastViewH > 0) lastViewH else _sessionState.value.localScreenHeight
        val targetW = maxOf(rawW, rawH)
        val targetH = minOf(rawW, rawH)
        if (targetW <= 0 || targetH <= 0) return
        val modes = modesOverride ?: _sessionState.value.displayModes
        val picked = pickBestMatchingDisplayMode(modes, targetW, targetH)
        if (picked != null) {
            PlayfastNative.nativeSetDisplayMode(h, picked.width, picked.height, picked.refreshHz.coerceAtLeast(0))
        } else {
            PlayfastNative.nativeSetDisplayMode(h, targetW, targetH, 0)
        }
        autoMatchDeviceAppliedForSession = true
    }

    fun setRemoteBitrate(bitrateKbps: Int, fixedMode: Boolean) {
        val clamped = PlayfastClientNative.clampStreamBitrateKbps(bitrateKbps)
        val nextMode = if (fixedMode) "fixed" else "auto"
        val curPrefs = prefsRepo.load()
        val saved = prefsRepo.saveStreamDefaults(curPrefs.resolutionMode, nextMode, clamped)
        _homeState.update { it.copy(serverPrefs = saved) }
        _sessionState.update { it.copy(bitrateKbps = clamped, bitrateMode = nextMode) }
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetBitrate(h, clamped, fixedMode)
        }
    }

    fun setRemoteDisplayMode(width: Int, height: Int, refreshHz: Int = 0) {
        val h = sessionHandle
        if (h != 0L && width > 0 && height > 0) {
            PlayfastNative.nativeSetDisplayMode(h, width, height, refreshHz.coerceAtLeast(0))
        }
    }

    fun restoreRemoteDisplayMode() {
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetDisplayMode(h, 0, 0, 0)
        }
        if (_sessionState.value.resolutionMode == "match_device") {
            val curPrefs = prefsRepo.load()
            val saved = prefsRepo.saveStreamDefaults("native", curPrefs.bitrateMode, curPrefs.bitrateKbps)
            _homeState.update { it.copy(serverPrefs = saved) }
            _sessionState.update { it.copy(resolutionMode = "native") }
        }
    }

    fun updateControlDefaults(defaultTouchpad: Boolean, defaultMuted: Boolean) {
        val next = prefsRepo.saveControlDefaults(defaultTouchpad, defaultMuted)
        _homeState.update { it.copy(serverPrefs = next) }
    }

    fun clearServerAuthNotice() {
        _homeState.update {
            if (it.serverAuthNotice.isEmpty() && !it.serverAuthError && it.serverProbeError.isEmpty()) it
            else it.copy(serverAuthNotice = "", serverAuthError = false, serverProbeError = "")
        }
    }

    fun openServerAuthDialog(mode: String = "login") {
        val prefs = prefsRepo.load()
        if (!prefs.isAccountLoggedIn && !prefs.hasConfiguredServer && !hasBuiltinServer) {
            openSettings("network")
            return
        }
        _homeState.update {
            it.copy(
                authDialogOpen = true,
                authDialogMode = if (mode == "register") "register" else "login",
                serverAuthNotice = "",
                serverAuthError = false,
                serverProbeError = "",
                emailCodeNotice = "",
            )
        }
    }

    fun saveServerConfig(rawServerInput: String) {
        val trimmed = rawServerInput.trim()
        if (trimmed.isEmpty()) {
            ++serverProbeSeq
            val oldPrefs = prefsRepo.load()
            val oldSession = if (oldPrefs.isAccountLoggedIn) prefsRepo.decryptSessionToken(oldPrefs) else ""
            val oldAddr = oldPrefs.gatewayAddress
            stopAccountDeviceWatchLoop()
            liveAccountDevices = emptyList()
            val cleared = prefsRepo.clearAccountSession(keepHost = false)
            val historyOnly = historyRepo.load()
            _homeState.update {
                it.copy(
                    serverPrefs = cleared,
                    devices = historyOnly,
                    relayStatus = if (hasBuiltinServer) "online" else "unconfigured",
                    relayUnavailable = false,
                    accountOnlineCount = 0,
                    accountTotalCount = 0,
                    serverProbeBusy = false,
                    serverProbeError = "",
                    probedServerAddress = "",
                    probedServerRegMode = "",
                    probedEmailVerify = false,
                    serverAuthBusy = false,
                    serverAuthError = false,
                    serverAuthNotice = "",
                    emailCodeNotice = "",
                )
            }
            if (oldAddr.isNotBlank() && oldSession.isNotEmpty()) {
                cleanupScope.launch {
                    runCatching { PlayfastNative.serverAccountLogout(oldAddr, oldSession) }
                }
            }
            return
        }

        val bundle = ServerBundleParser.parseBundle(trimmed)
        if (!bundle.ok) {
            _homeState.update {
                it.copy(
                    serverProbeBusy = false,
                    serverProbeError = bundle.errorMessage.ifBlank { "服务器地址格式无效" },
                )
            }
            return
        }

        val seq = ++serverProbeSeq
        _homeState.update { it.copy(serverProbeBusy = true, serverProbeError = "") }
        viewModelScope.launch(Dispatchers.IO) {
            val info = PlayfastNative.serverAccountProbePublicInfo(trimmed)
            if (seq != serverProbeSeq) return@launch
            if (!info.ok) {
                _homeState.update {
                    it.copy(
                        serverProbeBusy = false,
                        serverProbeError = info.errorMessage.ifBlank { "无法连接该中转服务器，请检查域名与网络" },
                    )
                }
                return@launch
            }

            val oldPrefs = prefsRepo.load()
            if (oldPrefs.isAccountLoggedIn && oldPrefs.gatewayAddress != info.httpsAddress) {
                logoutServerAccount()
            }
            val udpAddr = if (info.serverHost.contains(':') && !info.serverHost.startsWith('[')) {
                "[${info.serverHost}]:${info.udpPort}"
            } else {
                "${info.serverHost}:${info.udpPort}"
            }
            val updated = prefsRepo.saveServerEndpoint(
                serverHost = info.serverHost,
                httpsPort = info.httpsPort,
                udpPort = info.udpPort,
                httpsAddress = info.httpsAddress,
                udpServerAddress = udpAddr,
            )
            _homeState.update {
                it.copy(
                    serverPrefs = updated,
                    relayStatus = "online",
                    relayUnavailable = false,
                    serverProbeBusy = false,
                    serverProbeError = "",
                    probedServerAddress = info.httpsAddress,
                    probedServerRegMode = info.registrationMode,
                    probedEmailVerify = info.emailVerificationEnabled,
                )
            }
        }
    }

    fun closeServerAuthDialog() {
        if (_homeState.value.serverAuthBusy || _homeState.value.serverProbeBusy) return
        _homeState.update { it.copy(authDialogOpen = false) }
    }

    fun setForceRelayDefault(forceRelay: Boolean) {
        val next = prefsRepo.saveForceRelay(forceRelay)
        _homeState.update { it.copy(serverPrefs = next) }
    }

    private var serverProbeSeq: Long = 0L

    fun probeServerPublicInfo(rawServerInput: String) {
        val trimmed = rawServerInput.trim()
        val bundle = ServerBundleParser.parseBundle(trimmed)
        if (!bundle.ok) {
            _homeState.update {
                it.copy(
                    serverProbeBusy = false,
                    probedServerRegMode = "",
                    probedServerAddress = "",
                    probedEmailVerify = false,
                    serverProbeError = bundle.errorMessage.ifBlank { "服务器地址格式无效" },
                )
            }
            return
        }
        val seq = ++serverProbeSeq
        _homeState.update { it.copy(serverProbeBusy = true, serverProbeError = "") }
        viewModelScope.launch(Dispatchers.IO) {
            val info = PlayfastNative.serverAccountProbePublicInfo(trimmed)
            if (seq != serverProbeSeq) return@launch
            _homeState.update {
                it.copy(
                    serverProbeBusy = false,
                    probedServerAddress = if (info.ok) info.httpsAddress else "",
                    probedServerRegMode = if (info.ok) info.registrationMode else "",
                    probedEmailVerify = if (info.ok) info.emailVerificationEnabled else false,
                    serverProbeError = if (info.ok) "" else info.errorMessage.ifBlank { "无法连接该服务器，请检查域名与网络" },
                )
            }
        }
    }

    private fun startEmailCodeCooldown(seconds: Int) {
        emailCodeCooldownJob?.cancel()
        val initial = seconds.coerceIn(1, 300)
        _homeState.update { it.copy(emailCodeCooldown = initial) }
        emailCodeCooldownJob = viewModelScope.launch {
            var rem = initial
            while (rem > 0 && isActive) {
                delay(1000)
                rem -= 1
                _homeState.update { it.copy(emailCodeCooldown = rem.coerceAtLeast(0)) }
            }
        }
    }

    fun sendServerEmailCode(rawServerInput: String, email: String, inviteCode: String = "") {
        val cur = _homeState.value
        if (cur.emailCodeSending || cur.emailCodeCooldown > 0 || cur.serverAuthBusy) return
        val effectiveServer = rawServerInput.trim().ifEmpty {
            if (hasBuiltinServer) builtinServerAddress else ""
        }
        val bundle = ServerBundleParser.parseBundle(effectiveServer)
        if (!bundle.ok) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = bundle.errorMessage.ifBlank { "请输入有效的服务器地址（如 pf.example.com）" },
                )
            }
            return
        }
        val canonicalEmail = ServerBundleParser.normalizeEmail(email)
        if (canonicalEmail.isEmpty()) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = "请输入有效的邮箱地址",
                )
            }
            return
        }
        val effectiveInvite = inviteCode.trim().ifEmpty { bundle.inviteCode }
        _homeState.update {
            it.copy(
                emailCodeSending = true,
                serverAuthError = false,
                serverAuthNotice = "",
                emailCodeNotice = "",
            )
        }
        viewModelScope.launch(Dispatchers.IO) {
            val res = PlayfastNative.serverAccountSendEmailCode(
                rawServerInput = effectiveServer,
                email = canonicalEmail,
                inviteCode = effectiveInvite,
            )
            if (res.ok) {
                _homeState.update {
                    it.copy(
                        emailCodeSending = false,
                        serverAuthError = false,
                        serverAuthNotice = "",
                        emailCodeNotice = "验证码已发送至邮箱，5 分钟内有效",
                    )
                }
                startEmailCodeCooldown(res.cooldownSec)
            } else {
                _homeState.update {
                    it.copy(
                        emailCodeSending = false,
                        serverAuthError = true,
                        serverAuthNotice = res.errorMessage.ifBlank { "发送邮箱验证码失败" },
                    )
                }
                if (res.errorCode == "rate_limited" && res.cooldownSec > 0) {
                    startEmailCodeCooldown(res.cooldownSec)
                }
            }
        }
    }

    fun loginServerAccount(rawServerInput: String, username: String, password: String) {
        submitServerAccount(
            isRegister = false,
            rawServerInput = rawServerInput,
            usernameOrEmail = username,
            password = password,
            inviteCode = "",
            emailCode = "",
        )
    }

    fun registerServerAccount(
        rawServerInput: String,
        email: String,
        password: String,
        inviteCode: String,
        emailCode: String = "",
    ) {
        submitServerAccount(
            isRegister = true,
            rawServerInput = rawServerInput,
            usernameOrEmail = email,
            password = password,
            inviteCode = inviteCode,
            emailCode = emailCode,
        )
    }

    private fun submitServerAccount(
        isRegister: Boolean,
        rawServerInput: String,
        usernameOrEmail: String,
        password: String,
        inviteCode: String,
        emailCode: String,
    ) {
        if (_homeState.value.serverAuthBusy) return
        val effectiveServer = rawServerInput.trim().ifEmpty {
            if (hasBuiltinServer) builtinServerAddress else ""
        }
        val bundle = ServerBundleParser.parseBundle(effectiveServer)
        if (!bundle.ok) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = bundle.errorMessage.ifBlank { "请输入有效的服务器地址（如 pf.example.com）" },
                )
            }
            return
        }
        val canonicalUser = if (isRegister) {
            ServerBundleParser.normalizeEmail(usernameOrEmail)
        } else {
            ServerBundleParser.normalizeUsername(usernameOrEmail)
        }
        if (canonicalUser.isEmpty()) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = if (isRegister) "请输入有效的邮箱地址" else "请输入有效的邮箱账号",
                )
            }
            return
        }
        if (!ServerBundleParser.isValidPassword(password)) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = "密码长度须为 8~128 位",
                )
            }
            return
        }

        val effectiveInvite = inviteCode.trim().ifEmpty { bundle.inviteCode }
        val cleanCode = if (isRegister && emailCode.isNotBlank()) {
            ServerBundleParser.normalizeEmailCode(emailCode)
        } else {
            ""
        }

        _homeState.update {
            it.copy(
                serverAuthBusy = true,
                serverAuthNotice = "",
                serverAuthError = false,
            )
        }

        viewModelScope.launch(Dispatchers.IO) {
            val res = PlayfastNative.serverAccountAuthenticate(
                rawServerInput = effectiveServer,
                isRegister = isRegister,
                usernameOrEmail = canonicalUser,
                password = password,
                inviteCode = effectiveInvite,
                emailCode = cleanCode,
            )
            if (!res.ok) {
                _homeState.update { cur ->
                    val normAddr = res.httpsAddress.ifBlank { cur.probedServerAddress }
                    val forceEmailCode = res.errorCode == "email_code_required" || res.errorCode == "invalid_email_code"
                    val nextRegMode = when (res.errorCode) {
                        "invite_required", "invalid_invite_code" -> "invite_only"
                        "registration_closed" -> "closed"
                        else -> cur.probedServerRegMode
                    }
                    cur.copy(
                        serverAuthBusy = false,
                        serverAuthError = true,
                        serverAuthNotice = res.errorMessage.ifBlank { "登录失败，请检查邮箱账号与密码" },
                        probedServerAddress = normAddr,
                        probedEmailVerify = if (forceEmailCode) true else cur.probedEmailVerify,
                        probedServerRegMode = nextRegMode,
                    )
                }
                return@launch
            }

            val saved = prefsRepo.saveAccountAuth(
                serverHost = res.serverHost,
                httpsPort = res.httpsPort,
                udpPort = res.udpPort,
                httpsAddress = res.httpsAddress,
                udpServerAddress = res.udpServerAddress,
                username = res.username,
                role = res.role,
                plainSessionToken = res.sessionToken,
                plainSignalToken = res.signalToken,
                plainAccountE2eeKeyHex = res.accountE2eeKeyHex,
            )
            if (saved == null) {
                _homeState.update {
                    it.copy(
                        serverAuthBusy = false,
                        serverAuthError = true,
                        serverAuthNotice = "本地保存登录凭据失败，请重试",
                    )
                }
                return@launch
            }

            _homeState.update {
                it.copy(
                    serverPrefs = saved,
                    authDialogOpen = false,
                    serverAuthBusy = false,
                    serverAuthError = false,
                    serverAuthNotice = "",
                    emailCodeNotice = "",
                    errorMessage = "",
                )
            }
            startAccountDeviceWatchLoop(verifyFirst = false)
        }
    }

    fun logoutServerAccount() {
        val oldPrefs = prefsRepo.load()
        val oldSession = if (oldPrefs.isAccountLoggedIn) prefsRepo.decryptSessionToken(oldPrefs) else ""
        val oldAddr = oldPrefs.gatewayAddress
        stopAccountDeviceWatchLoop()
        liveAccountDevices = emptyList()
        val cleared = prefsRepo.clearAccountSession(keepHost = true)
        val historyOnly = historyRepo.load()
        _homeState.update {
            it.copy(
                serverPrefs = cleared,
                devices = historyOnly,
                relayStatus = if (cleared.gatewayAddress.isNotBlank() || hasBuiltinServer) "online" else "unconfigured",
                relayUnavailable = false,
                accountOnlineCount = 0,
                accountTotalCount = 0,
                serverAuthBusy = false,
                serverAuthError = false,
                serverAuthNotice = "",
                emailCodeNotice = "",
            )
        }
        if (oldAddr.isNotBlank() && oldSession.isNotEmpty()) {
            cleanupScope.launch {
                runCatching {
                    PlayfastNative.serverAccountLogout(
                        serverAddress = oldAddr,
                        sessionToken = oldSession,
                    )
                }
            }
        }
    }

    fun deleteServerAccount(currentPassword: String) {
        val prefs = prefsRepo.load()
        if (!prefs.isAccountLoggedIn || _homeState.value.serverAuthBusy) return
        if (prefs.accountRole == "admin" || prefs.accountUsername == "admin") {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = "管理员账号不可自助注销",
                )
            }
            return
        }
        if (currentPassword.isEmpty()) {
            _homeState.update {
                it.copy(
                    serverAuthError = true,
                    serverAuthNotice = "请输入当前密码",
                )
            }
            return
        }
        val sessionTok = prefsRepo.decryptSessionToken(prefs)
        val serverAddr = prefs.gatewayAddress
        val username = prefs.accountUsername
        if (serverAddr.isBlank() || sessionTok.isEmpty()) {
            logoutServerAccount()
            return
        }

        _homeState.update {
            it.copy(
                serverAuthBusy = true,
                serverAuthError = false,
                serverAuthNotice = "",
            )
        }
        viewModelScope.launch(Dispatchers.IO) {
            val res = PlayfastNative.serverAccountDeleteSelf(
                serverAddress = serverAddr,
                sessionToken = sessionTok,
                username = username,
                currentPassword = currentPassword,
            )
            if (!res.ok) {
                _homeState.update {
                    it.copy(
                        serverAuthBusy = false,
                        serverAuthError = true,
                        serverAuthNotice = res.errorMessage.ifBlank { "注销账号失败，请检查当前密码" },
                    )
                }
                return@launch
            }

            stopAccountDeviceWatchLoop()
            liveAccountDevices = emptyList()
            val cleared = prefsRepo.clearAccountSession(keepHost = true)
            val historyOnly = historyRepo.load()
            _homeState.update {
                it.copy(
                    serverPrefs = cleared,
                    devices = historyOnly,
                    relayStatus = if (hasBuiltinServer) "online" else "unconfigured",
                    relayUnavailable = false,
                    accountOnlineCount = 0,
                    accountTotalCount = 0,
                    serverAuthBusy = false,
                    serverAuthError = false,
                    serverAuthNotice = "",
                    emailCodeNotice = "",
                )
            }
        }
    }

    fun refreshAccountDevices() {
        if (prefsRepo.load().isAccountLoggedIn) {
            startAccountDeviceWatchLoop(verifyFirst = false)
        }
    }

    private fun stopAccountDeviceWatchLoop() {
        val old = synchronized(accountWatchLock) {
            accountWatchGeneration++
            val j = accountWatchJob
            accountWatchJob = null
            j
        }
        old?.cancel()
    }

    private fun rebuildMergedDevices(
        historyBase: List<SavedDevice> = historyRepo.load(),
        accountItems: List<ServerAccountDeviceItem> = liveAccountDevices,
    ): List<SavedDevice> {
        if (accountItems.isEmpty()) return historyBase
        var workingHistory = historyBase
        for (item in accountItems) {
            if (item.deviceId.isNotEmpty() && item.certFpHex.length == 64) {
                workingHistory = historyRepo.ensureAccountDeviceShell(
                    deviceId = item.deviceId,
                    hostName = item.hostName,
                    platform = item.osPlatform,
                    certFingerprint = item.certFpHex,
                )
            }
        }
        val historyMap = workingHistory.associateBy { it.deviceId }
        val sortedAccount = accountItems.sortedWith(
            compareByDescending<ServerAccountDeviceItem> { it.online }
                .thenBy { it.hostName.lowercase() }
                .thenBy { it.deviceId },
        )
        val accountIds = HashSet<String>(sortedAccount.size)
        val merged = ArrayList<SavedDevice>(sortedAccount.size + workingHistory.size)
        for (item in sortedAccount) {
            accountIds.add(item.deviceId)
            val saved = historyMap[item.deviceId]
            val fpMatches = saved != null &&
                item.certFpHex.isNotEmpty() &&
                saved.certFingerprint.equals(item.certFpHex, ignoreCase = true)
            merged.add(
                SavedDevice(
                    deviceId = item.deviceId,
                    hostName = item.hostName.ifBlank { saved?.hostName.orEmpty() },
                    platform = item.osPlatform.ifBlank { saved?.platform ?: "windows" },
                    certFingerprint = item.certFpHex.ifBlank { saved?.certFingerprint.orEmpty() },
                    lastConnectedEpochMs = saved?.lastConnectedEpochMs ?: (item.lastSeenEpochSec * 1000L),
                    encryptedAccessCode = if (fpMatches) saved!!.encryptedAccessCode else "",
                    preferredCodec = saved?.preferredCodec ?: 0,
                    lastDirectAddress = saved?.lastDirectAddress.orEmpty(),
                    encryptedUnlockSecret = if (fpMatches) saved!!.encryptedUnlockSecret else "",
                    unlockKind = saved?.unlockKind ?: "password",
                    autoUnlock = saved?.autoUnlock ?: true,
                    sameAccount = true,
                    online = item.online,
                    busy = item.busy,
                    unsealedOwnerSecret = item.unsealedOwnerSecret,
                ),
            )
        }
        for (hist in workingHistory) {
            if (!accountIds.contains(hist.deviceId)) {
                merged.add(hist)
            }
        }
        return merged
    }

    private fun startAccountDeviceWatchLoop(verifyFirst: Boolean) {
        if (!hostForeground) return
        val (gen, oldJob) = synchronized(accountWatchLock) {
            val nextGen = ++accountWatchGeneration
            val prev = accountWatchJob
            nextGen to prev
        }
        oldJob?.cancel()

        val job = viewModelScope.launch(Dispatchers.IO) {
            val initPrefs = prefsRepo.load()
            if (!initPrefs.isAccountLoggedIn) return@launch
            val sessToken = prefsRepo.decryptSessionToken(initPrefs)
            val e2eeHex = prefsRepo.decryptAccountE2eeKeyHex(initPrefs)
            if (sessToken.isEmpty()) return@launch

            if (verifyFirst) {
                updateRelayStatus(hasServerConfig = true, online = false, timedOut = false)
                val verifyStartMs = System.currentTimeMillis()
                val verify = PlayfastNative.serverAccountVerifySession(
                    serverAddress = initPrefs.gatewayAddress,
                    sessionToken = sessToken,
                    savedE2eeKeyHex = e2eeHex,
                )
                if (accountWatchGeneration != gen) return@launch
                if (verify.ok) {
                    val refreshed = prefsRepo.refreshVerifiedSession(
                        udpPort = verify.udpPort,
                        udpServerAddress = verify.udpServerAddress,
                        role = verify.role,
                        plainSignalToken = verify.signalToken,
                    )
                    _homeState.update { it.copy(serverPrefs = refreshed) }
                    updateRelayStatus(hasServerConfig = true, online = true, timedOut = false)
                } else if (verify.errorCode == "unauthorized" || verify.errorCode == "user_disabled") {
                    liveAccountDevices = emptyList()
                    val cleared = prefsRepo.clearAccountSession(keepHost = true)
                    _homeState.update {
                        it.copy(
                            serverPrefs = cleared,
                            devices = historyRepo.load(),
                            relayStatus = "online",
                            relayUnavailable = false,
                            accountOnlineCount = 0,
                            accountTotalCount = 0,
                            serverAuthError = true,
                            serverAuthNotice = "登录会话已过期，请重新登录",
                        )
                    }
                    return@launch
                } else {
                    val elapsed = System.currentTimeMillis() - verifyStartMs
                    updateRelayStatus(hasServerConfig = true, online = false, timedOut = elapsed >= 5000L)
                }
            }

            var rev = 0L
            var firstPoll = true
            var unreachableSinceMs = 0L
            while (isActive && hostForeground && accountWatchGeneration == gen) {
                val curPrefs = prefsRepo.load()
                if (!curPrefs.isAccountLoggedIn) break
                val curSess = prefsRepo.decryptSessionToken(curPrefs)
                val curE2ee = prefsRepo.decryptAccountE2eeKeyHex(curPrefs)
                if (curSess.isEmpty()) break

                val waitMs = if (firstPoll) 0 else if (sessionHandle != 0L) 10000 else 4000
                val poll = PlayfastNative.serverAccountPollDevices(
                    serverAddress = curPrefs.gatewayAddress,
                    sessionToken = curSess,
                    accountE2eeKeyHex = curE2ee,
                    sinceRevision = rev,
                    waitMs = waitMs,
                )
                if (accountWatchGeneration != gen) break
                firstPoll = false

                if (poll.unauthorized) {
                    liveAccountDevices = emptyList()
                    val cleared = prefsRepo.clearAccountSession(keepHost = true)
                    _homeState.update {
                        it.copy(
                            serverPrefs = cleared,
                            devices = historyRepo.load(),
                            relayStatus = "online",
                            relayUnavailable = false,
                            accountOnlineCount = 0,
                            accountTotalCount = 0,
                            serverAuthError = true,
                            serverAuthNotice = "账号会话已失效，请重新登录",
                        )
                    }
                    break
                }
                if (poll.ok) {
                    unreachableSinceMs = 0L
                    rev = poll.revision
                    liveAccountDevices = poll.devices
                    val onlineCnt = poll.devices.count { it.online }
                    val merged = rebuildMergedDevices(historyRepo.load(), poll.devices)
                    _homeState.update {
                        it.copy(
                            devices = merged,
                            relayStatus = "online",
                            relayUnavailable = false,
                            accountOnlineCount = onlineCnt,
                            accountTotalCount = poll.devices.size,
                        )
                    }
                } else {
                    val nowMs = System.currentTimeMillis()
                    if (unreachableSinceMs == 0L) {
                        unreachableSinceMs = nowMs
                    }
                    val timedOut = (nowMs - unreachableSinceMs) >= 5000L
                    updateRelayStatus(hasServerConfig = true, online = false, timedOut = timedOut)
                    delay(3000)
                }
            }
        }
        synchronized(accountWatchLock) {
            if (accountWatchGeneration == gen) {
                accountWatchJob = job
            } else {
                job.cancel()
            }
        }
    }

    fun setUpdateSource(sourceId: String, customUrl: String = "") {
        val next = prefsRepo.saveUpdateSource(sourceId, customUrl)
        _homeState.update { s ->
            val resetStale = !s.appUpdate.checking && !s.appUpdate.downloading
            s.copy(
                serverPrefs = next,
                appUpdate = if (resetStale && (s.appUpdate.updateAvailable || s.appUpdate.readyToInstall || s.appUpdate.error)) {
                    AppUpdateUiState()
                } else {
                    s.appUpdate
                },
            )
        }
    }

    fun checkForAppUpdates() {
        val cur = _homeState.value.appUpdate
        if (cur.checking || cur.downloading) return
        val prefs = prefsRepo.load()
        val baseUrl = AppUpdateLogic.resolveBaseUrl(prefs.updateSourceId, prefs.customUpdateUrl)
        if (baseUrl.isEmpty()) {
            _homeState.update {
                it.copy(
                    appUpdate = AppUpdateUiState(
                        error = true,
                        statusText = "请先填写有效的自定义更新源地址",
                    ),
                )
            }
            return
        }

        val cancelFlag = AtomicBoolean(false)
        appUpdateCancelFlag = cancelFlag
        _homeState.update {
            it.copy(
                appUpdate = AppUpdateUiState(
                    checking = true,
                    statusText = "正在检查更新…",
                ),
            )
        }

        val currentVer = appVersion
        val manifestUrl = AppUpdateLogic.joinUrl(baseUrl, "manifest.json")
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val jsonText = AppUpdateClient.fetchManifestText(manifestUrl, cancelFlag, currentVer)
                when (val result = AppUpdateLogic.parseAndroidManifest(jsonText, baseUrl, currentVer)) {
                    is ManifestCheckResult.UpToDate -> {
                        _homeState.update {
                            it.copy(
                                appUpdate = AppUpdateUiState(
                                    statusText = "已是最新版本",
                                ),
                            )
                        }
                    }
                    is ManifestCheckResult.Failure -> {
                        _homeState.update {
                            it.copy(
                                appUpdate = AppUpdateUiState(
                                    error = true,
                                    statusText = result.message,
                                ),
                            )
                        }
                    }
                    is ManifestCheckResult.Available -> {
                        val cachedApk = File(updatesDir, result.fileName)
                        val alreadyVerified = cachedApk.isFile && runCatching {
                            AppUpdateClient.computeFileSha256Hex(cachedApk)
                                .equals(result.sha256, ignoreCase = true)
                        }.getOrDefault(false)
                        _homeState.update {
                            it.copy(
                                appUpdate = AppUpdateUiState(
                                    updateAvailable = true,
                                    readyToInstall = alreadyVerified,
                                    latestVersion = result.version,
                                    fileName = result.fileName,
                                    expectedSha256 = result.sha256,
                                    downloadUrl = result.downloadUrl,
                                    sizeBytes = result.sizeBytes,
                                    downloadedApkPath = if (alreadyVerified) cachedApk.absolutePath else "",
                                    statusText = if (alreadyVerified) {
                                        "v${result.version} 已就绪"
                                    } else {
                                        "新版本 v${result.version}"
                                    },
                                ),
                            )
                        }
                    }
                }
            } catch (e: CancellationException) {
                _homeState.update { it.copy(appUpdate = AppUpdateUiState(statusText = "已取消检查更新")) }
            } catch (e: Throwable) {
                _homeState.update {
                    it.copy(
                        appUpdate = AppUpdateUiState(
                            error = true,
                            statusText = e.message?.ifBlank { "检查更新失败，可尝试切换下载源" }
                                ?: "检查更新失败，可尝试切换下载源",
                        ),
                    )
                }
            } finally {
                if (appUpdateCancelFlag === cancelFlag) {
                    appUpdateCancelFlag = null
                }
            }
        }
    }

    fun startAppUpdate() {
        val cur = _homeState.value.appUpdate
        if (cur.checking || cur.downloading || cur.downloadUrl.isEmpty() || cur.fileName.isEmpty()) return
        if (cur.readyToInstall && cur.downloadedApkPath.isNotEmpty() && File(cur.downloadedApkPath).isFile) {
            onRequestInstallApk?.invoke(cur.downloadedApkPath)
            return
        }

        val cancelFlag = AtomicBoolean(false)
        appUpdateCancelFlag = cancelFlag
        _homeState.update {
            it.copy(
                appUpdate = cur.copy(
                    downloading = true,
                    error = false,
                    progress = 0f,
                    statusText = "正在下载 v${cur.latestVersion}…",
                ),
            )
        }

        val currentVer = appVersion
        viewModelScope.launch(Dispatchers.IO) {
            try {
                var lastPct = -1
                val apkFile = AppUpdateClient.downloadAndVerifyApk(
                    downloadUrl = cur.downloadUrl,
                    updatesDir = updatesDir,
                    fileName = cur.fileName,
                    expectedSha256 = cur.expectedSha256,
                    declaredSize = cur.sizeBytes,
                    cancelFlag = cancelFlag,
                    currentVersion = currentVer,
                ) { progress ->
                    val pct = (progress * 100f).toInt().coerceIn(0, 100)
                    if (pct != lastPct) {
                        lastPct = pct
                        _homeState.update { s ->
                            if (s.appUpdate.downloading) {
                                s.copy(
                                    appUpdate = s.appUpdate.copy(
                                        progress = progress,
                                        statusText = if (pct >= 100) "正在校验更新包…" else "正在下载 v${cur.latestVersion} · $pct%",
                                    ),
                                )
                            } else {
                                s
                            }
                        }
                    }
                }
                _homeState.update {
                    it.copy(
                        appUpdate = cur.copy(
                            downloading = false,
                            updateAvailable = true,
                            readyToInstall = true,
                            error = false,
                            progress = 1f,
                            downloadedApkPath = apkFile.absolutePath,
                            statusText = "校验通过，正在调起系统安装器…",
                        ),
                    )
                }
                launch(Dispatchers.Main.immediate) {
                    onRequestInstallApk?.invoke(apkFile.absolutePath)
                }
            } catch (_: CancellationException) {
                _homeState.update {
                    it.copy(
                        appUpdate = cur.copy(
                            downloading = false,
                            readyToInstall = false,
                            error = false,
                            progress = 0f,
                            statusText = "已取消下载",
                        ),
                    )
                }
            } catch (e: Throwable) {
                _homeState.update {
                    it.copy(
                        appUpdate = cur.copy(
                            downloading = false,
                            readyToInstall = false,
                            error = true,
                            progress = 0f,
                            statusText = e.message?.ifBlank { "下载更新失败，请稍后重试或切换下载源" }
                                ?: "下载更新失败，请稍后重试或切换下载源",
                        ),
                    )
                }
            } finally {
                if (appUpdateCancelFlag === cancelFlag) {
                    appUpdateCancelFlag = null
                }
            }
        }
    }

    fun cancelAppUpdate() {
        appUpdateCancelFlag?.set(true)
        _homeState.update { s ->
            if (s.appUpdate.downloading || s.appUpdate.checking) {
                s.copy(appUpdate = s.appUpdate.copy(statusText = "正在取消…"))
            } else {
                s
            }
        }
    }

    fun installDownloadedAppUpdate() {
        val cur = _homeState.value.appUpdate
        if (cur.downloadedApkPath.isNotEmpty() && File(cur.downloadedApkPath).isFile) {
            onRequestInstallApk?.invoke(cur.downloadedApkPath)
        } else {
            startAppUpdate()
        }
    }

    fun onInstallPermissionGuided() {
        _homeState.update { s ->
            s.copy(
                appUpdate = s.appUpdate.copy(
                    statusText = "请在系统设置中开启“允许安装未知应用”，返回后将自动继续安装",
                ),
            )
        }
    }

    fun quickConnectDevice(device: SavedDevice) {
        if (device.sameAccount && device.unsealedOwnerSecret.isNotEmpty()) {
            connectSavedDevice(device, device.unsealedOwnerSecret)
            return
        }
        val plainCode = historyRepo.decryptAccessCode(device)
        if (plainCode.isEmpty()) {
            _homeState.update { it.copy(authRetryDevice = device) }
            return
        }
        connectSavedDevice(device, plainCode)
    }

    fun updateDeviceCodeAndConnect(device: SavedDevice, newCode: String) {
        connectSavedDevice(device, newCode)
    }

    private fun connectSavedDevice(device: SavedDevice, plainCode: String) {
        val prefs = prefsRepo.load()
        val serverAvailable = prefs.isAccountLoggedIn
        when {
            serverAvailable -> {
                connect(
                    target = device.deviceId,
                    accessCode = plainCode,
                    serverMode = true,
                    certFingerprint = device.certFingerprint,
                    savedDeviceId = device.deviceId,
                )
            }
            device.lastDirectAddress.isNotBlank() -> {
                connect(
                    target = device.lastDirectAddress,
                    accessCode = plainCode,
                    serverMode = false,
                    certFingerprint = device.certFingerprint,
                    savedDeviceId = device.deviceId,
                )
            }
            else -> {
                _homeState.update {
                    it.copy(
                        errorMessage = "请先登录中转服务器账号，或使用 IP 直连",
                        lastErrorDeviceId = device.deviceId,
                        lastErrorCategory = "not_logged_in",
                    )
                }
            }
        }
    }

    fun removeDevice(device: SavedDevice) {
        val next = historyRepo.remove(device.deviceId)
        if (device.sameAccount) {
            liveAccountDevices = liveAccountDevices.filterNot { it.deviceId == device.deviceId }
            val prefs = prefsRepo.load()
            if (prefs.isAccountLoggedIn) {
                val sess = prefsRepo.decryptSessionToken(prefs)
                if (sess.isNotEmpty()) {
                    viewModelScope.launch(Dispatchers.IO) {
                        PlayfastNative.serverAccountUnbindDevice(
                            serverAddress = prefs.gatewayAddress,
                            sessionToken = sess,
                            deviceId = device.deviceId,
                        )
                        refreshAccountDevices()
                    }
                }
            }
        }
        val merged = rebuildMergedDevices(next, liveAccountDevices)
        _homeState.update {
            it.copy(
                devices = merged,
                accountOnlineCount = liveAccountDevices.count { d -> d.online },
                accountTotalCount = liveAccountDevices.size,
            )
        }
    }

    fun saveDeviceUnlockCredential(deviceId: String, plainSecret: String, unlockKind: String, autoUnlock: Boolean) {
        val next = historyRepo.saveUnlockCredential(deviceId, plainSecret, unlockKind, autoUnlock)
        val merged = rebuildMergedDevices(next, liveAccountDevices)
        _homeState.update { it.copy(devices = merged) }
        syncActiveSessionUnlockMeta(merged)
    }

    fun clearDeviceUnlockCredential(deviceId: String) {
        val next = historyRepo.clearUnlockCredential(deviceId)
        val merged = rebuildMergedDevices(next, liveAccountDevices)
        _homeState.update { it.copy(devices = merged) }
        syncActiveSessionUnlockMeta(merged)
    }

    private fun syncActiveSessionUnlockMeta(devices: List<SavedDevice> = _homeState.value.devices) {
        val dev = devices.firstOrNull {
            currentPeerDeviceId.isNotEmpty() &&
                currentPeerFingerprint.isNotEmpty() &&
                it.deviceId == currentPeerDeviceId &&
                it.certFingerprint.equals(currentPeerFingerprint, ignoreCase = true)
        }
        _sessionState.update {
            it.copy(
                hasUnlockSecret = dev?.hasUnlockSecret == true,
                unlockKind = dev?.unlockKind ?: "password",
                autoUnlockEnabled = dev?.autoUnlock ?: true,
            )
        }
    }

    private fun cancelUnlockTimeoutWatchdog() {
        unlockTimeoutJob?.cancel()
        unlockTimeoutJob = null
    }

    private fun armUnlockTimeoutWatchdog(expectedHandle: Long, baselineSerial: Int) {
        unlockTimeoutJob?.cancel()
        unlockTimeoutJob = viewModelScope.launch {
            delay(12_000L)
            if (sessionHandle == expectedHandle &&
                lastUnlockResultSerial == baselineSerial &&
                _sessionState.value.unlockBusy
            ) {
                _sessionState.update {
                    it.copy(
                        unlockBusy = false,
                        unlockError = true,
                        unlockStatusText = "等待远端解锁回包超时，请核对凭据或手动解锁",
                    )
                }
            }
        }
    }

    private fun handleUnlockDispatchResult(handle: Long, baselineSerial: Int, rc: Int) {
        if (rc != PlayfastNative.PF_OK) {
            cancelUnlockTimeoutWatchdog()
            val errMsg = when (rc) {
                PlayfastNative.PF_ERR_INVALID_ARGUMENT -> "解锁密码格式无效，请重新输入"
                PlayfastNative.PF_ERR_UNSUPPORTED -> "被控端未启用系统服务，无法远程解锁"
                PlayfastNative.PF_ERR_BUSY -> "远端正在处理解锁请求，请稍候重试"
                else -> "发送解锁请求失败，请重试"
            }
            _sessionState.update {
                it.copy(unlockBusy = false, unlockError = true, unlockStatusText = errMsg)
            }
        } else {
            armUnlockTimeoutWatchdog(handle, baselineSerial)
        }
    }

    fun unlockRemoteNow(sendSas: Boolean = false) {
        val h = sessionHandle
        val snap = _sessionState.value
        if (h == 0L || !snap.stats.remoteLocked || !snap.stats.remoteCanUnlock || snap.unlockBusy) return
        val dev = _homeState.value.devices.firstOrNull {
            it.deviceId == currentPeerDeviceId &&
                currentPeerFingerprint.isNotEmpty() &&
                it.certFingerprint.equals(currentPeerFingerprint, ignoreCase = true)
        } ?: return
        if (!dev.hasUnlockSecret) return
        val plain = historyRepo.decryptUnlockSecret(dev)
        if (plain.isEmpty()) {
            _sessionState.update {
                it.copy(unlockError = true, unlockStatusText = "无法读取本地解锁密码，请重新设置")
            }
            return
        }
        val baselineSerial = lastUnlockResultSerial
        val kindInt = if (dev.unlockKind == "pin") PlayfastNative.UNLOCK_KIND_PIN else PlayfastNative.UNLOCK_KIND_PASSWORD
        _sessionState.update {
            it.copy(unlockBusy = true, unlockError = false, unlockStatusText = "正在解锁…")
        }
        val rc = PlayfastNative.unlockRemote(h, kindInt, plain, sendSas)
        handleUnlockDispatchResult(h, baselineSerial, rc)
    }

    fun unlockRemoteWithSecret(
        plainSecret: String,
        unlockKind: String,
        saveToDevice: Boolean,
        autoUnlock: Boolean,
        sendSas: Boolean = false,
    ) {
        if (saveToDevice && currentPeerDeviceId.isNotEmpty()) {
            saveDeviceUnlockCredential(currentPeerDeviceId, plainSecret, unlockKind, autoUnlock)
        }
        val h = sessionHandle
        val snap = _sessionState.value
        if (h == 0L || !snap.stats.remoteLocked || !snap.stats.remoteCanUnlock || snap.unlockBusy) return
        if (plainSecret.isEmpty() && !sendSas) return
        autoUnlockAttemptedForLockCycle = true
        val baselineSerial = lastUnlockResultSerial
        val kindInt = if (unlockKind == "pin") PlayfastNative.UNLOCK_KIND_PIN else PlayfastNative.UNLOCK_KIND_PASSWORD
        _sessionState.update {
            it.copy(unlockBusy = true, unlockError = false, unlockStatusText = "正在解锁…")
        }
        val rc = PlayfastNative.unlockRemote(h, kindInt, plainSecret, sendSas)
        handleUnlockDispatchResult(h, baselineSerial, rc)
    }

    fun sendRemoteCtrlAltDel() {
        val h = sessionHandle
        if (h != 0L && _sessionState.value.stats.remoteCanUnlock) {
            val rc = PlayfastNative.unlockRemote(h, PlayfastNative.UNLOCK_KIND_PASSWORD, "", true)
            if (rc == PlayfastNative.PF_OK) {
                showToast("已发送 Ctrl+Alt+Del", "ok")
            } else {
                showToast("发送 Ctrl+Alt+Del 失败", "warn")
            }
        }
    }

    fun connect(
        target: String,
        accessCode: String,
        serverMode: Boolean,
        certFingerprint: String,
        savedDeviceId: String = target,
    ) {
        val connectGen = synchronized(sessionLock) {
            if (sessionHandle != 0L || _homeState.value.connecting) return
            ++sessionGeneration
        }
        val prefs = prefsRepo.load()
        val signalToken = if (prefs.isAccountLoggedIn) prefsRepo.decryptSignalToken(prefs) else ""
        var effectiveCode = accessCode
        var effectiveFp = certFingerprint
        if (serverMode) {
            when {
                !prefs.isAccountLoggedIn -> {
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            connectingDeviceId = "",
                            connectionStage = "idle",
                            errorMessage = "请先登录中转服务器账号",
                            lastErrorDeviceId = savedDeviceId,
                            lastErrorCategory = "not_logged_in",
                        )
                    }
                    return
                }
                signalToken.isEmpty() -> {
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            connectingDeviceId = "",
                            connectionStage = "idle",
                            errorMessage = "登录凭据已失效，请重新登录",
                            lastErrorDeviceId = savedDeviceId,
                            lastErrorCategory = "auth_failed",
                        )
                    }
                    return
                }
            }
            if (effectiveCode.isEmpty()) {
                val sameAcc = liveAccountDevices.firstOrNull {
                    it.deviceId == target && it.unsealedOwnerSecret.isNotEmpty()
                }
                if (sameAcc != null) {
                    effectiveCode = sameAcc.unsealedOwnerSecret
                    if (effectiveFp.isEmpty()) {
                        effectiveFp = sameAcc.certFpHex
                    }
                }
            }
        }
        _homeState.update {
            it.copy(
                connecting = true,
                connectingDeviceId = savedDeviceId,
                connectionStage = "connecting",
                errorMessage = "",
                lastErrorDeviceId = "",
                lastErrorCategory = "",
                lastDisconnectDeviceId = "",
                lastDisconnectReason = "",
            )
        }

        viewModelScope.launch(Dispatchers.IO) {
            val (initViewW, initViewH) = computeEffectiveView(prefs.resolutionMode, 1f)
            val errOut = IntArray(1)
            val handle = PlayfastNative.nativeCreateSession(
                hostOrId = target,
                accessCode = effectiveCode,
                certFingerprint = effectiveFp,
                customServerAddress = if (prefs.isAccountLoggedIn) prefs.udpServerAddress else "",
                customServerKey = signalToken,
                useServerMode = serverMode,
                forceRelay = prefs.forceRelay,
                preferredCodec = 0,
                bitrateKbps = prefs.bitrateKbps,
                disableAbr = prefs.bitrateMode == "fixed",
                viewWidth = initViewW,
                viewHeight = initViewH,
                disableAudio = false,
                surface = latestSurface,
                outErrorCode = errOut,
            )
            var ownershipTransferred = false
            try {
                if (handle == 0L) {
                    val failure = PlayfastClientNative.classifySessionFailure(
                        errorCode = errOut[0],
                        directIp = !serverMode,
                        authenticated = false,
                    )
                    handleAuthFailureIfNeeded(failure.shouldInvalidateSavedCode, savedDeviceId)
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            connectingDeviceId = "",
                            connectionStage = "idle",
                            errorMessage = failure.userMessage,
                            lastErrorDeviceId = savedDeviceId,
                            lastErrorCategory = failure.category,
                        )
                    }
                    return@launch
                }
                val accepted = sessionLifecycleMutex.withLock {
                    val ok = synchronized(sessionLock) {
                        if (sessionGeneration != connectGen || sessionHandle != 0L) {
                            false
                        } else {
                            sessionHandle = handle
                            currentTarget = target
                            currentAccessCode = effectiveCode
                            currentCertFingerprint = effectiveFp
                            currentServerMode = serverMode
                            currentForceRelay = prefs.forceRelay
                            currentSavedDeviceId = savedDeviceId
                            confirmedCurrentSession = false
                            lastClipboardSerial = 0L
                            lastCursorSerial = 0L
                            lastAppliedEffectiveView = initViewW to initViewH
                            lastDisplayModesSerial = 0
                            lastUnlockResultSerial = 0
                            autoUnlockAttemptedForLockCycle = false
                            autoMatchDeviceAppliedForSession = false
                            currentPeerDeviceId = if (serverMode) target else ""
                            currentPeerFingerprint = effectiveFp
                            true
                        }
                    }
                    if (ok) {
                        echoFilter.reset()
                        synchronized(agentLock) {
                            agentReducer.reset()
                        }
                        val initMode = if (prefs.defaultTouchpadMode) TouchMode.TOUCHPAD else TouchMode.DIRECT
                        touchEngine.mode = initMode
                        PlayfastNative.nativeSetAudioMuted(handle, prefs.defaultMuted)

                        _homeState.update {
                            it.copy(
                                connecting = false,
                                connectingDeviceId = "",
                                connectionStage = "connecting",
                                errorMessage = "",
                            )
                        }
                        val currentAgentCfg = agentSettingsRepo.load()
                        val initAgentState = synchronized(agentLock) {
                            agentReducer.updateSettingsMeta(
                                isConfigured = currentAgentCfg.isConfigured,
                                virtualCursor = currentAgentCfg.virtualCursor,
                                routeRepliesToCaptions = currentAgentCfg.routeRepliesToCaptions,
                                ttsEnabled = currentAgentCfg.ttsEnabled,
                                displayTarget = currentAgentCfg.displayTarget,
                            )
                            agentReducer.state
                        }
                        _sessionState.value = SessionUiState(
                            active = true,
                            targetLabel = target,
                            connectionStage = "connecting",
                            touchMode = initMode,
                            muted = prefs.defaultMuted,
                            resolutionMode = prefs.resolutionMode,
                            bitrateMode = prefs.bitrateMode,
                            bitrateKbps = prefs.bitrateKbps,
                            localScreenWidth = lastViewW,
                            localScreenHeight = lastViewH,
                            agentState = initAgentState,
                            agentSettings = currentAgentCfg,
                            isServerMode = serverMode,
                            activeForceRelay = prefs.forceRelay,
                        )
                        startPollingLoop(handle)
                        ownershipTransferred = true
                    }
                    ok
                }
                if (!accepted) {
                    return@launch
                }
            } finally {
                if (!ownershipTransferred && handle != 0L) {
                    withContext(NonCancellable) {
                        sessionLifecycleMutex.withLock {
                            PlayfastNative.nativeDestroySession(handle)
                        }
                    }
                }
            }
        }
    }

    /**
     * 会话内实时切换「强制 UDP 中继 ↔ 切回 P2P 直连」（对齐桌面 SessionLauncher::switchRemoteConnectionPath）。
     * 含 PF_ERR_BUSY 重试（最多 4 次，间隔 250 ms），等待被控端释放旧 QUIC 槽位。
     */
    fun switchConnectionPath(forceRelay: Boolean) {
        val snap = _sessionState.value
        val detached = synchronized(sessionLock) {
            val cur = sessionHandle
            if (cur == 0L || !currentServerMode || snap.connectionSwitching) return
            val job = pollJob
            pollJob = null
            sessionHandle = 0L
            val gen = ++sessionGeneration
            Triple(job, cur, gen)
        }
        val (oldPollJob, oldHandle, switchGen) = detached
        cancelUnlockTimeoutWatchdog()

        val prefs = prefsRepo.load()
        val signalToken = if (prefs.isAccountLoggedIn) prefsRepo.decryptSignalToken(prefs) else ""
        val target = currentTarget
        val code = currentAccessCode
        val fp = currentCertFingerprint
        val savedId = currentSavedDeviceId
        val wasMuted = snap.muted
        val targetMode = if (forceRelay) SessionStatsSnapshot.CONN_RELAY else SessionStatsSnapshot.CONN_DIRECT
        val notice = if (forceRelay) "正在切换到中继…" else "正在切回 P2P 直连…"

        _sessionState.update {
            it.copy(
                connectionSwitching = true,
                connectionSwitchTarget = targetMode,
                stats = SessionStatsSnapshot(),
                networkNotice = notice,
                networkNoticeKind = "info",
                unlockBusy = false,
                unlockError = false,
                unlockStatusText = "",
            )
        }

        viewModelScope.launch(Dispatchers.IO) {
            withContext(NonCancellable) {
                sessionLifecycleMutex.withLock {
                    oldPollJob?.cancelAndJoin()
                    PlayfastNative.nativeDestroySession(oldHandle)
                }
            }
            if (sessionGeneration != switchGen) return@launch

            val (initViewW, initViewH) = computeEffectiveView(snap.resolutionMode, touchEngine.viewport.scale)
            val errOut = IntArray(1)
            var newHandle = 0L
            var ownershipTransferred = false
            try {
                for (attempt in 0 until 4) {
                    if (sessionGeneration != switchGen) break
                    errOut[0] = 0
                    newHandle = PlayfastNative.nativeCreateSession(
                        hostOrId = target,
                        accessCode = code,
                        certFingerprint = fp,
                        customServerAddress = if (prefs.isAccountLoggedIn) prefs.udpServerAddress else "",
                        customServerKey = signalToken,
                        useServerMode = true,
                        forceRelay = forceRelay,
                        preferredCodec = 0,
                        bitrateKbps = snap.bitrateKbps,
                        disableAbr = snap.bitrateMode == "fixed",
                        viewWidth = initViewW,
                        viewHeight = initViewH,
                        disableAudio = false,
                        surface = latestSurface,
                        outErrorCode = errOut,
                    )
                    if (newHandle != 0L) break
                    if (errOut[0] == PlayfastNative.PF_ERR_BUSY && attempt < 3) {
                        delay(250)
                    } else {
                        break
                    }
                }
                if (sessionGeneration != switchGen) {
                    return@launch
                }
                if (newHandle == 0L) {
                    val failure = PlayfastClientNative.classifySessionFailure(
                        errorCode = errOut[0],
                        directIp = false,
                        authenticated = false,
                        pathSwitching = true,
                        switchingToRelay = forceRelay,
                    )
                    handleAuthFailureIfNeeded(failure.shouldInvalidateSavedCode, savedId)
                    launch(Dispatchers.Main) {
                        disconnect(
                            toastMessage = failure.userMessage,
                            errorCategory = failure.category,
                            wasAuthenticated = false,
                            deviceId = savedId,
                        )
                    }
                    return@launch
                }
                val accepted = sessionLifecycleMutex.withLock {
                    val ok = synchronized(sessionLock) {
                        if (sessionGeneration != switchGen || sessionHandle != 0L) {
                            false
                        } else {
                            sessionHandle = newHandle
                            currentForceRelay = forceRelay
                            lastClipboardSerial = 0L
                            lastCursorSerial = 0L
                            lastAppliedEffectiveView = initViewW to initViewH
                            lastDisplayModesSerial = 0
                            lastUnlockResultSerial = 0
                            // Preserve autoUnlockAttemptedForLockCycle across path switches so a bad saved
                            // credential is not retried automatically twice within the same lock cycle.
                            true
                        }
                    }
                    if (ok) {
                        PlayfastNative.nativeSetAudioMuted(newHandle, wasMuted)
                        // Re-apply latest Surface & effective view size in case rotation/backgrounding occurred mid-switch.
                        PlayfastNative.nativeSetSurface(newHandle, latestSurface)
                        val (curViewW, curViewH) = computeEffectiveView(
                            _sessionState.value.resolutionMode,
                            touchEngine.viewport.scale,
                        )
                        lastAppliedEffectiveView = curViewW to curViewH
                        PlayfastNative.nativeSetViewSize(newHandle, curViewW, curViewH)
                        _sessionState.update {
                            it.copy(
                                connectionSwitching = false,
                                connectionSwitchTarget = SessionStatsSnapshot.CONN_NONE,
                                activeForceRelay = forceRelay,
                                localScreenWidth = lastViewW,
                                localScreenHeight = lastViewH,
                                networkNotice = if (forceRelay) "已切换至中继" else "已切回 P2P 直连",
                                networkNoticeKind = "ok",
                            )
                        }
                        startPollingLoop(newHandle)
                        ownershipTransferred = true
                    }
                    ok
                }
                if (!accepted) {
                    return@launch
                }
            } finally {
                if (!ownershipTransferred && newHandle != 0L) {
                    withContext(NonCancellable) {
                        sessionLifecycleMutex.withLock {
                            PlayfastNative.nativeDestroySession(newHandle)
                        }
                    }
                }
            }
            launch {
                delay(2500)
                _sessionState.update { s ->
                    if (s.networkNotice.startsWith("已切换") || s.networkNotice.startsWith("已切回")) s.copy(networkNotice = "") else s
                }
            }
        }
    }

    private fun handleAuthFailureIfNeeded(shouldInvalidateSavedCode: Boolean, deviceId: String) {
        if (shouldInvalidateSavedCode && deviceId.isNotEmpty()) {
            val next = historyRepo.invalidateCode(deviceId)
            val merged = rebuildMergedDevices(next, liveAccountDevices)
            val found = merged.find { it.deviceId == deviceId && !it.sameAccount }
            _homeState.update { it.copy(devices = merged, authRetryDevice = found) }
        }
    }

    private fun detachSessionLocked(): Pair<Job?, Long> {
        return synchronized(sessionLock) {
            sessionGeneration++
            val j = pollJob
            pollJob = null
            val h = sessionHandle
            sessionHandle = 0L
            currentAccessCode = ""
            currentPeerDeviceId = ""
            currentPeerFingerprint = ""
            lastDisplayModesSerial = 0
            lastUnlockResultSerial = 0
            lastAppliedEffectiveView = -1 to -1
            autoUnlockAttemptedForLockCycle = false
            autoMatchDeviceAppliedForSession = false
            j to h
        }
    }

    private fun disconnectIfCurrent(
        expectedHandle: Long,
        toastMessage: String = "",
        errorCategory: String = "",
        wasAuthenticated: Boolean = false,
        deviceId: String = "",
    ) {
        val matches = synchronized(sessionLock) {
            expectedHandle != 0L && sessionHandle == expectedHandle
        }
        if (matches) {
            disconnect(toastMessage, errorCategory, wasAuthenticated, deviceId)
        }
    }

    fun disconnect(
        toastMessage: String = "",
        errorCategory: String = "",
        wasAuthenticated: Boolean = false,
        deviceId: String = "",
    ) {
        val lastDevId = deviceId.ifBlank { currentPeerDeviceId.ifBlank { currentSavedDeviceId } }
        val wasConfirmed = wasAuthenticated || confirmedCurrentSession
        releaseAllStickyModifiers()
        cancelUnlockTimeoutWatchdog()
        val (jobToJoin, handleToDestroy) = detachSessionLocked()
        onStopTts?.invoke()
        synchronized(agentLock) {
            agentReducer.reset()
        }
        _sessionState.value = SessionUiState()
        _homeState.update { cur ->
            var next = cur.copy(
                connecting = false,
                connectingDeviceId = "",
                connectionStage = "idle",
                agentSaveNotice = if (cur.agentSaveNotice == "正在同步到被控端…") "" else cur.agentSaveNotice,
            )
            if (toastMessage.isNotEmpty()) {
                next = if (wasConfirmed) {
                    next.copy(
                        errorMessage = toastMessage,
                        lastDisconnectDeviceId = lastDevId,
                        lastDisconnectReason = toastMessage,
                    )
                } else {
                    next.copy(
                        errorMessage = toastMessage,
                        lastErrorDeviceId = lastDevId,
                        lastErrorCategory = errorCategory,
                    )
                }
            }
            next
        }
        if (jobToJoin != null || handleToDestroy != 0L) {
            cleanupScope.launch {
                sessionLifecycleMutex.withLock {
                    jobToJoin?.cancelAndJoin()
                    if (handleToDestroy != 0L) {
                        PlayfastNative.nativeDestroySession(handleToDestroy)
                    }
                }
            }
        }
    }

    private fun startPollingLoop(handle: Long) {
        val job = viewModelScope.launch(Dispatchers.IO, start = CoroutineStart.LAZY) {
            var tick = 0
            while (isActive && sessionHandle == handle) {
                val now = System.currentTimeMillis()
                // 高频轮询远端光标形状与相对模式（pf_cursor_shape 不包含坐标，位置由本地触控引擎追踪）
                val cursor = PlayfastNative.pollCursor(handle, lastCursorSerial, cursorRgbaScratch)
                if (cursor != null) {
                    lastCursorSerial = cursor.serial
                    if (cursor.hasShape) cursorBitmapCache.update(cursor)
                    touchEngine.remoteRelativeMode = cursor.relativeMode
                    _sessionState.update {
                        it.copy(
                            cursorVisible = cursor.visible,
                            cursorX = touchEngine.cursorX,
                            cursorY = touchEngine.cursorY,
                        )
                    }
                }

                // 轮询 AI 隧道消息（非阻塞，每次最多消费 32 条避免终态突发包滞后）
                var drained = 0
                while (drained < 32) {
                    val frame = PlayfastNative.agentRecv(handle) ?: break
                    val fx = synchronized(agentLock) {
                        agentReducer.onTunnelMessage(frame.kind, frame.payloadUtf8, now)
                    }
                    applyAgentEffects(handle, fx)
                    drained++
                }
                synchronized(agentLock) {
                    agentReducer.tickExpiry(now)
                }
                if (drained > 0) {
                    val snapNotice = synchronized(agentLock) {
                        agentReducer.state.saveNotice to agentReducer.state.saveNoticeOk
                    }
                    _homeState.update { cur ->
                        if (
                            (cur.agentSaveNotice == "正在同步到被控端…" || snapNotice.first.isNotEmpty()) &&
                            (cur.agentSaveNotice != snapNotice.first || cur.agentSaveNoticeOk != snapNotice.second)
                        ) {
                            cur.copy(agentSaveNotice = snapNotice.first, agentSaveNoticeOk = snapNotice.second)
                        } else {
                            cur
                        }
                    }
                }

                // 每 ~200 ms 同步统计、显示器、剪贴板
                if (tick % 12 == 0) {
                    val stats = PlayfastNative.getStats(handle)
                    if (stats.frameWidth > 0 && stats.frameHeight > 0) {
                        touchEngine.remoteWidth = stats.frameWidth
                        touchEngine.remoteHeight = stats.frameHeight
                    }
                    if (stats.connected && !confirmedCurrentSession) {
                        val effectivePeerId = stats.peerDeviceId.ifBlank { if (currentServerMode) currentTarget else "" }
                        if (effectivePeerId.isNotEmpty()) {
                            confirmedCurrentSession = true
                            currentPeerDeviceId = effectivePeerId
                            if (stats.peerCertFingerprint.isNotBlank()) {
                                currentPeerFingerprint = stats.peerCertFingerprint
                            }
                            val saved = historyRepo.confirmConnected(
                                deviceId = effectivePeerId,
                                plainAccessCode = currentAccessCode,
                                hostName = stats.peerHostName,
                                platform = stats.peerPlatform,
                                certFingerprint = stats.peerCertFingerprint,
                                directAddress = if (!currentServerMode) currentTarget else "",
                            )
                            val merged = rebuildMergedDevices(saved, liveAccountDevices)
                            _homeState.update { it.copy(devices = merged) }
                            syncActiveSessionUnlockMeta(merged)
                        }
                    }
                    if (stats.lastErrorCode < 0) {
                        val failure = PlayfastClientNative.classifySessionFailure(
                            errorCode = stats.lastErrorCode,
                            rawDetail = stats.lastErrorText,
                            directIp = !currentServerMode,
                            authenticated = confirmedCurrentSession,
                            pathSwitching = _sessionState.value.connectionSwitching,
                            switchingToRelay = currentForceRelay,
                        )
                        handleAuthFailureIfNeeded(failure.shouldInvalidateSavedCode, currentSavedDeviceId)
                        val devId = currentPeerDeviceId.ifBlank { currentSavedDeviceId }
                        val wasAuth = confirmedCurrentSession
                        launch(Dispatchers.Main) {
                            disconnectIfCurrent(
                                expectedHandle = handle,
                                toastMessage = failure.userMessage,
                                errorCategory = failure.category,
                                wasAuthenticated = wasAuth,
                                deviceId = devId,
                            )
                        }
                        return@launch
                    }

                    val (activeIdx, displays) = PlayfastNative.getDisplays(handle)
                    if (displays.isNotEmpty()) {
                        val effView = computeEffectiveView(
                            _sessionState.value.resolutionMode,
                            touchEngine.viewport.scale,
                            displaysOverride = displays,
                            activeIdxOverride = activeIdx,
                        )
                        if (effView != lastAppliedEffectiveView) {
                            lastAppliedEffectiveView = effView
                            PlayfastNative.nativeSetViewSize(handle, effView.first, effView.second)
                        }
                    }
                    var nextModesSnap = _sessionState.value.let {
                        Triple(it.displayModes, it.displayModeModified, it.originalPhysicalWidth to it.originalPhysicalHeight)
                    }
                    if (stats.displayModesSerial > 0 && stats.displayModesSerial != lastDisplayModesSerial) {
                        val dm = PlayfastNative.getDisplayModes(handle)
                        lastDisplayModesSerial = stats.displayModesSerial
                        nextModesSnap = Triple(dm.modes, dm.modified, dm.originalWidth to dm.originalHeight)
                        if (!autoMatchDeviceAppliedForSession &&
                            !dm.modified &&
                            _sessionState.value.resolutionMode == "match_device" &&
                            dm.modes.isNotEmpty()
                        ) {
                            applyMatchDeviceDisplayMode(dm.modes)
                        }
                    }
                    var unlockTransition: Triple<Boolean, Boolean, String>? = null
                    if (!stats.remoteLocked) {
                        autoUnlockAttemptedForLockCycle = false
                        cancelUnlockTimeoutWatchdog()
                        unlockTransition = Triple(false, false, "")
                    } else if (stats.unlockResultSerial > 0 && stats.unlockResultSerial != lastUnlockResultSerial) {
                        lastUnlockResultSerial = stats.unlockResultSerial
                        when (stats.unlockResultStatus) {
                            PlayfastNative.UNLOCK_STATUS_OK, PlayfastNative.UNLOCK_STATUS_NOT_LOCKED -> {
                                cancelUnlockTimeoutWatchdog()
                                unlockTransition = Triple(false, false, "")
                            }
                            PlayfastNative.UNLOCK_STATUS_UNSUPPORTED -> {
                                cancelUnlockTimeoutWatchdog()
                                unlockTransition = Triple(false, true, "被控端未启用系统服务，无法解锁锁屏")
                            }
                            PlayfastNative.UNLOCK_STATUS_BUSY -> {
                                unlockTransition = Triple(true, false, "正在解锁…")
                                armUnlockTimeoutWatchdog(handle, stats.unlockResultSerial)
                            }
                            else -> {
                                cancelUnlockTimeoutWatchdog()
                                unlockTransition = Triple(false, true, "解锁失败，请检查密码")
                            }
                        }
                    }
                    // 仅在前台获焦时读取远端剪贴板写入本机
                    val clip = PlayfastNative.pollClipboard(handle, lastClipboardSerial)
                    if (clip != null) {
                        lastClipboardSerial = clip.serial
                        echoFilter.noteRemoteWrite(clip.text, now)
                        launch(Dispatchers.Main) {
                            runCatching {
                                clipboardManager.setPrimaryClip(ClipData.newPlainText("Playfast", clip.text))
                            }
                        }
                    }

                    val stage = PlayfastClientNative.computeConnectionStageStr(
                        hasActiveSession = true,
                        authenticated = stats.connected || confirmedCurrentSession,
                        frameReady = stats.frameWidth > 0 && stats.frameHeight > 0,
                    )
                    val blockText = PlayfastClientNative.formatInputBlockMessageStr(
                        blocked = stats.remoteInputBlocked,
                        reason = stats.remoteInputBlockReason,
                        remainingMs = stats.remoteInputBlockRemainingMs,
                    )
                    var shouldAutoUnlock = false
                    _sessionState.update { cur ->
                        val nextBusy = unlockTransition?.first ?: cur.unlockBusy
                        val nextErr = unlockTransition?.second ?: cur.unlockError
                        val nextText = unlockTransition?.third ?: cur.unlockStatusText
                        val latestAgent = synchronized(agentLock) { agentReducer.state }
                        val nextUserUtterance = if (latestAgent.captionRole == "user" && latestAgent.captionText.isNotBlank()) {
                            latestAgent.captionText
                        } else {
                            cur.lastUserUtterance
                        }
                        shouldAutoUnlock = stats.connected && stats.remoteLocked && stats.remoteCanUnlock &&
                            !nextBusy && !autoUnlockAttemptedForLockCycle &&
                            cur.hasUnlockSecret && cur.autoUnlockEnabled
                        cur.copy(
                            connectionStage = stage,
                            inputBlockText = blockText,
                            stats = stats,
                            displays = displays,
                            activeDisplayIndex = activeIdx,
                            displayModes = nextModesSnap.first,
                            displayModeModified = nextModesSnap.second,
                            originalPhysicalWidth = nextModesSnap.third.first,
                            originalPhysicalHeight = nextModesSnap.third.second,
                            unlockBusy = nextBusy,
                            unlockError = nextErr,
                            unlockStatusText = nextText,
                            agentState = latestAgent,
                            lastUserUtterance = nextUserUtterance,
                            nowMs = now,
                        )
                    }

                    // 默认自动解锁（单次锁屏周期仅自动尝试 1 次，防止密码变更导致账号锁定）
                    if (shouldAutoUnlock) {
                        autoUnlockAttemptedForLockCycle = true
                        unlockRemoteNow(false)
                    }
                } else {
                    _sessionState.update {
                        val latestAgent = synchronized(agentLock) { agentReducer.state }
                        val nextUserUtterance = if (latestAgent.captionRole == "user" && latestAgent.captionText.isNotBlank()) {
                            latestAgent.captionText
                        } else {
                            it.lastUserUtterance
                        }
                        it.copy(
                            agentState = latestAgent,
                            lastUserUtterance = nextUserUtterance,
                            nowMs = now,
                        )
                    }
                }
                tick++
                delay(16)
            }
        }
        val (shouldStart, oldJob) = synchronized(sessionLock) {
            if (sessionHandle == handle) {
                val prev = pollJob
                pollJob = job
                true to prev
            } else {
                false to job
            }
        }
        oldJob?.cancel()
        if (shouldStart) {
            job.start()
        }
    }

    private fun applyAgentEffects(handle: Long, effects: List<AgentSideEffect>) {
        for (fx in effects) {
            when (fx) {
                is AgentSideEffect.SendTunnel -> PlayfastNative.agentSend(handle, fx.kind, fx.json)
                is AgentSideEffect.SetMicActive -> {
                    val ok = PlayfastNative.nativeSetAgentMicActive(handle, fx.on)
                    if (fx.on && !ok) {
                        val (rollbackFx, rollbackState) = synchronized(agentLock) {
                            agentReducer.onMicError(System.currentTimeMillis()) to agentReducer.state
                        }
                        _sessionState.update { it.copy(agentState = rollbackState) }
                        for (rfx in rollbackFx) {
                            when (rfx) {
                                is AgentSideEffect.SendTunnel -> PlayfastNative.agentSend(handle, rfx.kind, rfx.json)
                                is AgentSideEffect.SetMicActive -> PlayfastNative.nativeSetAgentMicActive(handle, rfx.on)
                                is AgentSideEffect.SpeakTts -> viewModelScope.launch(Dispatchers.Main.immediate) {
                                    onSpeakTts?.invoke(rfx.text, rfx.rate)
                                }
                                AgentSideEffect.StopTts -> viewModelScope.launch(Dispatchers.Main.immediate) {
                                    onStopTts?.invoke()
                                }
                            }
                        }
                    }
                }
                is AgentSideEffect.SpeakTts -> viewModelScope.launch(Dispatchers.Main.immediate) {
                    onSpeakTts?.invoke(fx.text, fx.rate)
                }
                AgentSideEffect.StopTts -> viewModelScope.launch(Dispatchers.Main.immediate) {
                    onStopTts?.invoke()
                }
            }
        }
    }

    fun onSurfaceAvailable(surface: Surface, width: Int, height: Int) {
        latestSurface = surface
        lastViewW = width
        lastViewH = height
        touchEngine.viewWidth = width.toFloat()
        touchEngine.viewHeight = height.toFloat()
        _sessionState.update { it.copy(localScreenWidth = width, localScreenHeight = height) }
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetSurface(h, surface)
            val eff = computeEffectiveView(_sessionState.value.resolutionMode, touchEngine.viewport.scale)
            lastAppliedEffectiveView = eff
            PlayfastNative.nativeSetViewSize(h, eff.first, eff.second)
        }
    }

    fun onSurfaceDestroyed() {
        latestSurface = null
        val h = sessionHandle
        if (h != 0L) {
            // 同步解绑 ANativeWindow*，杜绝 Surface 销毁后悬空引用，保持 QUIC 会话不断连。
            PlayfastNative.nativeSetSurface(h, null)
        }
    }

    fun onWindowFocusChanged(hasFocus: Boolean) {
        _sessionState.update { it.copy(hasWindowFocus = hasFocus) }
        if (hasFocus && sessionHandle != 0L) {
            // Android 10+ 仅在获焦时可读剪贴板：自动检查并防回声同步一次。
            pushLocalClipboard(silent = true)
        }
    }

    fun onHostStop() {
        hostForeground = false
        stopAccountDeviceWatchLoop()
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetAudioActive(h, false)
            if (synchronized(agentLock) { agentReducer.state.pttRecording }) {
                finishAgentPushToTalk(cancelled = true)
            } else {
                PlayfastNative.nativeSetAgentMicActive(h, false)
            }
        }
    }

    fun setLocalInputCaptured(captured: Boolean) {
        if (captured) {
            releaseAllStickyModifiers()
        }
        _sessionState.update { if (it.localInputCaptured == captured) it else it.copy(localInputCaptured = captured) }
    }

    fun onHostStart() {
        hostForeground = true
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetAudioActive(h, true)
        }
        if (prefsRepo.load().isAccountLoggedIn && accountWatchJob?.isActive != true) {
            startAccountDeviceWatchLoop(verifyFirst = false)
        }
    }

    fun toggleTouchMode() {
        val next = if (touchEngine.mode == TouchMode.TOUCHPAD) TouchMode.DIRECT else TouchMode.TOUCHPAD
        touchEngine.mode = next
        _sessionState.update { it.copy(touchMode = next) }
        showToast(if (next == TouchMode.TOUCHPAD) "已切换至触控板模式" else "已切换至直触模式", "info")
    }

    fun resetZoom() {
        touchEngine.resetZoom()
    }

    fun isOneToOneZoom(): Boolean = touchEngine.isNearOneToOne()

    fun toggleOneToOneZoom() {
        if (touchEngine.isNearOneToOne()) {
            touchEngine.resetZoom()
            showToast("已恢复适应窗口", "info")
        } else {
            touchEngine.setOneToOneZoom()
            showToast("已切换至 1:1", "info")
        }
    }

    fun toggleMute() {
        val h = sessionHandle
        val next = !_sessionState.value.muted
        if (h != 0L) PlayfastNative.nativeSetAudioMuted(h, next)
        _sessionState.update { it.copy(muted = next) }
    }

    fun togglePrivacyScreen() {
        val h = sessionHandle
        val snap = _sessionState.value
        if (h == 0L || !snap.stats.privacyScreenSupported) return
        val next = !snap.stats.privacyScreenEnabled
        val rc = PlayfastNative.nativeSetPrivacyScreen(h, next)
        if (rc == PlayfastNative.PF_OK) {
            showToast(if (next) "已开启隐私屏" else "已关闭隐私屏", "ok")
        } else {
            showToast("切换隐私屏失败", "warn")
        }
    }

    fun selectDisplay(index: Int) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSelectDisplay(h, index)
    }

    fun cycleNextDisplay() {
        val list = _sessionState.value.displays
        if (list.size <= 1) return
        val curPos = list.indexOfFirst { it.index == _sessionState.value.activeDisplayIndex }
            .let { if (it >= 0) it else 0 }
        val nextPos = (curPos + 1) % list.size
        val nextDisp = list[nextPos]
        selectDisplay(nextDisp.index)
        showToast("已切换至屏 ${nextPos + 1}/${list.size}", "info")
    }

    fun selectCodec(codec: Int) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSelectFormat(h, codec)
    }

    fun toggleStickyModifier(scancode: Int) {
        val s = _sessionState.value
        val cur = when (scancode) {
            HidKeyMap.SC_LCTRL -> s.stickyCtrl
            HidKeyMap.SC_LALT -> s.stickyAlt
            HidKeyMap.SC_LSHIFT -> s.stickyShift
            HidKeyMap.SC_LGUI -> s.stickyWin
            else -> false
        }
        val next = !cur
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSendKey(h, scancode, next, 0)
        _sessionState.update {
            when (scancode) {
                HidKeyMap.SC_LCTRL -> it.copy(stickyCtrl = next)
                HidKeyMap.SC_LALT -> it.copy(stickyAlt = next)
                HidKeyMap.SC_LSHIFT -> it.copy(stickyShift = next)
                HidKeyMap.SC_LGUI -> it.copy(stickyWin = next)
                else -> it
            }
        }
    }

    fun tapHidKey(scancode: Int) {
        val h = sessionHandle
        if (h == 0L || scancode <= 0) return
        PlayfastNative.nativeSendKey(h, scancode, true, 0)
        PlayfastNative.nativeSendKey(h, scancode, false, 0)
        releaseAllStickyModifiers()
    }

    fun sendRawKey(hidScancode: Int, pressed: Boolean, flags: Int = 0) {
        val h = sessionHandle
        if (h != 0L && hidScancode > 0) {
            PlayfastNative.nativeSendKey(h, hidScancode, pressed, flags)
            if (!pressed) releaseAllStickyModifiers()
        }
    }

    fun sendKeyCombo(vararg scancodes: Int) {
        val h = sessionHandle
        if (h == 0L || scancodes.isEmpty()) return
        for (sc in scancodes) PlayfastNative.nativeSendKey(h, sc, true, 0)
        for (sc in scancodes.reversed()) PlayfastNative.nativeSendKey(h, sc, false, 0)
    }

    fun sendTextAndPaste(text: String, pasteViaCtrlV: Boolean) {
        val h = sessionHandle
        if (h == 0L || text.isEmpty()) return
        val hasNonAscii = text.any { it.code > 127 }
        if (!hasNonAscii && !pasteViaCtrlV) {
            for (ch in text) {
                val mapped = HidKeyMap.fromAsciiChar(ch) ?: continue
                if (mapped.second) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LSHIFT, true, 0)
                PlayfastNative.nativeSendKey(h, mapped.first, true, 0)
                PlayfastNative.nativeSendKey(h, mapped.first, false, 0)
                if (mapped.second) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LSHIFT, false, 0)
            }
        } else {
            PlayfastNative.sendClipboardText(h, text)
            if (pasteViaCtrlV) {
                viewModelScope.launch(Dispatchers.IO) {
                    delay(80)
                    sendKeyCombo(HidKeyMap.SC_LCTRL, HidKeyMap.SC_V)
                }
            }
        }
    }

    fun pushLocalClipboard(silent: Boolean = false) {
        val h = sessionHandle
        if (h == 0L) return
        val text = runCatching {
            val clip = clipboardManager.primaryClip
            if (clip != null && clip.itemCount > 0) clip.getItemAt(0).coerceToText(getApplication()).toString() else ""
        }.getOrDefault("")
        if (text.isEmpty()) {
            if (!silent) showToast("本机剪贴板为空", "warn")
            return
        }
        val now = System.currentTimeMillis()
        if (silent && !echoFilter.shouldEmitLocalChange(text, now)) return
        PlayfastNative.sendClipboardText(h, text)
        if (!silent) showToast("已推送本机剪贴板", "ok")
    }

    fun pullRemoteClipboard() {
        val h = sessionHandle
        if (h == 0L) return
        val clip = PlayfastNative.pollClipboard(h, 0L)
        if (clip != null && clip.text.isNotEmpty()) {
            lastClipboardSerial = clip.serial
            echoFilter.noteRemoteWrite(clip.text, System.currentTimeMillis())
            runCatching { clipboardManager.setPrimaryClip(ClipData.newPlainText("Playfast", clip.text)) }
            showToast("已拉取远端剪贴板", "ok")
        } else {
            showToast("远端剪贴板为空", "warn")
        }
    }

    fun releaseAllStickyModifiers() {
        val h = sessionHandle
        val s = _sessionState.value
        if (h != 0L) {
            if (s.stickyCtrl) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LCTRL, false, 0)
            if (s.stickyAlt) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LALT, false, 0)
            if (s.stickyShift) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LSHIFT, false, 0)
            if (s.stickyWin) PlayfastNative.nativeSendKey(h, HidKeyMap.SC_LGUI, false, 0)
        }
        _sessionState.update { it.copy(stickyCtrl = false, stickyAlt = false, stickyShift = false, stickyWin = false) }
    }

    fun sendPointerRelative(dx: Float, dy: Float) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSendPointerRelative(h, dx, dy)
    }

    fun sendPointerButton(button: Int, pressed: Boolean) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSendPointerButton(h, button, pressed)
    }

    fun sendPointerWheel(dx: Float, dy: Float) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSendPointerWheel(h, dx, dy)
    }

    fun saveAgentSettings(req: AgentSettingsSaveRequest) {
        val saved = agentSettingsRepo.save(
            dialect = req.dialect,
            url = req.url,
            model = req.model,
            plainApiKey = req.apiKey,
            clearApiKey = req.clearApiKey,
            asrMode = req.asrMode,
            asrProfile = req.asrProfile,
            asrEndpoint = req.asrEndpoint,
            asrModel = req.asrModel,
            plainAsrApiKey = req.asrApiKey,
            clearAsrApiKey = req.clearAsrApiKey,
            captureMaxEdge = req.captureMaxEdge,
            captureJpegQuality = req.captureJpegQuality,
            virtualCursor = req.virtualCursor,
            routeRepliesToCaptions = req.routeRepliesToCaptions,
            ttsEnabled = req.ttsEnabled,
            deviceTarget = req.deviceTarget,
            displayTarget = req.displayTarget,
            maxStepsPerTask = req.maxStepsPerTask,
            contextMaxTokens = req.contextMaxTokens,
            remoteEscStop = req.remoteEscStop,
            channels = req.channels,
            channelPlainKeys = req.channelPlainKeys,
            channelClearKeys = req.channelClearKeys,
            fastProviderId = req.fastProviderId,
            fastModel = req.fastModel,
            fastReasoningEffort = req.fastReasoningEffort,
            slowMode = req.slowMode,
            slowProviderId = req.slowProviderId,
            slowModel = req.slowModel,
            slowReasoningEffort = req.slowReasoningEffort,
            playbookEnabled = req.playbookEnabled,
        )
        synchronized(agentLock) {
            agentReducer.updateSettingsMeta(
                isConfigured = saved.isConfigured,
                virtualCursor = saved.virtualCursor,
                routeRepliesToCaptions = saved.routeRepliesToCaptions,
                ttsEnabled = saved.ttsEnabled,
                displayTarget = saved.displayTarget,
            )
        }
        val h = sessionHandle
        if (h != 0L) {
            val fx = synchronized(agentLock) { agentReducer.syncUpdatedConfig(System.currentTimeMillis()) }
            applyAgentEffects(h, fx)
            val snap = synchronized(agentLock) { agentReducer.state }
            _sessionState.update { it.copy(agentSettings = saved, agentState = snap) }
            _homeState.update {
                it.copy(
                    agentSettings = saved,
                    agentSaveNotice = snap.saveNotice,
                    agentSaveNoticeOk = snap.saveNoticeOk,
                )
            }
        } else {
            _homeState.update {
                it.copy(
                    agentSettings = saved,
                    agentSaveNotice = "已保存",
                    agentSaveNoticeOk = true,
                )
            }
        }
    }

    fun onToolbarAiClicked() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.onToolbarAiClicked() }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun toggleAgentExpand() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.setBarExpanded(!agentReducer.state.barExpanded) }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun toggleAgentDrawer(kind: String) {
        val snap = synchronized(agentLock) {
            agentReducer.toggleDrawer(kind)
            agentReducer.state
        }
        _sessionState.update { it.copy(agentState = snap) }
    }

    fun setAgentLive(on: Boolean) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.setLive(on, System.currentTimeMillis()) }
        applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun startAgentPushToTalk() {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.startPushToTalk(System.currentTimeMillis()) }
        applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun finishAgentPushToTalk(cancelled: Boolean = false) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) {
            agentReducer.finishPushToTalk(System.currentTimeMillis(), cancelled = cancelled)
        }
        applyAgentEffects(h, fx)
        if (!cancelled) {
            val peak = PlayfastNative.nativeGetLastAgentMicPeak(h)
            if (peak in 0..8) {
                val silenceFx = synchronized(agentLock) {
                    agentReducer.onMicSilenceDetected(System.currentTimeMillis())
                }
                applyAgentEffects(h, silenceFx)
            }
        }
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun showSessionToast(text: String, kind: String = "info") = showToast(text, kind)

    fun sendAgentText(text: String) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.sendText(text, System.currentTimeMillis()) }
        applyAgentEffects(h, fx)
        val trimmed = text.trim()
        _sessionState.update {
            it.copy(
                agentState = synchronized(agentLock) { agentReducer.state },
                lastUserUtterance = if (trimmed.isNotEmpty()) trimmed else it.lastUserUtterance,
            )
        }
    }

    fun setAgentGoal(text: String, startNow: Boolean = true) {
        val h = sessionHandle
        val fx = synchronized(agentLock) {
            agentReducer.setGoal(text, startNow = startNow, nowMs = System.currentTimeMillis())
        }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun pauseAgentGoal() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.pauseGoal() }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun resumeAgentGoal() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.resumeGoal(System.currentTimeMillis()) }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun toggleAgentGoalRunning() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.toggleGoalRunning(System.currentTimeMillis()) }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun clearAgentGoal() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.clearGoal() }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun stopAgentTask(pauseLive: Boolean = true) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) {
            agentReducer.stopTask(pauseLive = pauseLive, nowMs = System.currentTimeMillis())
        }
        applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun clearAgentReply() {
        val snap = synchronized(agentLock) {
            agentReducer.clearReply()
            agentReducer.state
        }
        _sessionState.update { it.copy(agentState = snap, lastUserUtterance = "") }
    }

    fun clearAgentInk() {
        val snap = synchronized(agentLock) {
            agentReducer.clearInk()
            agentReducer.state
        }
        _sessionState.update { it.copy(agentState = snap) }
    }

    fun clearAgentCompletedTasks() {
        val snap = synchronized(agentLock) {
            agentReducer.clearCompletedTasks()
            agentReducer.state
        }
        _sessionState.update { it.copy(agentState = snap) }
    }

    fun rerunAgentTask(title: String) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.rerunTask(title, System.currentTimeMillis()) }
        applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun resolveSavedAgentChannelKey(channelId: String): String =
        agentSettingsRepo.decryptChannelApiKey(channelId)

    fun undoAgentPlaybookToast() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.undoPlaybookEntry() }
        if (h != 0L) applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun dismissAgentPlaybookToast() {
        synchronized(agentLock) { agentReducer.dismissPlaybookToast() }
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
    }

    fun clearAgentPlaybook() {
        val h = sessionHandle
        val fx = synchronized(agentLock) { agentReducer.clearPlaybook() }
        if (h != 0L) applyAgentEffects(h, fx)
        val snap = synchronized(agentLock) { agentReducer.state }
        _sessionState.update { it.copy(agentState = snap) }
        _homeState.update {
            it.copy(
                agentSaveNotice = snap.saveNotice,
                agentSaveNoticeOk = snap.saveNoticeOk,
            )
        }
    }

    fun setAgentVirtualCursor(on: Boolean) {
        val saved = agentSettingsRepo.updateQuickToggle(virtualCursor = on)
        synchronized(agentLock) {
            agentReducer.updateSettingsMeta(
                isConfigured = saved.isConfigured,
                virtualCursor = saved.virtualCursor,
                routeRepliesToCaptions = saved.routeRepliesToCaptions,
                ttsEnabled = saved.ttsEnabled,
                displayTarget = saved.displayTarget,
            )
        }
        val h = sessionHandle
        if (h != 0L) {
            val fx = synchronized(agentLock) {
                agentReducer.pushPartialConfig(JSONObject().put("virtual_cursor", on))
            }
            applyAgentEffects(h, fx)
        }
        _homeState.update { it.copy(agentSettings = saved) }
        _sessionState.update {
            it.copy(
                agentSettings = saved,
                agentState = synchronized(agentLock) { agentReducer.state },
            )
        }
    }

    fun setAgentRouteCaptions(on: Boolean) {
        val saved = agentSettingsRepo.updateQuickToggle(routeRepliesToCaptions = on)
        val snap = synchronized(agentLock) {
            agentReducer.updateSettingsMeta(
                isConfigured = saved.isConfigured,
                virtualCursor = saved.virtualCursor,
                routeRepliesToCaptions = saved.routeRepliesToCaptions,
                ttsEnabled = saved.ttsEnabled,
                displayTarget = saved.displayTarget,
            )
            agentReducer.state
        }
        _homeState.update { it.copy(agentSettings = saved) }
        _sessionState.update { it.copy(agentSettings = saved, agentState = snap) }
    }

    fun setAgentTtsEnabled(on: Boolean) {
        if (!on) onStopTts?.invoke()
        val saved = agentSettingsRepo.updateQuickToggle(ttsEnabled = on)
        synchronized(agentLock) {
            agentReducer.updateSettingsMeta(
                isConfigured = saved.isConfigured,
                virtualCursor = saved.virtualCursor,
                routeRepliesToCaptions = saved.routeRepliesToCaptions,
                ttsEnabled = saved.ttsEnabled,
                displayTarget = saved.displayTarget,
            )
        }
        val h = sessionHandle
        if (h != 0L) {
            val fx = synchronized(agentLock) {
                agentReducer.pushPartialConfig(JSONObject().put("tts", JSONObject().put("enabled", on)))
            }
            applyAgentEffects(h, fx)
        }
        _homeState.update { it.copy(agentSettings = saved) }
        _sessionState.update {
            it.copy(
                agentSettings = saved,
                agentState = synchronized(agentLock) { agentReducer.state },
            )
        }
    }

    fun setAgentDisplayTarget(target: String) {
        val norm = target.trim().ifEmpty { "auto" }
        val saved = agentSettingsRepo.updateQuickToggle(displayTarget = norm)
        synchronized(agentLock) {
            agentReducer.updateSettingsMeta(
                isConfigured = saved.isConfigured,
                virtualCursor = saved.virtualCursor,
                routeRepliesToCaptions = saved.routeRepliesToCaptions,
                ttsEnabled = saved.ttsEnabled,
                displayTarget = saved.displayTarget,
            )
        }
        val h = sessionHandle
        if (h != 0L) {
            val fx = synchronized(agentLock) {
                agentReducer.pushPartialConfig(JSONObject().put("display_target", norm))
            }
            applyAgentEffects(h, fx)
        }
        _homeState.update { it.copy(agentSettings = saved) }
        _sessionState.update {
            it.copy(
                agentSettings = saved,
                agentState = synchronized(agentLock) { agentReducer.state },
            )
        }
    }

    fun onTtsSpeakingChanged(speaking: Boolean) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.onTtsSpeakingChanged(speaking) }
        applyAgentEffects(h, fx)
    }

    private fun dispatchTouchEvent(ev: TouchInputEvent) {
        val h = sessionHandle
        when (ev) {
            is TouchInputEvent.PointerMotion -> {
                if (h != 0L) PlayfastNative.nativeSendPointerMotion(h, ev.x, ev.y)
                _sessionState.update { it.copy(cursorX = ev.x, cursorY = ev.y) }
            }
            is TouchInputEvent.PointerRelative -> if (h != 0L) PlayfastNative.nativeSendPointerRelative(h, ev.dx, ev.dy)
            is TouchInputEvent.PointerButton -> if (h != 0L) PlayfastNative.nativeSendPointerButton(h, ev.button, ev.pressed)
            is TouchInputEvent.PointerWheel -> if (h != 0L) PlayfastNative.nativeSendPointerWheel(h, ev.dx, ev.dy)
            is TouchInputEvent.ViewportChanged -> {
                _sessionState.update { it.copy(viewport = ev.transform) }
                if (h != 0L && lastViewW > 0 && lastViewH > 0) {
                    val eff = computeEffectiveView(_sessionState.value.resolutionMode, ev.transform.scale)
                    lastAppliedEffectiveView = eff
                    PlayfastNative.nativeSetViewSize(h, eff.first, eff.second)
                }
            }
            TouchInputEvent.HapticTick -> Unit
        }
    }

    private fun showToast(text: String, kind: String = "ok") {
        _sessionState.update { it.copy(statusToast = text, statusToastKind = kind) }
        viewModelScope.launch {
            delay(2000)
            _sessionState.update { s -> if (s.statusToast == text) s.copy(statusToast = "") else s }
        }
    }

    override fun onCleared() {
        appUpdateCancelFlag?.set(true)
        stopAccountDeviceWatchLoop()
        runCatching { connectivityManager.unregisterNetworkCallback(networkCallback) }
        cancelUnlockTimeoutWatchdog()
        val (jobToJoin, handleToDestroy) = detachSessionLocked()
        onStopTts?.invoke()
        cleanupScope.launch {
            sessionLifecycleMutex.withLock {
                jobToJoin?.cancelAndJoin()
                if (handleToDestroy != 0L) {
                    PlayfastNative.nativeDestroySession(handleToDestroy)
                }
            }
            synchronized(agentLock) {
                agentReducer.close()
            }
        }
        super.onCleared()
    }
}
