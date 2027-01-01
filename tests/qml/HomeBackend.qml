import QtQuick

QtObject {
    property string localDeviceName: "X86"
    property string localDeviceId: "482913075"
    property string localAccessCode: "7W92AP68"
    property string primaryAddress: "192.168.1.10"
    property int hostPort: 36880
    property string hostState: "ready"
    property bool signalingOnline: true
    property string serverAddress: "pf.example.com"
    property string serverKey: ""
    property bool serverLoggedIn: false
    property string serverUsername: ""
    property string serverRole: "user"
    property bool serverAuthBusy: false
    property string serverAuthError: ""
    property string probedServerRegMode: ""
    property string probedServerAddress: ""
    property bool probedEmailVerify: false
    property string serverProbeError: ""
    property bool serverProbeBusy: false
    property bool emailCodeSending: false
    property int emailCodeCooldown: 0
    property string emailCodeNotice: ""
    property bool forceRelay: false
    property int accountOnlineDeviceCount: 0
    property int accountTotalDeviceCount: 0
    property int loginCalls: 0
    property int registerCalls: 0
    property int logoutCalls: 0
    property int deleteAccountCalls: 0
    property string lastDeleteAccountPassword: ""
    property int sendEmailCodeCalls: 0
    property string lastEmailCodeTarget: ""
    property string lastSubmittedEmailCode: ""
    property string lastInvitedCode: ""
    property bool hasBuiltinServer: false
    readonly property bool hasServerConfig: serverLoggedIn || hasBuiltinServer || serverAddress.length > 0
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
    readonly property bool agentSuppressedByRemoteControl: hostState === "connected"
    readonly property bool agentBarShouldShow: agentBarEnabled && !agentSuppressedByRemoteControl
    property bool agentInRemoteMode: false
    property string activeAgentTargetLabel: "本机"
    property var localAgent: null
    property bool remotePrivacySupported: false
    property bool remotePrivacyEnabled: false
    property bool remoteTransferActive: false
    property int remoteTransferProgressPermille: 0
    property int remoteTransferFilesDone: 0
    property int remoteTransferFilesTotal: 0
    property string remoteTransferStatusText: ""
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
    function saveServerConfig(address, key) {
        saveServerCalls += 1
        const trimmed = String(address || "").trim()
        serverKey = String(key || "").trim()
        if (!trimmed.length) {
            if (serverLoggedIn)
                logoutServerAccount()
            serverAddress = ""
            probedServerAddress = ""
            serverProbeError = ""
            return ""
        }
        const parsed = parseServerBundle(trimmed)
        if (!parsed.ok) {
            serverProbeError = "服务器地址格式无效"
            return serverProbeError
        }
        if (serverLoggedIn && serverAddress !== parsed.normalizedAddress)
            logoutServerAccount()
        serverAddress = parsed.normalizedAddress
        probedServerAddress = parsed.normalizedAddress
        if (!probedServerRegMode.length)
            probedServerRegMode = "invite_only"
        serverProbeError = ""
        return ""
    }
    function parseServerBundle(raw) {
        let s = String(raw || "").trim()
        const hashIdx = s.indexOf("#")
        let addr = hashIdx >= 0 ? s.slice(0, hashIdx) : s
        let inv = ""
        if (hashIdx >= 0) {
            const frag = s.slice(hashIdx + 1)
            const parts = frag.split("&")
            for (let i = 0; i < parts.length; ++i) {
                const kv = parts[i].split("=")
                if (kv[0] === "inv") inv = (kv[1] || "").toUpperCase()
            }
        }
        let useTls = true
        if (addr.indexOf("https://") === 0) {
            addr = addr.slice(8)
        } else if (addr.indexOf("http://") === 0) {
            useTls = false
        }
        if (addr.endsWith("/"))
            addr = addr.slice(0, -1)
        return { ok: addr.length > 0, useTls: useTls, host: addr, port: useTls ? 443 : 36882, normalizedAddress: addr, inviteCode: inv, errorMessage: "" }
    }
    function sendServerEmailCode(addr, email, inv) {
        sendEmailCodeCalls += 1
        lastEmailCodeTarget = String(email || "").trim().toLowerCase()
        emailCodeCooldown = 60
        emailCodeNotice = "验证码已发送至邮箱，5 分钟内有效"
    }
    function loginServerAccount(addr, user, pass) {
        loginCalls += 1
        const parsed = parseServerBundle(addr)
        serverAddress = parsed.normalizedAddress
        serverUsername = user.trim().toLowerCase()
        serverRole = (serverUsername === "admin") ? "admin" : "user"
        serverAuthError = ""
        emailCodeNotice = ""
        serverLoggedIn = true
        signalingOnline = true
    }
    function registerServerAccount(addr, user, pass, inv, code) {
        registerCalls += 1
        lastInvitedCode = String(inv || "").trim()
        lastSubmittedEmailCode = String(code || "").trim()
        loginServerAccount(addr, user, pass)
    }
    function logoutServerAccount() {
        logoutCalls += 1
        serverLoggedIn = false
        serverUsername = ""
        signalingOnline = false
    }
    function deleteServerAccount(currentPassword) {
        deleteAccountCalls += 1
        lastDeleteAccountPassword = String(currentPassword || "")
        if (serverRole === "admin" || serverUsername === "admin") {
            serverAuthError = "管理员账号不可自助注销"
            return
        }
        if (lastDeleteAccountPassword === "wrong") {
            serverAuthError = "当前密码错误"
            return
        }
        serverAuthError = ""
        serverLoggedIn = false
        serverUsername = ""
        signalingOnline = false
    }
    function clearServerAuthError() {
        serverAuthError = ""
        serverProbeError = ""
    }
    function probeServerPublicInfo(raw) {
        const parsed = parseServerBundle(raw)
        if (parsed.ok) {
            serverProbeError = ""
            probedServerAddress = parsed.normalizedAddress
            if (!probedServerRegMode.length)
                probedServerRegMode = "invite_only"
        } else {
            serverProbeError = "服务器地址格式无效"
        }
    }
    function serverWebPortalUrl(raw) {
        const eff = String(raw || "").trim().length ? String(raw).trim() : serverAddress
        const parsed = parseServerBundle(eff)
        if (!parsed.ok || !parsed.normalizedAddress.length)
            return ""
        if (parsed.normalizedAddress.indexOf("http://") === 0 || parsed.normalizedAddress.indexOf("https://") === 0)
            return parsed.normalizedAddress + "/"
        return "https://" + parsed.normalizedAddress + "/"
    }
    function openServerWebPortal(raw) {
        const u = serverWebPortalUrl(raw)
        if (u.length)
            openedUrl = u
    }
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
    function localPlaybookFilePath() { return "C:/Users/Test/AppData/Local/Playfast/agent_playbook.json" }
    function openLocalPlaybookFile() { return true }
    function setRemotePrivacyScreen(enabled) { remotePrivacyEnabled = Boolean(enabled) }
    function toggleRemotePrivacyScreen() { remotePrivacyEnabled = !remotePrivacyEnabled }
    function sendRemoteDroppedUrls(urls) {}
}
