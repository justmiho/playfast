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
import com.playfast.android.data.AgentSettingsRepository
import com.playfast.android.data.AppUpdateClient
import com.playfast.android.data.AppUpdateLogic
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.DeviceHistoryRepository
import com.playfast.android.data.ManifestCheckResult
import com.playfast.android.data.SavedDevice
import com.playfast.android.data.ServerAddressParser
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

data class SessionUiState(
    val active: Boolean = false,
    val targetLabel: String = "",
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
    val agentState: AgentUiState = AgentUiState(),
    val agentSettings: AgentSettings = AgentSettings(),
    val nowMs: Long = 0L,
    val hasWindowFocus: Boolean = true,
    val localInputCaptured: Boolean = false,
    val statusToast: String = "",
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
        runCatching { PlayfastNative.nativeVersionString() }.getOrDefault("0.1.0")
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
            val hasRelay = hasBuiltinServer || prefs.hasCustomServer
            HomeUiState(
                serverPrefs = if (!hasRelay && prefs.serverMode) prefs.copy(serverMode = false) else prefs,
                hasBuiltinServer = hasBuiltinServer,
                builtinServerAddress = builtinServerAddress,
                codecReport = codecReport,
                devices = historyRepo.load(),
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
    @Volatile private var currentPeerDeviceId: String = ""
    @Volatile private var currentPeerFingerprint: String = ""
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
                _sessionState.update { it.copy(networkNotice = "网络已切换至 $tag，正在保持加密会话…") }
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
                _sessionState.update { it.copy(networkNotice = "当前网络暂不可用，等待重连…") }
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
    }

    fun clearHomeError() {
        _homeState.update { it.copy(errorMessage = "") }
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
        }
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
    }

    fun updateControlDefaults(defaultTouchpad: Boolean, defaultMuted: Boolean) {
        val next = prefsRepo.saveControlDefaults(defaultTouchpad, defaultMuted)
        _homeState.update { it.copy(serverPrefs = next) }
    }

    fun saveNetworkSettings(
        customAddr: String,
        customKey: String,
        clearCustom: Boolean,
        forceRelay: Boolean,
    ): String {
        val cur = prefsRepo.load()
        val trimmedAddr = customAddr.trim()
        val trimmedKey = customKey.trim()

        if (clearCustom || trimmedAddr.isEmpty()) {
            if (!clearCustom && trimmedKey.isNotEmpty()) {
                return "请输入服务器地址"
            }
            val next = prefsRepo.save(
                serverMode = if (hasBuiltinServer) cur.serverMode else false,
                customAddressOrBundle = "",
                plainCustomKey = "",
                clearCustomServer = true,
                forceRelay = forceRelay,
                defaultTouchpadMode = cur.defaultTouchpadMode,
                defaultMuted = cur.defaultMuted,
                themeMode = cur.themeMode,
            )
            _homeState.update { it.copy(serverPrefs = next, errorMessage = "") }
            return ""
        }

        val (embeddedKey, parsedAddr) = ServerAddressParser.splitKeyAndAddress(trimmedAddr)
        if (parsedAddr.isEmpty() || parsedAddr.any { it == '@' || it.code <= 0x20 || it.code == 0x7F }) {
            return "请检查服务器地址格式（示例：host:36881）"
        }
        if (embeddedKey.isNotEmpty() && trimmedKey.isNotEmpty() && embeddedKey != trimmedKey) {
            return "地址中附带的密钥与下方填写的服务器 KEY 不一致"
        }
        val effectivePlainKey = embeddedKey.ifEmpty { trimmedKey }
        if (effectivePlainKey.isNotEmpty()) {
            if (!ServerAddressParser.isValidServerKey(effectivePlainKey)) {
                return "请检查服务器密钥格式，pfk_ 后应为 32 位字母或数字"
            }
        } else {
            val existingPlain = if (cur.hasCustomServer) prefsRepo.decryptCustomServerKey(cur) else ""
            if (existingPlain.isEmpty()) {
                return if (cur.hasCustomServer) {
                    "原保存的服务器密钥已失效，请重新输入服务器 KEY"
                } else {
                    "请输入服务器 KEY（pfk_ 开头）"
                }
            }
            if (!ServerAddressParser.isValidServerKey(existingPlain)) {
                return "已保存的服务器密钥格式无效，请重新输入（pfk_ 后应为 32 位字母或数字）"
            }
        }

        val next = prefsRepo.save(
            serverMode = true,
            customAddressOrBundle = trimmedAddr,
            plainCustomKey = trimmedKey,
            clearCustomServer = false,
            forceRelay = forceRelay,
            defaultTouchpadMode = cur.defaultTouchpadMode,
            defaultMuted = cur.defaultMuted,
            themeMode = cur.themeMode,
        )
        if (effectivePlainKey.isNotEmpty() && (!next.hasCustomServer || prefsRepo.decryptCustomServerKey(next) != effectivePlainKey)) {
            return "本地密钥加密保存失败，请重试"
        }
        _homeState.update { it.copy(serverPrefs = next, errorMessage = "") }
        return ""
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
                                    statusText = "当前已是最新版本（v${result.currentVersion}）",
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
                        val sizeMb = if (result.sizeBytes > 0L) {
                            "（%.1f MB）".format(result.sizeBytes.toDouble() / (1024.0 * 1024.0))
                        } else {
                            ""
                        }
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
                                        "新版本 v${result.version} 已下载并通过 SHA-256 校验，可立即安装"
                                    } else {
                                        "发现新版本 v${result.version}$sizeMb"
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
                                        statusText = if (pct >= 100) "正在校验 SHA-256…" else "正在下载 v${cur.latestVersion}（$pct%）",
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

    fun saveServerSettings(
        serverMode: Boolean,
        customAddr: String,
        customKey: String,
        clearCustom: Boolean,
        forceRelay: Boolean,
        defaultTouchpad: Boolean,
        defaultMuted: Boolean,
    ) {
        val next = prefsRepo.save(
            serverMode = serverMode,
            customAddressOrBundle = customAddr,
            plainCustomKey = customKey,
            clearCustomServer = clearCustom,
            forceRelay = forceRelay,
            defaultTouchpadMode = defaultTouchpad,
            defaultMuted = defaultMuted,
        )
        _homeState.update { it.copy(serverPrefs = next, errorMessage = "") }
    }

    fun quickConnectDevice(device: SavedDevice) {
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
        val serverAvailable = hasBuiltinServer || prefs.hasCustomServer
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
                        errorMessage = "当前未配置信令中继服务器：请点击右上角「设置」填写服务器，或在「IP 直连」输入该电脑的局域网 IP（同机模拟器可填 10.0.2.2）",
                    )
                }
            }
        }
    }

    fun removeDevice(device: SavedDevice) {
        val next = historyRepo.remove(device.deviceId)
        _homeState.update { it.copy(devices = next) }
    }

    fun saveDeviceUnlockCredential(deviceId: String, plainSecret: String, unlockKind: String, autoUnlock: Boolean) {
        val next = historyRepo.saveUnlockCredential(deviceId, plainSecret, unlockKind, autoUnlock)
        _homeState.update { it.copy(devices = next) }
        syncActiveSessionUnlockMeta(next)
    }

    fun clearDeviceUnlockCredential(deviceId: String) {
        val next = historyRepo.clearUnlockCredential(deviceId)
        _homeState.update { it.copy(devices = next) }
        syncActiveSessionUnlockMeta(next)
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
                PlayfastNative.PF_ERR_INVALID_ARGUMENT -> "解锁凭据无效或超过 128 字节限制，请重新输入"
                PlayfastNative.PF_ERR_UNSUPPORTED -> "被控端不支持远程解锁，请确认系统服务运行正常"
                PlayfastNative.PF_ERR_BUSY -> "远端正在处理解锁请求，请稍候重试"
                else -> "发送解锁请求失败（错误码 $rc），请重试"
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
                it.copy(unlockError = true, unlockStatusText = "无法读取本地加密解锁凭据，请重新设置")
            }
            return
        }
        val baselineSerial = lastUnlockResultSerial
        val kindInt = if (dev.unlockKind == "pin") PlayfastNative.UNLOCK_KIND_PIN else PlayfastNative.UNLOCK_KIND_PASSWORD
        _sessionState.update {
            it.copy(unlockBusy = true, unlockError = false, unlockStatusText = "正在使用本地凭据解锁远端…")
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
            it.copy(unlockBusy = true, unlockError = false, unlockStatusText = "正在解锁远端…")
        }
        val rc = PlayfastNative.unlockRemote(h, kindInt, plainSecret, sendSas)
        handleUnlockDispatchResult(h, baselineSerial, rc)
    }

    fun sendRemoteCtrlAltDel() {
        val h = sessionHandle
        if (h != 0L && _sessionState.value.stats.remoteCanUnlock) {
            val rc = PlayfastNative.unlockRemote(h, PlayfastNative.UNLOCK_KIND_PASSWORD, "", true)
            if (rc == PlayfastNative.PF_OK) {
                showToast("已发送安全注意序列 (Ctrl+Alt+Del)")
            } else {
                showToast("发送 Ctrl+Alt+Del 失败（错误码 $rc）")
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
        val customKey = if (prefs.hasCustomServer) prefsRepo.decryptCustomServerKey(prefs) else ""
        if (serverMode) {
            when {
                prefs.hasCustomServer && customKey.isEmpty() -> {
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            errorMessage = "本地加密保存的服务器密钥无法解密，请前往「设置 → 网络」重新输入并保存。",
                        )
                    }
                    return
                }
                prefs.hasCustomServer && !ServerAddressParser.isValidServerKey(customKey) -> {
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            errorMessage = "已保存的服务器密钥格式无效（pfk_ 后应为 32 位字母或数字），请前往「设置 → 网络」重新填写。",
                        )
                    }
                    return
                }
                !prefs.hasCustomServer && !hasBuiltinServer -> {
                    _homeState.update {
                        it.copy(
                            connecting = false,
                            errorMessage = "尚未配置信令中继服务器，请前往「设置 → 网络」填写服务器地址与 KEY。",
                        )
                    }
                    return
                }
            }
        }
        _homeState.update { it.copy(connecting = true, errorMessage = "") }

        viewModelScope.launch(Dispatchers.IO) {
            val (initViewW, initViewH) = computeEffectiveView(prefs.resolutionMode, 1f)
            val errOut = IntArray(1)
            val handle = PlayfastNative.nativeCreateSession(
                hostOrId = target,
                accessCode = accessCode,
                certFingerprint = certFingerprint,
                customServerAddress = if (prefs.hasCustomServer) prefs.customServerAddress else "",
                customServerKey = customKey,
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
                    _homeState.update { it.copy(connecting = false, errorMessage = failure.userMessage) }
                    return@launch
                }
                val accepted = sessionLifecycleMutex.withLock {
                    val ok = synchronized(sessionLock) {
                        if (sessionGeneration != connectGen || sessionHandle != 0L) {
                            false
                        } else {
                            sessionHandle = handle
                            currentTarget = target
                            currentAccessCode = accessCode
                            currentCertFingerprint = certFingerprint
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
                            currentPeerDeviceId = if (serverMode) target else ""
                            currentPeerFingerprint = certFingerprint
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

                        _homeState.update { it.copy(connecting = false, errorMessage = "") }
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
        val customKey = if (prefs.hasCustomServer) prefsRepo.decryptCustomServerKey(prefs) else ""
        val target = currentTarget
        val code = currentAccessCode
        val fp = currentCertFingerprint
        val savedId = currentSavedDeviceId
        val wasMuted = snap.muted
        val targetMode = if (forceRelay) SessionStatsSnapshot.CONN_RELAY else SessionStatsSnapshot.CONN_DIRECT
        val notice = if (forceRelay) "正在切换到 UDP 中继…" else "正在切回 P2P 直连…"

        _sessionState.update {
            it.copy(
                connectionSwitching = true,
                connectionSwitchTarget = targetMode,
                stats = SessionStatsSnapshot(),
                networkNotice = notice,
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
                        customServerAddress = if (prefs.hasCustomServer) prefs.customServerAddress else "",
                        customServerKey = customKey,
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
                    launch(Dispatchers.Main) { disconnect(failure.userMessage) }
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
                                networkNotice = if (forceRelay) "已切换至 UDP Relay 中继" else "已切回 P2P 直连",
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
            val found = next.find { it.deviceId == deviceId }
            _homeState.update { it.copy(devices = next, authRetryDevice = found) }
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
            j to h
        }
    }

    private fun disconnectIfCurrent(expectedHandle: Long, toastMessage: String = "") {
        val matches = synchronized(sessionLock) {
            expectedHandle != 0L && sessionHandle == expectedHandle
        }
        if (matches) {
            disconnect(toastMessage)
        }
    }

    fun disconnect(toastMessage: String = "") {
        releaseAllStickyModifiers()
        cancelUnlockTimeoutWatchdog()
        val (jobToJoin, handleToDestroy) = detachSessionLocked()
        onStopTts?.invoke()
        synchronized(agentLock) {
            agentReducer.reset()
        }
        _sessionState.value = SessionUiState()
        if (toastMessage.isNotEmpty()) {
            _homeState.update { it.copy(errorMessage = toastMessage) }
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
                            _homeState.update { it.copy(devices = saved) }
                            syncActiveSessionUnlockMeta(saved)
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
                        launch(Dispatchers.Main) { disconnectIfCurrent(handle, failure.userMessage) }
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
                                unlockTransition = Triple(false, true, "被控端未运行系统服务，无法解锁锁屏")
                            }
                            PlayfastNative.UNLOCK_STATUS_BUSY -> {
                                unlockTransition = Triple(true, false, "正在解锁远端…")
                                armUnlockTimeoutWatchdog(handle, stats.unlockResultSerial)
                            }
                            else -> {
                                cancelUnlockTimeoutWatchdog()
                                unlockTransition = Triple(false, true, "解锁未完成，请核对已保存密码/PIN 后重试")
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

                    var shouldAutoUnlock = false
                    _sessionState.update { cur ->
                        val nextBusy = unlockTransition?.first ?: cur.unlockBusy
                        val nextErr = unlockTransition?.second ?: cur.unlockError
                        val nextText = unlockTransition?.third ?: cur.unlockStatusText
                        shouldAutoUnlock = stats.connected && stats.remoteLocked && stats.remoteCanUnlock &&
                            !nextBusy && !autoUnlockAttemptedForLockCycle &&
                            cur.hasUnlockSecret && cur.autoUnlockEnabled
                        cur.copy(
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
                            agentState = synchronized(agentLock) { agentReducer.state },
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
                        it.copy(
                            agentState = synchronized(agentLock) { agentReducer.state },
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
        val h = sessionHandle
        if (h != 0L) {
            PlayfastNative.nativeSetAudioActive(h, true)
        }
    }

    fun toggleTouchMode() {
        val next = if (touchEngine.mode == TouchMode.TOUCHPAD) TouchMode.DIRECT else TouchMode.TOUCHPAD
        touchEngine.mode = next
        _sessionState.update { it.copy(touchMode = next) }
        showToast(if (next == TouchMode.TOUCHPAD) "已切换：触控板模式" else "已切换：直触模式")
    }

    fun resetZoom() {
        touchEngine.resetZoom()
    }

    fun isOneToOneZoom(): Boolean = touchEngine.isNearOneToOne()

    fun toggleOneToOneZoom() {
        if (touchEngine.isNearOneToOne()) {
            touchEngine.resetZoom()
            showToast("已恢复适应窗口缩放")
        } else {
            touchEngine.setOneToOneZoom()
            showToast("已切换至 1:1 原始像素")
        }
    }

    fun toggleMute() {
        val h = sessionHandle
        val next = !_sessionState.value.muted
        if (h != 0L) PlayfastNative.nativeSetAudioMuted(h, next)
        _sessionState.update { it.copy(muted = next) }
    }

    fun selectDisplay(index: Int) {
        val h = sessionHandle
        if (h != 0L) PlayfastNative.nativeSelectDisplay(h, index)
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
            if (!silent) showToast("本机剪贴板为空")
            return
        }
        val now = System.currentTimeMillis()
        if (silent && !echoFilter.shouldEmitLocalChange(text, now)) return
        PlayfastNative.sendClipboardText(h, text)
        if (!silent) showToast("已推送本机剪贴板")
    }

    fun pullRemoteClipboard() {
        val h = sessionHandle
        if (h == 0L) return
        val clip = PlayfastNative.pollClipboard(h, 0L)
        if (clip != null && clip.text.isNotEmpty()) {
            lastClipboardSerial = clip.serial
            echoFilter.noteRemoteWrite(clip.text, System.currentTimeMillis())
            runCatching { clipboardManager.setPrimaryClip(ClipData.newPlainText("Playfast", clip.text)) }
            showToast("已拉取远端剪贴板")
        } else {
            showToast("暂无新的远端剪贴板文本")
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
            remoteEscStop = req.remoteEscStop,
            channels = req.channels,
            channelPlainKeys = req.channelPlainKeys,
            channelClearKeys = req.channelClearKeys,
            fastProviderId = req.fastProviderId,
            fastModel = req.fastModel,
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
                    agentSaveNotice = "已保存到本机 Keystore，连接被控端后自动生效",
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

    fun showSessionToast(text: String) = showToast(text)

    fun sendAgentText(text: String) {
        val h = sessionHandle
        if (h == 0L) return
        val fx = synchronized(agentLock) { agentReducer.sendText(text, System.currentTimeMillis()) }
        applyAgentEffects(h, fx)
        _sessionState.update { it.copy(agentState = synchronized(agentLock) { agentReducer.state }) }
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
        _sessionState.update { it.copy(agentState = snap) }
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

    private fun showToast(text: String) {
        _sessionState.update { it.copy(statusToast = text) }
        viewModelScope.launch {
            delay(2000)
            _sessionState.update { s -> if (s.statusToast == text) s.copy(statusToast = "") else s }
        }
    }

    override fun onCleared() {
        appUpdateCancelFlag?.set(true)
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
