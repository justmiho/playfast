import QtQuick

QtObject {
    property string localDeviceName: "X86"
    property string localDeviceId: "482913075"
    property string localAccessCode: "7W92AP68"
    property string primaryAddress: "192.168.1.10"
    property int hostPort: 36880
    property string hostState: "ready"
    property bool signalingOnline: true
    property string serverAddress: "relay.example:36881"
    property string serverKey: "pfk_testkey1234567890"
    property bool hasBuiltinServer: false
    readonly property bool hasServerConfig: hasBuiltinServer || serverAddress.length > 0
    property int saveServerCalls: 0
    property string themeMode: "system"
    property bool hostEnabled: true
    property bool allowRemoteInput: true
    property bool shareAudio: true
    property bool shareClipboard: true
    property bool localInputPreempt: false
    property bool grabSystemKeysByDefault: true
    property string defaultResolutionMode: "native"
    property string defaultBitrateMode: "auto"
    property int defaultBitrateKbps: 20000
    property string coreVersion: "0.1.0"
    property string qtVersion: "6.12.1"
    property bool updateCheckBusy: false
    property string updateCheckStatus: ""
    property bool updateAvailable: false
    property bool updateDownloading: false
    property bool updateError: false
    property double updateProgress: 0.0
    property string updateAvailableVersion: ""
    property int startUpdateCalls: 0
    property int cancelUpdateCalls: 0
    property bool serviceSupported: false
    property bool installedBuild: false
    property bool serviceManaged: false
    property string serviceInstallState: "not_installed"
    property bool serviceActionBusy: false
    property string serviceActionMessage: ""
    property bool agentSupported: true
    property bool agentBarEnabled: false
    property bool agentInRemoteMode: false
    property string activeAgentTargetLabel: "本机"
    property rect localAgentOverlayRect: Qt.rect(0, 0, 1920, 1080)
    property string agentHotkeyLabel: "Ctrl+Alt+Space"
    property bool agentBarHasCustomPos: false
    property int agentBarPosX: 0
    property int agentBarPosY: 0
    property bool agentBarCompactOrb: false
    property bool serviceOnboardingDismissed: false
    property bool serviceOnboardingCompleted: false
    readonly property bool serviceOnboardingVisible: serviceSupported && !installedBuild && !serviceManaged
        && !serviceOnboardingDismissed && !serviceOnboardingCompleted
    property int installServiceCalls: 0
    property int startServiceCalls: 0
    property int stopServiceCalls: 0
    property int uninstallServiceCalls: 0
    property int dismissOnboardingCalls: 0
    property string openedUrl: ""
    property var recentDevices: []
    property string copied: ""
    property string attemptedId: ""
    property string attemptedCode: ""
    property string recalled: ""
    property string removedId: ""
    property var removedIds: []
    signal sessionError(string host, string message)
    signal sessionAuthenticated(string deviceId)
    signal remoteSessionClosed()
    signal identityError(string message)
    function copyText(value) { copied = value }
    function saveDeviceUnlockCredential(deviceId, plainSecret, unlockKind, autoUnlock) {
        const next = []
        for (let i = 0; i < recentDevices.length; ++i) {
            const d = Object.assign({}, recentDevices[i])
            if (d.deviceId === deviceId) {
                d.hasUnlockSecret = plainSecret.length > 0 || Boolean(d.hasUnlockSecret)
                d.unlockKind = unlockKind
                d.autoUnlock = autoUnlock
            }
            next.push(d)
        }
        recentDevices = next
        return true
    }
    function clearDeviceUnlockCredential(deviceId) {
        const next = []
        for (let i = 0; i < recentDevices.length; ++i) {
            const d = Object.assign({}, recentDevices[i])
            if (d.deviceId === deviceId) {
                d.hasUnlockSecret = false
                d.unlockKind = "password"
                d.autoUnlock = true
            }
            next.push(d)
        }
        recentDevices = next
        return true
    }
    function refreshLocalAddresses() {}
    function updatePairingCode(value) { localAccessCode = value.toUpperCase(); return true }
    function rotatePairingCode() { return updatePairingCode("3K94W8HF") }
    function connectTo(deviceId, code) { attemptedId = deviceId; attemptedCode = code }
    function reconnectDevice(deviceId) { recalled = deviceId }
    function removeDevice(deviceId) {
        removedId = deviceId
        removedIds = removedIds.concat([deviceId])
        const next = []
        for (let i = 0; i < recentDevices.length; ++i) {
            if (recentDevices[i].deviceId !== deviceId)
                next.push(recentDevices[i])
        }
        const changed = next.length !== recentDevices.length
        recentDevices = next
        return changed
    }
    function saveServerConfig(address, key) { saveServerCalls += 1; serverAddress = address.trim(); serverKey = key.trim() }
    function checkForUpdates() {
        updateError = false
        updateAvailable = false
        updateAvailableVersion = ""
        updateCheckStatus = "当前已是最新版本（v" + coreVersion + "）"
    }
    function startUpdate() {
        startUpdateCalls += 1
        updateDownloading = true
        updateProgress = 0.45
        updateCheckStatus = "正在下载 v" + updateAvailableVersion + "：10.8 / 24.0 MB (45%)"
    }
    function cancelUpdate() {
        cancelUpdateCalls += 1
        updateDownloading = false
        updateProgress = 0.0
        updateCheckStatus = "已取消下载，临时文件已清理"
    }
    function openExternalUrl(url) { openedUrl = url }
    function installAndStartService() {
        installServiceCalls += 1
        serviceInstallState = "running"
        serviceManaged = true
        serviceOnboardingCompleted = true
        serviceActionMessage = "安装并启动 SYSTEM 服务完成"
    }
    function startSystemService() {
        startServiceCalls += 1
        serviceInstallState = "running"
        serviceManaged = true
        serviceOnboardingCompleted = true
        serviceActionMessage = "启动 SYSTEM 服务完成"
    }
    function acceptServiceOnboarding() {
        if (serviceInstallState === "stopped")
            startSystemService()
        else
            installAndStartService()
    }
    function dismissServiceOnboarding() {
        dismissOnboardingCalls += 1
        serviceOnboardingDismissed = true
    }
    function stopSystemService() {
        stopServiceCalls += 1
        serviceInstallState = "stopped"
        serviceManaged = false
        serviceActionMessage = "停止 SYSTEM 服务完成"
    }
    function uninstallSystemService() {
        uninstallServiceCalls += 1
        serviceInstallState = "not_installed"
        serviceManaged = false
        serviceActionMessage = "卸载 SYSTEM 服务完成"
    }
    function setAgentBarEnabled(enabled) { agentBarEnabled = Boolean(enabled) }
    function toggleAgentBar() { agentBarEnabled = !agentBarEnabled }
    function setWindowMinimized(minimized) {}
    function setWindowCaptureExcluded(windowObj, excluded) {}
    function rememberPreviousForegroundWindow() {}
    function restorePreviousForegroundWindow() {}
    function saveAgentBarPosition(px, py) { agentBarHasCustomPos = true; agentBarPosX = px; agentBarPosY = py }
    function resetAgentBarPosition() { agentBarHasCustomPos = false; agentBarPosX = 0; agentBarPosY = 0 }
    function setAgentBarCompactOrb(compact) { agentBarCompactOrb = Boolean(compact) }
    function screenBoundsForPoint(x, y) { return localAgentOverlayRect }
    function clampAgentBarPosition(px, py, w, h) { return Qt.point(px, py) }
}
