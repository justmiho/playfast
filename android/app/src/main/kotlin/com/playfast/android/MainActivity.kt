package com.playfast.android

import android.Manifest
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Bundle
import android.provider.Settings
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import android.view.KeyEvent
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.home.HomeScreen
import com.playfast.android.ui.session.HidKeyMap
import com.playfast.android.ui.session.MainSessionViewModel
import com.playfast.android.ui.session.SessionScreen
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.PlayfastTheme
import com.playfast.android.ui.theme.ThemeMode
import java.io.File
import java.util.Locale

class MainActivity : ComponentActivity(), TextToSpeech.OnInitListener {
    private val viewModel: MainSessionViewModel by viewModels()
    private var tts: TextToSpeech? = null
    private var ttsReady = false

    private val micPermissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { granted ->
        if (granted) {
            val next = !viewModel.sessionState.value.agentState.liveOn
            viewModel.setAgentLive(next)
        }
    }

    private val pttPermissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { granted ->
        if (granted) {
            viewModel.showSessionToast("麦克风已授权，请再次长按说话")
        } else {
            viewModel.showSessionToast("未授予麦克风权限")
        }
    }

    private val unknownSourcesLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) {
        if (packageManager.canRequestPackageInstalls()) {
            val apkPath = viewModel.homeState.value.appUpdate.downloadedApkPath
            if (apkPath.isNotEmpty() && File(apkPath).isFile) {
                launchSystemPackageInstaller(File(apkPath))
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        tts = TextToSpeech(this, this)
        tts?.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
            override fun onStart(utteranceId: String?) {
                viewModel.onTtsSpeakingChanged(true)
            }

            override fun onDone(utteranceId: String?) {
                viewModel.onTtsSpeakingChanged(false)
            }

            @Deprecated("Deprecated in Java")
            override fun onError(utteranceId: String?) {
                viewModel.onTtsSpeakingChanged(false)
            }
        })
        viewModel.onSpeakTts = { text, rate ->
            if (ttsReady) {
                tts?.setSpeechRate(rate.coerceIn(0.6f, 2.0f))
                tts?.speak(text, TextToSpeech.QUEUE_FLUSH, null, "pf_agent_tts")
            }
        }
        viewModel.onStopTts = {
            tts?.stop()
            viewModel.onTtsSpeakingChanged(false)
        }
        viewModel.onRequestInstallApk = { apkPath ->
            requestOrLaunchApkInstall(apkPath)
        }

        setContent {
            val homeState by viewModel.homeState.collectAsState()
            val sessionState by viewModel.sessionState.collectAsState()
            val themeMode = ThemeMode.fromId(homeState.serverPrefs.themeMode)

            PlayfastTheme(themeMode = themeMode) {
                val glass = LocalPlayfastGlass.current

                LaunchedEffect(sessionState.active, glass.isDark) {
                    requestedOrientation = if (sessionState.active) {
                        ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                    } else {
                        ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                    }
                    applyImmersiveMode(sessionState.active, !glass.isDark)
                    if (sessionState.active) {
                        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    } else {
                        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    }
                }

                if (sessionState.active) {
                    SessionScreen(
                        state = sessionState,
                        viewModel = viewModel,
                        onRequestMicPermissionAndToggleLive = { toggleAgentLiveWithPermission() },
                        onRequestMicPermissionAndStartPtt = { startAgentPushToTalkWithPermission() },
                        onDisconnect = { viewModel.disconnect() },
                    )
                } else {
                    HomeScreen(
                        state = homeState,
                        capabilities = PlatformCapabilities.AndroidController,
                        onConnect = { target, code, serverMode, fp ->
                            viewModel.connect(target, code, serverMode, fp)
                        },
                        onCancelConnecting = { viewModel.cancelConnecting() },
                        onQuickConnectDevice = { viewModel.quickConnectDevice(it) },
                        onUpdateDeviceCode = { dev, code -> viewModel.updateDeviceCodeAndConnect(dev, code) },
                        onDismissAuthRetry = { viewModel.dismissAuthRetry() },
                        onRemoveDevice = { viewModel.removeDevice(it) },
                        onSaveDeviceUnlock = { id, secret, kind, autoUnlock ->
                            viewModel.saveDeviceUnlockCredential(id, secret, kind, autoUnlock)
                        },
                        onClearDeviceUnlock = { viewModel.clearDeviceUnlockCredential(it) },
                        onSearchQueryChange = { q -> viewModel.setSearchQuery(q) },
                        onRequestServerAuth = { mode -> viewModel.openServerAuthDialog(mode) },
                        onCloseServerAuth = { viewModel.closeServerAuthDialog() },
                        onLoginServerAccount = { addr, user, pwd -> viewModel.loginServerAccount(addr, user, pwd) },
                        onRegisterServerAccount = { addr, mail, pwd, inv, code ->
                            viewModel.registerServerAccount(addr, mail, pwd, inv, code)
                        },
                        onSendServerEmailCode = { addr, mail, inv ->
                            viewModel.sendServerEmailCode(addr, mail, inv)
                        },
                        onProbeServerPublicInfo = { raw -> viewModel.probeServerPublicInfo(raw) },
                        onLogoutServerAccount = { viewModel.logoutServerAccount() },
                        onDeleteServerAccount = { pwd -> viewModel.deleteServerAccount(pwd) },
                        onClearServerAuthNotice = { viewModel.clearServerAuthNotice() },
                        onOpenSettings = { tab -> viewModel.openSettings(tab) },
                        onCloseSettings = { viewModel.closeSettings() },
                        onThemeModeChange = { viewModel.setThemeMode(it) },
                        onUpdateStreamDefaults = { resMode, brMode, brKbps ->
                            viewModel.updateStreamDefaults(resMode, brMode, brKbps)
                        },
                        onUpdateControlDefaults = { touchpad, muted ->
                            viewModel.updateControlDefaults(touchpad, muted)
                        },
                        onSaveServerConfig = { raw -> viewModel.saveServerConfig(raw) },
                        onUpdateForceRelay = { viewModel.setForceRelayDefault(it) },
                        onSaveAgentSettings = { req -> viewModel.saveAgentSettings(req) },
                        onClearAgentPlaybook = { viewModel.clearAgentPlaybook() },
                        onResolveSavedAgentChannelKey = { cid -> viewModel.resolveSavedAgentChannelKey(cid) },
                        onSelectUpdateSource = { sourceId, customUrl ->
                            viewModel.setUpdateSource(sourceId, customUrl)
                        },
                        onCheckForUpdates = { viewModel.checkForAppUpdates() },
                        onStartAppUpdate = { viewModel.startAppUpdate() },
                        onCancelAppUpdate = { viewModel.cancelAppUpdate() },
                        onInstallDownloadedUpdate = { viewModel.installDownloadedAppUpdate() },
                        onClearError = { viewModel.clearHomeError() },
                        onClearDisconnect = { viewModel.clearLastDisconnect() },
                    )
                }
            }
        }
    }

    override fun onInit(status: Int) {
        if (status == TextToSpeech.SUCCESS) {
            tts?.language = Locale.SIMPLIFIED_CHINESE
            ttsReady = true
        }
    }

    override fun onStart() {
        super.onStart()
        viewModel.onHostStart()
    }

    override fun onStop() {
        viewModel.onHostStop()
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        viewModel.onWindowFocusChanged(hasFocus)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val snap = viewModel.sessionState.value
        val localCaptured = snap.localInputCaptured || snap.agentState.barExpanded
        if (snap.active && !localCaptured) {
            val sc = HidKeyMap.fromAndroidKeyCode(event.keyCode)
            if (sc != 0) {
                when (event.action) {
                    KeyEvent.ACTION_DOWN -> {
                        viewModel.sendRawKey(sc, pressed = true, flags = if (event.repeatCount > 0) 1 else 0)
                        return true
                    }
                    KeyEvent.ACTION_UP -> {
                        viewModel.sendRawKey(sc, pressed = false, flags = 0)
                        return true
                    }
                }
            }
        }
        return super.dispatchKeyEvent(event)
    }

    private fun startAgentPushToTalkWithPermission() {
        val agent = viewModel.sessionState.value.agentState
        val granted = ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) ==
            PackageManager.PERMISSION_GRANTED
        if (granted || !agent.hostAvailable || !agent.isConfigured) {
            viewModel.startAgentPushToTalk()
        } else {
            pttPermissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
        }
    }

    private fun toggleAgentLiveWithPermission() {
        if (viewModel.sessionState.value.agentState.liveOn) {
            viewModel.setAgentLive(false)
            return
        }
        val granted = ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) ==
            PackageManager.PERMISSION_GRANTED
        if (granted) {
            viewModel.setAgentLive(true)
        } else {
            micPermissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
        }
    }

    private fun applyImmersiveMode(immersive: Boolean, lightSystemBars: Boolean) {
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        if (immersive) {
            controller.hide(WindowInsetsCompat.Type.systemBars())
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.isAppearanceLightStatusBars = false
            controller.isAppearanceLightNavigationBars = false
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
            controller.isAppearanceLightStatusBars = lightSystemBars
            controller.isAppearanceLightNavigationBars = lightSystemBars
        }
    }

    private fun requestOrLaunchApkInstall(apkPath: String) {
        val file = File(apkPath)
        if (!file.isFile) return
        if (!packageManager.canRequestPackageInstalls()) {
            viewModel.onInstallPermissionGuided()
            val intent = Intent(
                Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:$packageName"),
            )
            unknownSourcesLauncher.launch(intent)
            return
        }
        launchSystemPackageInstaller(file)
    }

    private fun launchSystemPackageInstaller(file: File) {
        val apkUri = FileProvider.getUriForFile(this, "$packageName.fileprovider", file)
        val intent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(apkUri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        runCatching { startActivity(intent) }
    }

    override fun onDestroy() {
        viewModel.onSpeakTts = null
        viewModel.onStopTts = null
        viewModel.onRequestInstallApk = null
        tts?.stop()
        tts?.shutdown()
        tts = null
        super.onDestroy()
    }
}
