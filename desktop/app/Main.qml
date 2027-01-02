import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Playfast

ApplicationWindow {
    id: root

    width: Math.min(1112, Screen.desktopAvailableWidth || 1112)
    height: Math.min(684, Screen.desktopAvailableHeight || 684)
    minimumWidth: 460
    minimumHeight: 420
    flags: Qt.Window | Qt.FramelessWindowHint
    visible: false
    title: "Playfast"

    readonly property bool systemDark: Application.styleHints.colorScheme === Qt.ColorScheme.Dark
        || (Application.styleHints.colorScheme === Qt.ColorScheme.Unknown && palette.window.hslLightness < 0.5)
    readonly property bool isDarkMode: launcher.themeMode === "dark"
        ? true
        : (launcher.themeMode === "light" ? false : systemDark)

    Theme {
        id: theme
        dark: root.isDarkMode
    }

    readonly property color accentColor: theme.accent
    color: (root.isRemotePage && launcher.remoteFrameReady) ? "#000000" : theme.wall

    property bool settingsOpen: false
    property string settingsInitialTab: "display"
    property bool agentHistoryOpen: false
    property string activeTab: "home"
    property bool wasMaximizedBeforeFullscreen: false
    property bool fullscreenToolbarShown: false
    property bool remoteDropActive: false
    property bool quitting: false
    property bool closeRemoteConfirmOpen: false

    readonly property bool isRemotePage: !root.settingsOpen && root.activeTab === "remote" && launcher.hasActiveSession
    readonly property bool windowMinimized: root.visibility === Window.Minimized || windowChrome.minimized
    readonly property bool agentBarOpen: Boolean(launcher.agentSupported && launcher.agentBarShouldShow)
    readonly property bool remoteFullscreen: root.isRemotePage
        && (root.visibility === Window.FullScreen || windowChrome.fullscreen)
    readonly property real contentTopOffset: root.remoteFullscreen ? 0 : (launcher.hasActiveSession ? 42 : 0)
    readonly property bool sessionToolbarPopupOpen: sessionToolbarOverlayLoader.item
        ? sessionToolbarOverlayLoader.item.toolbarPopupOpen
        : false

    // Clean user-facing toast text over remote session (obeying Design System §4 copywriting rules)
    readonly property string activeSessionToastText: {
        if (launcher.remoteNetworkNotice && launcher.remoteNetworkNotice.length > 0)
            return String(launcher.remoteNetworkNotice)
        if (launcher.remoteInputBlocked) {
            if (launcher.remoteInputBlockReason === 3)
                return qsTr("无法操作管理员窗口，需在被控端启用系统服务")
            if (launcher.remoteInputBlockText && launcher.remoteInputBlockText.length > 0)
                return String(launcher.remoteInputBlockText)
        }
        if (launcher.remoteSessionNotice && launcher.remoteSessionNotice.length > 0) {
            return String(launcher.remoteSessionNotice)
                .replace("UDP Relay 中继", "中继")
                .replace("UDP Relay", "中继")
        }
        return ""
    }

    readonly property string activeSessionToastIcon: {
        if (launcher.remoteNetworkNotice && launcher.remoteNetworkNotice.length > 0)
            return "wifi"
        if (launcher.remoteInputBlocked)
            return "warn"
        if (launcher.remoteTransferActive)
            return "file"
        return "route"
    }

    readonly property color activeSessionToastIconColor: {
        if (launcher.remoteNetworkNotice && launcher.remoteNetworkNotice.length > 0)
            return theme.info
        if (launcher.remoteInputBlocked)
            return theme.warn
        return theme.accent
    }

    function toggleAgentBar() {
        if (!launcher.agentSupported || launcher.agentSuppressedByRemoteControl)
            return
        const nextEnabled = !launcher.agentBarEnabled
        launcher.setAgentBarEnabled(nextEnabled)
        if (nextEnabled) {
            Qt.callLater(() => {
                if (agentFloatingLoader.item)
                    agentFloatingLoader.item.focusInput()
            })
        } else if (launcher.agentInRemoteMode) {
            Qt.callLater(launcher.focusRemoteSession)
        } else {
            Qt.callLater(launcher.restorePreviousForegroundWindow)
        }
    }

    function openSettingsAtTab(tabId, postFn) {
        if (accountMenu.open)
            accountMenu.close()
        root.settingsInitialTab = tabId || "display"
        root.settingsOpen = true
        Qt.callLater(() => {
            if (settingsPageLoader.item) {
                settingsPageLoader.item.currentTab = tabId || "display"
                if (typeof postFn === "function")
                    postFn(settingsPageLoader.item)
            }
        })
    }

    function openAgentSettings() {
        openSettingsAtTab("agent")
    }

    function openNetworkSettings() {
        openSettingsAtTab("network", (page) => {
            if (typeof page.focusServerAddressInput === "function")
                page.focusServerAddressInput()
        })
    }

    function openServiceSettings() {
        openSettingsAtTab("service")
    }

    function openServerAuthDialog(mode) {
        if (accountMenu.open)
            accountMenu.close()
        if (!launcher.serverLoggedIn && !launcher.serverAddress.trim().length) {
            root.openNetworkSettings()
            return
        }
        if (root.isRemotePage)
            root.activeTab = "home"
        serverAuthDialog.openWithMode(mode || "login")
    }

    function openInSessionUnlockDialog() {
        inSessionUnlockInput.text = ""
        inSessionUnlockWindow.errorText = ""
        inSessionUnlockWindow.unlockKind = launcher.remoteUnlockKind || "password"
        inSessionUnlockWindow.saveToLocal = true
        inSessionUnlockWindow.autoUnlock = launcher.remoteHasUnlockSecret ? launcher.remoteAutoUnlockEnabled : true
        inSessionUnlockInput.passwordRevealed = false
        inSessionUnlockWindow.x = root.x
        inSessionUnlockWindow.y = root.y
        inSessionUnlockWindow.width = Math.max(1, root.width)
        inSessionUnlockWindow.height = Math.max(1, root.height)
        inSessionUnlockWindow.show()
        inSessionUnlockWindow.raise()
        inSessionUnlockWindow.requestActivate()
        Qt.callLater(() => inSessionUnlockInput.forceInputFocus())
    }

    function closeSessionToolbarPopups() {
        if (sessionToolbarOverlayLoader.item)
            sessionToolbarOverlayLoader.item.closePopups()
    }

    Component.onCompleted: {
        windowChrome.window = root
        launcher.hostWindow = root
        root.visible = true
    }

    onActiveChanged: {
        if (root.active && launcher.remoteViewportVisible && launcher.remoteFrameReady
                && !root.sessionToolbarPopupOpen
                && !root.closeRemoteConfirmOpen
                && !inSessionUnlockWindow.visible)
            launcher.focusRemoteSession()
    }

    onVisibleChanged: {
        launcher.setWindowHiddenInTray(!root.visible)
        if (!root.visible) {
            root.closeRemoteConfirmOpen = false
            root.remoteDropActive = false
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
            root.closeSessionToolbarPopups()
            root.fullscreenToolbarShown = false
        }
    }

    onWindowMinimizedChanged: launcher.setWindowMinimized(root.windowMinimized)

    onIsRemotePageChanged: {
        if (!root.isRemotePage) {
            root.remoteDropActive = false
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
            root.closeSessionToolbarPopups()
            root.fullscreenToolbarShown = false
            if (root.visibility === Window.FullScreen || windowChrome.fullscreen)
                root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
        }
        Qt.callLater(remoteViewport.syncRect)
    }

    onRemoteFullscreenChanged: {
        if (!root.remoteFullscreen) {
            root.closeSessionToolbarPopups()
            root.fullscreenToolbarShown = false
        }
        Qt.callLater(remoteViewport.syncRect)
    }

    onWidthChanged: Qt.callLater(remoteViewport.syncRect)
    onHeightChanged: Qt.callLater(remoteViewport.syncRect)
    onVisibilityChanged: Qt.callLater(remoteViewport.syncRect)
    onScreenChanged: Qt.callLater(remoteViewport.syncRect)

    function enterRemoteFullscreen() {
        if (!root.isRemotePage || root.remoteFullscreen)
            return
        root.closeSessionToolbarPopups()
        root.wasMaximizedBeforeFullscreen = windowChrome.maximized
        root.fullscreenToolbarShown = false
        windowChrome.enterFullscreen()
        Qt.callLater(remoteViewport.syncRect)
        Qt.callLater(launcher.focusRemoteSession)
    }

    function exitRemoteFullscreen(restoreMaximized) {
        if (!root.remoteFullscreen && root.visibility !== Window.FullScreen && !windowChrome.fullscreen)
            return
        root.closeSessionToolbarPopups()
        root.fullscreenToolbarShown = false
        windowChrome.exitFullscreen(restoreMaximized)
        Qt.callLater(remoteViewport.syncRect)
        if (root.isRemotePage)
            Qt.callLater(launcher.focusRemoteSession)
    }

    function toggleRemoteFullscreen() {
        if (root.remoteFullscreen || root.visibility === Window.FullScreen || windowChrome.fullscreen)
            root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
        else
            root.enterRemoteFullscreen()
    }

    function requestRemoteOneToOne() {
        if (launcher.remotePhysicalWidth <= 0 || launcher.remotePhysicalHeight <= 0)
            return
        const topChrome = 42
        if (root.remoteFullscreen || root.visibility === Window.FullScreen || windowChrome.fullscreen) {
            root.exitRemoteFullscreen(false)
            Qt.callLater(() => {
                launcher.resizeWindowToRemoteOneToOne(topChrome, 0, 0)
                Qt.callLater(remoteViewport.syncRect)
                Qt.callLater(launcher.focusRemoteSession)
            })
            return
        }
        launcher.resizeWindowToRemoteOneToOne(topChrome, 0, 0)
        Qt.callLater(remoteViewport.syncRect)
        Qt.callLater(launcher.focusRemoteSession)
    }

    onClosing: (close) => {
        if (!root.quitting && tray.available) {
            close.accepted = false
            windowChrome.hideToTray()
            tray.notifyMinimizedOnce()
        }
    }

    Timer {
        id: trayReleaseTimer
        interval: 3000
        repeat: false
        running: !root.visible && !root.quitting && !launcher.hasActiveSession
        onTriggered: windowChrome.releaseResourcesForTray()
    }

    Timer {
        id: postSessionReclaimTimer
        interval: 1500
        repeat: false
        onTriggered: {
            if (!launcher.hasActiveSession && !root.settingsOpen && !root.quitting)
                windowChrome.reclaimMemoryAfterSession()
        }
    }

    onSettingsOpenChanged: {
        if (!root.settingsOpen && !launcher.hasActiveSession)
            postSessionReclaimTimer.restart()
    }

    function bringToFront() {
        if (root.windowMinimized)
            windowChrome.restoreFromMinimized()
        root.show()
        root.raise()
        root.requestActivate()
    }

    function requestCloseRemoteSession() {
        if (!launcher.hasActiveSession)
            return
        root.closeSessionToolbarPopups()
        root.closeRemoteConfirmOpen = true
        Qt.callLater(() => {
            if (closeRemoteConfirmLoader.item) {
                closeRemoteConfirmLoader.item.raise()
                closeRemoteConfirmLoader.item.requestActivate()
                closeRemoteConfirmLoader.item.focusDefaultAction()
            }
        })
    }

    function cancelCloseRemoteSession() {
        if (!root.closeRemoteConfirmOpen)
            return
        root.closeRemoteConfirmOpen = false
        root.requestActivate()
        if (root.isRemotePage && launcher.remoteFrameReady)
            Qt.callLater(launcher.focusRemoteSession)
    }

    function confirmCloseRemoteSession() {
        root.closeRemoteConfirmOpen = false
        launcher.closeRemoteSession()
    }

    function formattedPrimaryAddress() {
        if (launcher.primaryAddress.length === 0)
            return ""
        return launcher.hostPort === 36880
            ? launcher.primaryAddress
            : launcher.primaryAddress + ":" + launcher.hostPort
    }

    WindowChromeController {
        id: windowChrome
        darkMode: root.isDarkMode
        backgroundColor: root.color
        titleBarColor: titleBar.color
        serviceManaged: launcher.serviceManaged
        trackFullscreenTopEdge: root.remoteFullscreen && !launcher.remoteMouseLocked
        fullscreenOverlayWindow: sessionToolbarOverlayLoader.item
        onMaximizedChanged: Qt.callLater(remoteViewport.syncRect)
        onMinimizedChanged: Qt.callLater(remoteViewport.syncRect)
        onFullscreenChanged: Qt.callLater(remoteViewport.syncRect)
    }

    SessionLauncher {
        id: launcher
        onRemoteSessionStarted: {
            root.settingsOpen = false
            root.activeTab = "remote"
            Qt.callLater(remoteViewport.syncRect)
        }
        onRemoteSessionClosed: {
            root.closeRemoteConfirmOpen = false
            root.remoteDropActive = false
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
            if (root.visibility === Window.FullScreen || windowChrome.fullscreen)
                root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
            root.closeSessionToolbarPopups()
            root.activeTab = "home"
            if (!root.settingsOpen)
                homePage.forceActiveFocus()
            postSessionReclaimTimer.restart()
        }
        onRemoteUnlockChanged: {
            if ((!launcher.remoteLocked || !launcher.hasActiveSession) && inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
        }
        onToggleFullscreenRequested: root.toggleRemoteFullscreen()
        onOpenAgentRequested: root.toggleAgentBar()
        onActiveAgentChanged: {
            if (launcher.agentSuppressedByRemoteControl && root.agentHistoryOpen)
                root.agentHistoryOpen = false
        }
        onQuitRequested: {
            root.quitting = true
            root.closeRemoteConfirmOpen = false
            root.closeSessionToolbarPopups()
            Qt.quit()
        }
        onRemoteSessionChanged: {
            if (launcher.remoteMouseLocked && root.fullscreenToolbarShown) {
                root.closeSessionToolbarPopups()
                root.fullscreenToolbarShown = false
            }
            Qt.callLater(remoteViewport.syncRect)
        }
    }

    // Fullscreen top-edge dwell reveal timer (320ms)
    Timer {
        id: fullscreenTopEdgeTimer
        objectName: "fullscreenTopEdgeTimer"
        interval: 320
        repeat: false
        running: root.remoteFullscreen && !root.fullscreenToolbarShown && windowChrome.cursorAtTopEdge
        onTriggered: {
            if (root.remoteFullscreen && windowChrome.cursorAtTopEdge)
                root.fullscreenToolbarShown = true
        }
    }

    // Fullscreen auto-hide timer when cursor leaves top pill & no popup open
    Timer {
        id: fullscreenToolbarHideTimer
        objectName: "fullscreenToolbarHideTimer"
        interval: 280
        repeat: false
        running: root.remoteFullscreen
            && root.fullscreenToolbarShown
            && !windowChrome.cursorAtTopEdge
            && !windowChrome.cursorOverFullscreenOverlay
            && !(sessionToolbarOverlayLoader.item && sessionToolbarOverlayLoader.item.toolbarHovered)
            && !root.sessionToolbarPopupOpen
        onTriggered: root.fullscreenToolbarShown = false
    }

    // ═════════════════════════════════════════════════════════════
    // Top-Level Session Overlays Above Native Win32 WS_CHILD Video
    //   1) Centered Pill Toolbar / Edge-Hint (strictly overlay mode — NO blur)
    //   2) Lockbar (strictly overlay mode — NO blur)
    //   3) File Dropzone Overlay (click-through)
    //   4) Session Toast Notice (click-through)
    // ═════════════════════════════════════════════════════════════
    Loader {
        id: sessionToolbarOverlayLoader
        active: root.visible
            && !root.windowMinimized
            && root.isRemotePage
            && launcher.remoteFrameReady
        sourceComponent: Component {
            Window {
                id: tbOverlayWin
                objectName: "sessionToolbarOverlayWindow"
                transientParent: root
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
                color: "transparent"
                visible: true

                readonly property bool showExpandedPill: !launcher.remoteMouseLocked
                    && (!root.remoteFullscreen || root.fullscreenToolbarShown || overlayToolbar.popupOpen)
                readonly property bool toolbarHovered: overlayToolbar.hovered || edgeHintHover.hovered
                readonly property bool toolbarPopupOpen: overlayToolbar.popupOpen
                function closePopups() { overlayToolbar.closePopups() }

                readonly property int maxBarW: Math.max(200, root.width - 16)
                width: showExpandedPill ? Math.min(maxBarW, Math.ceil(overlayToolbar.pillWidth + 12)) : 148
                height: showExpandedPill ? overlayToolbar.barHeight : 10
                x: root.x + Math.round((root.width - width) * 0.5)
                y: root.y + Math.round(root.contentTopOffset) + (showExpandedPill ? 6 : 0)

                AppToolTipStyle {
                    darkMode: root.isDarkMode
                    useWindowPopup: Qt.platform.pluginName !== "offscreen"
                }

                // .edge-hint when toolbar is tucked away in fullscreen or relative mouse lock
                Rectangle {
                    visible: !tbOverlayWin.showExpandedPill
                    anchors.top: parent.top
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 140
                    height: 5
                    radius: 3
                    color: Qt.rgba(1, 1, 1, 0.36)

                    HoverHandler {
                        id: edgeHintHover
                        onHoveredChanged: {
                            if (hovered && root.remoteFullscreen && !launcher.remoteMouseLocked)
                                root.fullscreenToolbarShown = true
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (root.remoteFullscreen)
                                root.fullscreenToolbarShown = true
                        }
                    }
                }

                RemoteToolbar {
                    id: overlayToolbar
                    objectName: "remoteSessionToolbar"
                    visible: tbOverlayWin.showExpandedPill
                    width: tbOverlayWin.maxBarW
                    anchors.horizontalCenter: parent.horizontalCenter
                    floatingOverlay: true
                    darkMode: root.isDarkMode
                    accent: root.accentColor
                    remoteWidth: launcher.remoteVideoWidth
                    remoteHeight: launcher.remoteVideoHeight
                    remotePhysicalWidth: launcher.remotePhysicalWidth
                    remotePhysicalHeight: launcher.remotePhysicalHeight
                    resolutionText: launcher.remoteResolutionText
                    resolutionMode: launcher.remoteResolutionMode
                    bitrateMode: launcher.remoteBitrateMode
                    bitrateKbps: launcher.remoteBitrateKbps
                    targetBitrateKbps: launcher.remoteTargetBitrateKbps
                    rxBitrateKbps: launcher.remoteRxBitrateKbps
                    displayModes: launcher.remoteDisplayModes
                    displayModeModified: launcher.remoteDisplayModeModified
                    originalPhysicalWidth: launcher.remoteOriginalPhysicalWidth
                    originalPhysicalHeight: launcher.remoteOriginalPhysicalHeight
                    localScreenWidth: launcher.localScreenPhysicalWidth
                    localScreenHeight: launcher.localScreenPhysicalHeight
                    latencyMs: launcher.remoteLatencyMs
                    rttMs: launcher.remoteRttMs
                    latencyText: launcher.remoteLatencyText
                    remoteStats: launcher.remoteSessionStats
                    displays: launcher.remoteDisplays
                    activeDisplayIndex: launcher.remoteActiveDisplayIndex
                    displayCount: launcher.remoteDisplayCount
                    activeDisplayLabel: launcher.remoteActiveDisplayLabel
                    activeCodec: launcher.remoteActiveCodec
                    activeChroma444: launcher.remoteActiveChroma444
                    currentCodecSupports444: launcher.remoteCurrentCodecSupports444
                    currentCodecSupports420: launcher.remoteCurrentCodecSupports420
                    activeFormatLabel: launcher.remoteActiveFormatLabel
                    availableFormats: launcher.remoteAvailableFormats
                    connectionMode: launcher.remoteConnectionMode
                    connectionDirectIp: launcher.remoteConnectionDirectIp
                    canForceRelay: launcher.remoteCanForceRelay
                    canRestoreDirect: launcher.remoteCanRestoreDirect
                    connectionSwitching: launcher.remoteConnectionSwitching
                    connectionSwitchTarget: launcher.remoteConnectionSwitchTarget
                    audioActive: launcher.remoteAudioActive
                    audioMuted: launcher.remoteAudioMuted
                    systemKeysGrabbed: launcher.remoteSystemKeysGrabbed
                    mouseLocked: launcher.remoteMouseLocked
                    privacySupported: launcher.remotePrivacySupported
                    privacyEnabled: launcher.remotePrivacyEnabled
                    transferActive: launcher.remoteTransferActive
                    transferProgressPermille: launcher.remoteTransferProgressPermille
                    transferStatusText: launcher.remoteTransferStatusText
                    agentReady: launcher.agentSupported && launcher.remoteFrameReady && Boolean(launcher.agent && launcher.agent.hostAvailable)
                    agentActive: root.agentBarOpen
                    fullscreen: root.remoteFullscreen

                    onPopupOpenChanged: {
                        if (!popupOpen && root.isRemotePage) {
                            root.requestActivate()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                    }
                    onDisplaySelected: (displayIndex) => {
                        launcher.selectRemoteDisplay(displayIndex)
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onFormatSelected: (codec, chroma444) => {
                        launcher.selectRemoteFormat(codec, chroma444)
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onResolutionModeSelected: (mode) => {
                        launcher.setRemoteResolutionMode(mode)
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onDisplayModeSelected: (width, height, refreshHz) => {
                        launcher.setRemoteDisplayMode(width, height, refreshHz)
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onRestoreDisplayModeRequested: {
                        launcher.restoreRemoteDisplayMode()
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onBitrateChanged: (bitrateKbps, fixedMode) => launcher.setRemoteBitrate(bitrateKbps, fixedMode)
                    onForceRelayRequested: launcher.forceRemoteRelay()
                    onRestoreDirectRequested: launcher.restoreRemoteDirect()
                    onAudioMuteToggleRequested: {
                        launcher.toggleRemoteAudioMute()
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onSystemKeysGrabToggleRequested: {
                        launcher.toggleRemoteSystemKeysGrab()
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onPrivacyToggleRequested: {
                        launcher.toggleRemotePrivacyScreen()
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onRelativeMouseToggleRequested: {
                        launcher.toggleRemoteRelativeMouse()
                        root.requestActivate()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onOneToOneRequested: root.requestRemoteOneToOne()
                    onFullscreenToggleRequested: root.toggleRemoteFullscreen()
                    onAgentRequested: root.toggleAgentBar()
                }
            }
        }
    }

    // 2) Floating Lockbar Window (.glass.lockbar: top 56px over remote video)
    Loader {
        id: sessionLockbarOverlayLoader
        active: root.visible
            && !root.windowMinimized
            && root.isRemotePage
            && launcher.remoteFrameReady
            && launcher.remoteLocked
        sourceComponent: Component {
            Window {
                id: lockbarWin
                objectName: "remoteLockBannerWindow"
                transientParent: root
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
                color: "transparent"
                visible: true
                width: Math.min(root.width - 24, Math.ceil(lockRow.implicitWidth + 24))
                height: 42
                x: root.x + Math.round((root.width - width) * 0.5)
                y: root.y + Math.round(root.contentTopOffset) + 56

                PfGlass {
                    objectName: "remoteLockBanner"
                    anchors.fill: parent
                    darkMode: root.isDarkMode
                    mode: "overlay"
                    lockbarSurface: true
                    glassRadius: 999
                }

                RowLayout {
                    id: lockRow
                    anchors.centerIn: parent
                    spacing: 8

                    HomeIcon {
                        width: 15; height: 15
                        glyph: "lock"
                        ink: launcher.remoteUnlockError ? theme.err : theme.lockbarInk
                    }

                    Text {
                        text: {
                            if (!launcher.remoteCanUnlock)
                                return qsTr("远端已锁屏，需在被控端启用系统服务")
                            if (launcher.remoteUnlockStatusText.length > 0)
                                return launcher.remoteUnlockStatusText
                            return qsTr("远端已锁屏")
                        }
                        color: launcher.remoteUnlockError ? theme.err : theme.lockbarInk
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.weight: Font.Medium
                    }

                    PfButton {
                        visible: launcher.remoteCanUnlock && launcher.remoteHasUnlockSecret
                        darkMode: root.isDarkMode
                        kind: "cta"
                        size: "mini"
                        enabled: !launcher.remoteUnlockBusy
                        busy: launcher.remoteUnlockBusy
                        text: launcher.remoteUnlockBusy ? qsTr("解锁中…") : qsTr("解锁")
                        onClicked: {
                            launcher.unlockRemoteNow(false)
                            root.requestActivate()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                    }

                    PfButton {
                        visible: launcher.remoteCanUnlock
                        darkMode: root.isDarkMode
                        kind: "glass"
                        size: "mini"
                        enabled: !launcher.remoteUnlockBusy
                        text: launcher.remoteHasUnlockSecret ? qsTr("修改密码") : qsTr("解锁")
                        onClicked: root.openInSessionUnlockDialog()
                    }

                    PfButton {
                        visible: launcher.remoteCanUnlock
                        darkMode: root.isDarkMode
                        kind: "glass"
                        size: "mini"
                        enabled: !launcher.remoteUnlockBusy
                        text: "Ctrl+Alt+Del"
                        onClicked: {
                            launcher.sendRemoteCtrlAltDel()
                            root.requestActivate()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                    }
                }
            }
        }
    }

    // 3) Click-through File Drag-Drop Overlay (.dropzone + .dropcard)
    Loader {
        id: sessionDropOverlayLoader
        active: root.visible
            && !root.windowMinimized
            && root.isRemotePage
            && launcher.remoteSessionConnected
            && root.remoteDropActive
        sourceComponent: Component {
            Window {
                transientParent: root
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus
                color: "transparent"
                visible: true
                x: root.x + 14
                y: root.y + Math.round(root.contentTopOffset) + 14
                width: Math.max(80, root.width - 28)
                height: Math.max(80, root.height - Math.round(root.contentTopOffset) - 28)

                Rectangle {
                    anchors.fill: parent
                    radius: 20
                    color: theme.dropBg
                    border.width: 2
                    border.color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.78)
                }

                Rectangle {
                    anchors.centerIn: parent
                    width: dropCardCol.implicitWidth + 56
                    height: dropCardCol.implicitHeight + 40
                    radius: 20
                    color: theme.dropCardBg
                    border.width: 1
                    border.color: theme.rimC

                    ColumnLayout {
                        id: dropCardCol
                        anchors.centerIn: parent
                        spacing: 10

                        HomeIcon {
                            width: 26; height: 26
                            glyph: "file"
                            ink: theme.ink
                            Layout.alignment: Qt.AlignHCenter
                        }

                        Text {
                            text: qsTr("松开以发送至远端")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 15
                            font.weight: Font.Bold
                            Layout.alignment: Qt.AlignHCenter
                        }
                    }
                }
            }
        }
    }

    // 4) Click-through Session Toast Notice (.glass.toast.rtoast: bottom 52px)
    Loader {
        id: sessionToastOverlayLoader
        active: root.visible
            && !root.windowMinimized
            && root.isRemotePage
            && launcher.remoteFrameReady
            && root.activeSessionToastText.length > 0
        sourceComponent: Component {
            Window {
                transientParent: root
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus
                color: "transparent"
                visible: true
                width: Math.min(root.width - 32, Math.ceil(toastInnerRow.implicitWidth + 30))
                height: 40
                x: root.x + Math.round((root.width - width) * 0.5)
                y: root.y + root.height - height - 52

                PfGlass {
                    anchors.fill: parent
                    darkMode: root.isDarkMode
                    mode: "overlay"
                    menuSurface: true
                    glassRadius: 999
                }

                RowLayout {
                    id: toastInnerRow
                    anchors.centerIn: parent
                    spacing: 9

                    HomeIcon {
                        width: 16; height: 16
                        glyph: root.activeSessionToastIcon
                        ink: root.activeSessionToastIconColor
                    }

                    Text {
                        text: root.activeSessionToastText
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.maximumWidth: root.width - 96
                    }
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // AI Assistant Independent Topmost Windows
    // ═════════════════════════════════════════════════════════════
    Loader {
        id: agentOverlayLoader
        active: launcher.agentSupported
            && launcher.agentBarShouldShow
            && (!launcher.agentInRemoteMode || (root.isRemotePage && launcher.remoteViewportVisible))
            && Boolean(launcher.agent && (launcher.agent.inkItems.length > 0 || launcher.agent.cursorVisible
                                          || launcher.agent.ripples.length > 0))
        sourceComponent: Component {
            AgentOverlayWindow {
                id: agentOverlayWin
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: null
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: true
                onCaptureExclusionSyncRequested: (winObj, excluded) => launcher.setWindowCaptureExcluded(winObj, excluded)

                readonly property point viewportOrigin: remoteViewport.mapToItem(root.contentItem, 0, 0)
                readonly property real hostW: Math.max(1, remoteViewport.width)
                readonly property real hostH: Math.max(1, remoteViewport.height)
                readonly property rect fittedVideoRect: {
                    const fw = launcher.remoteVideoWidth
                    const fh = launcher.remoteVideoHeight
                    if (fw <= 0 || fh <= 0)
                        return Qt.rect(0, 0, hostW, hostH)
                    const scale = Math.min(hostW / fw, hostH / fh)
                    let vw = fw * scale
                    let vh = fh * scale
                    if (fw <= hostW && fh <= hostH && Math.abs(vw - fw) <= 2 && Math.abs(vh - fh) <= 2) {
                        vw = fw; vh = fh
                    } else {
                        vw = Math.round(vw); vh = Math.round(vh)
                    }
                    vw = Math.max(1, vw)
                    vh = Math.max(1, vh)
                    return Qt.rect(Math.floor((hostW - vw) * 0.5), Math.floor((hostH - vh) * 0.5), vw, vh)
                }

                x: localDesktopMode
                    ? launcher.localAgentOverlayRect.x
                    : (root.x + Math.round(viewportOrigin.x + fittedVideoRect.x))
                y: localDesktopMode
                    ? launcher.localAgentOverlayRect.y
                    : (root.y + Math.round(viewportOrigin.y + fittedVideoRect.y))
                width: localDesktopMode
                    ? Math.max(1, launcher.localAgentOverlayRect.width)
                    : Math.max(1, Math.round(fittedVideoRect.width))
                height: localDesktopMode
                    ? Math.max(1, launcher.localAgentOverlayRect.height)
                    : Math.max(1, Math.round(fittedVideoRect.height))
            }
        }
    }

    Loader {
        id: agentCaptionLoader
        active: launcher.agentSupported
            && launcher.agentBarShouldShow
            && (!launcher.agentInRemoteMode || (root.isRemotePage && launcher.remoteViewportVisible))
            && Boolean(launcher.agent && launcher.agent.captionText.length > 0)
        sourceComponent: Component {
            AgentCaptionWindow {
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: null
                agent: launcher.agent
                darkMode: root.isDarkMode
                floatingBarVisible: Boolean(agentFloatingLoader.item && agentFloatingLoader.item.visible)
                floatingBarRect: agentFloatingLoader.item ? agentFloatingLoader.item.floatingScreenRect : Qt.rect(0, 0, 0, 0)
                floatingPillRect: agentFloatingLoader.item ? agentFloatingLoader.item.pillScreenRect : Qt.rect(0, 0, 0, 0)
                floatingScreenRect: agentFloatingLoader.item ? agentFloatingLoader.item.activeScreenRect : Qt.rect(0, 0, 0, 0)
                fallbackScreenRect: localDesktopMode
                    ? launcher.localAgentOverlayRect
                    : Qt.rect(root.x, root.y, Math.max(1, root.width), Math.max(1, root.height))
                floatingExpandUpward: agentFloatingLoader.item ? agentFloatingLoader.item.expandUpward : true
                visible: true
                onCaptureExclusionSyncRequested: (winObj, excluded) => launcher.setWindowCaptureExcluded(winObj, excluded)
            }
        }
    }

    Loader {
        id: agentFloatingLoader
        active: launcher.agentSupported && launcher.agentBarShouldShow
        sourceComponent: Component {
            AgentFloatingWindow {
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: null
                agent: launcher.agent
                targetLabel: launcher.activeAgentTargetLabel
                targetBounds: launcher.localAgentOverlayRect
                remoteWindowBounds: Qt.rect(root.x, root.y, Math.max(1, root.width), Math.max(1, root.height))
                hasSavedPos: launcher.agentBarHasCustomPos
                savedPillX: launcher.agentBarPosX
                savedPillY: launcher.agentBarPosY
                initialCompactOrb: launcher.agentBarCompactOrb
                screenBoundsLookup: (cx, cy) => launcher.screenBoundsForPoint(cx, cy)
                clampPosLookup: (px, py, w, h) => launcher.clampAgentBarPosition(px, py, w, h)
                darkMode: root.isDarkMode
                accent: root.accentColor
                quitting: root.quitting
                visible: true
                onCaptureExclusionSyncRequested: (winObj, excluded) => launcher.setWindowCaptureExcluded(winObj, excluded)
                onRestorePreviousForegroundRequested: launcher.restorePreviousForegroundWindow()
                onRestoreRemoteSessionFocusRequested: {
                    root.requestActivate()
                    launcher.focusRemoteSession()
                }
                onPositionCommitted: (px, py) => launcher.saveAgentBarPosition(px, py)
                onPositionResetRequested: launcher.resetAgentBarPosition()
                onCompactOrbCommitted: compact => launcher.setAgentBarCompactOrb(compact)
                onOpenSettingsRequested: {
                    root.bringToFront()
                    root.openAgentSettings()
                }
                onOpenHistoryRequested: root.agentHistoryOpen = true
                onDismissRequested: {
                    launcher.setAgentBarEnabled(false)
                    if (launcher.agentInRemoteMode)
                        Qt.callLater(launcher.focusRemoteSession)
                    else
                        Qt.callLater(launcher.restorePreviousForegroundWindow)
                }
            }
        }
    }

    Loader {
        id: agentHistoryLoader
        active: launcher.agentSupported && !launcher.agentSuppressedByRemoteControl && root.agentHistoryOpen
        sourceComponent: Component {
            AgentHistoryWindow {
                id: historyWin
                transientParent: null
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: true
                Component.onCompleted: Qt.callLater(() => launcher.setWindowCaptureExcluded(historyWin, true))
                onVisibleChanged: if (visible) Qt.callLater(() => launcher.setWindowCaptureExcluded(historyWin, true))
                onClosing: root.agentHistoryOpen = false
            }
        }
    }

    // Close Remote Confirmation Window (hosted in top-level Window so it floats cleanly above WS_CHILD video)
    Loader {
        id: closeRemoteConfirmLoader
        active: root.closeRemoteConfirmOpen
        sourceComponent: Component {
            Window {
                id: closeRemoteConfirmWindow
                objectName: "closeRemoteConfirmWindow"
                transientParent: root
                modality: Qt.WindowModal
                flags: Qt.Tool | Qt.FramelessWindowHint
                color: "transparent"
                visible: true
                x: root.x
                y: root.y
                width: Math.max(1, root.width)
                height: Math.max(1, root.height)

                function focusDefaultAction() { closeRemoteConfirmDialog.focusDefaultAction() }

                onClosing: (close) => {
                    if (!root.quitting) {
                        close.accepted = false
                        root.cancelCloseRemoteSession()
                    }
                }

                CloseRemoteDialog {
                    id: closeRemoteConfirmDialog
                    objectName: "closeRemoteConfirmDialog"
                    anchors.fill: parent
                    darkMode: root.isDarkMode
                    accent: root.accentColor
                    remoteLabel: launcher.remoteSessionLabel
                    remotePlatform: launcher.remoteSessionPlatform
                    remoteStatus: launcher.remoteSessionStatus
                    remoteConnected: launcher.remoteSessionConnected
                    cornerRounded: !(windowChrome.maximized || root.remoteFullscreen || root.visibility === Window.FullScreen)
                    onCancelRequested: root.cancelCloseRemoteSession()
                    onConfirmRequested: root.confirmCloseRemoteSession()
                }
            }
        }
    }

    Binding {
        target: launcher
        property: "remoteViewportVisible"
        value: root.visible
            && !root.windowMinimized
            && !root.settingsOpen
            && root.activeTab === "remote"
            && launcher.hasActiveSession
    }

    TrayController {
        id: tray
        hostState: launcher.hostState
        hostPeer: launcher.hostPeer
        primaryAddress: root.formattedPrimaryAddress()
        serviceManaged: launcher.serviceManaged
        relayConnected: launcher.signalingOnline
        serverAddress: launcher.serverAddress
        serverConfigured: launcher.hasServerConfig
        agentSupported: launcher.agentSupported
        agentBarEnabled: launcher.agentBarEnabled

        onShowWindowRequested: root.bringToFront()
        onToggleAgentBarRequested: root.toggleAgentBar()
        onEnableServiceRequested: {
            if (launcher.serviceInstallState === "stopped")
                launcher.startSystemService()
            else if (!launcher.serviceManaged)
                launcher.installAndStartService()
        }
        onQuitRequested: {
            root.quitting = true
            root.closeRemoteConfirmOpen = false
            root.closeSessionToolbarPopups()
            Qt.quit()
        }
    }

    AppToolTipStyle {
        darkMode: root.isDarkMode
        useWindowPopup: root.isRemotePage && Qt.platform.pluginName !== "offscreen"
    }

    // ═════════════════════════════════════════════════════════════
    // Main Window Canvas: Full-Bleed Wallpaper + Pages + Floating Chrome
    // ═════════════════════════════════════════════════════════════
    PfWallpaper {
        id: rootWallpaper
        anchors.fill: parent
        visible: !(root.isRemotePage && launcher.remoteFrameReady)
        darkMode: root.isDarkMode
        z: 0
    }

    Item {
        id: pageStage
        anchors.fill: parent
        z: 1

        HomePage {
            id: homePage
            anchors.fill: parent
            visible: !root.settingsOpen && !(root.activeTab === "remote" && launcher.hasActiveSession)
            backend: launcher
            darkMode: root.isDarkMode
            accent: root.accentColor
            showWallpaper: false
            externalBackdrop: rootWallpaper
            topBarOffset: root.contentTopOffset
            onRequestServerAuth: mode => root.openServerAuthDialog(mode)
            onRequestNetworkSettings: root.openNetworkSettings()
            onRequestServiceSettings: root.openServiceSettings()
        }

        Loader {
            id: settingsPageLoader
            active: root.settingsOpen
            visible: root.settingsOpen
            anchors.fill: parent
            onLoaded: {
                if (item && item.backButtonItem)
                    windowChrome.registerInteractiveItem(item.backButtonItem)
            }
            sourceComponent: Component {
                SettingsPage {
                    backend: launcher
                    darkMode: root.isDarkMode
                    accent: root.accentColor
                    currentTab: root.settingsInitialTab
                    showWallpaper: false
                    externalBackdrop: rootWallpaper
                    topBarOffset: root.contentTopOffset
                    onRequestServerAuth: mode => root.openServerAuthDialog(mode)
                    onBackRequested: {
                        root.settingsOpen = false
                        root.settingsInitialTab = "display"
                        if (root.activeTab === "remote" && launcher.hasActiveSession) {
                            Qt.callLater(remoteViewport.syncRect)
                            launcher.focusRemoteSession()
                        } else {
                            homePage.forceActiveFocus()
                        }
                    }
                }
            }
        }

        // Remote Session Viewport (.rview + .cover)
        Item {
            id: remoteViewport
            objectName: "remoteSessionViewport"
            visible: !root.settingsOpen && root.activeTab === "remote" && launcher.hasActiveSession
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: root.contentTopOffset
            anchors.bottom: parent.bottom

            Rectangle {
                anchors.fill: parent
                visible: launcher.remoteFrameReady
                color: "#000000"
            }

            function syncRect() {
                if (!root.contentItem || width < 1 || height < 1)
                    return
                const pos = mapToItem(root.contentItem, 0, 0)
                launcher.updateRemoteViewportRect(pos.x, pos.y, Math.max(1, width), Math.max(1, height))
            }

            onXChanged: syncRect()
            onYChanged: syncRect()
            onWidthChanged: syncRect()
            onHeightChanged: syncRect()
            Component.onCompleted: Qt.callLater(syncRect)

            DropArea {
                objectName: "remoteViewportDropArea"
                anchors.fill: parent
                enabled: launcher.remoteSessionConnected
                onEntered: (drag) => {
                    const ok = drag.hasUrls && launcher.remoteSessionConnected
                    drag.accepted = ok
                    root.remoteDropActive = ok
                }
                onExited: root.remoteDropActive = false
                onDropped: (drop) => {
                    root.remoteDropActive = false
                    if (drop.hasUrls && launcher.remoteSessionConnected) {
                        launcher.sendRemoteDroppedUrls(drop.urls)
                        drop.acceptProposedAction()
                    }
                }
            }

            // Connecting Cover (.cover: 108x108 glass platform icon + rotating .conn-ring + cancel)
            ColumnLayout {
                anchors.centerIn: parent
                visible: !launcher.remoteFrameReady
                spacing: 0

                Item {
                    width: 108
                    height: 108
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: 22

                    Rectangle {
                        x: 10; y: 22; width: 88; height: 88; radius: 30
                        color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, root.isDarkMode ? 0.24 : 0.16)
                    }

                    PfGlass {
                        anchors.fill: parent
                        darkMode: root.isDarkMode
                        mode: "backdrop"
                        backdropSource: rootWallpaper
                        glassRadius: theme.rBig
                    }

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 44
                        height: 44
                        glyph: launcher.remoteSessionPlatform.length ? launcher.remoteSessionPlatform : "win"
                        ink: theme.ink
                    }

                    PfSpinner {
                        anchors.centerIn: parent
                        size: 128
                        strokeWidth: 2.2
                        spinColor: theme.accent
                    }
                }

                Text {
                    text: launcher.remoteSessionLabel.length ? launcher.remoteSessionLabel : qsTr("远程设备")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: theme.sizeSessionCover
                    font.weight: Font.Bold
                    Layout.alignment: Qt.AlignHCenter
                }

                Text {
                    objectName: "remoteConnectingStatus"
                    text: launcher.remoteSessionStatus.length ? launcher.remoteSessionStatus : qsTr("正在连接…")
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    Layout.maximumWidth: 460
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 8
                }

                PfButton {
                    objectName: "cancelRemoteConnectButton"
                    darkMode: root.isDarkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("取消")
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 26
                    onClicked: launcher.closeRemoteSession()
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Top Chrome: Transparent Floating .tr (Home/Settings) OR 42px .sbar (Session)
    // ═════════════════════════════════════════════════════════════
    CustomTitleBar {
        id: titleBar
        visible: !root.remoteFullscreen
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        z: 20
        chrome: windowChrome
        targetWindow: root
        titleText: root.title
        sessionBarMode: launcher.hasActiveSession
        darkMode: root.isDarkMode
        onVisibleChanged: Qt.callLater(remoteViewport.syncRect)

        leftContent: [
            SessionTabBar {
                id: sessionTabs
                objectName: "titleBarSessionTabs"
                visible: launcher.hasActiveSession
                Layout.alignment: Qt.AlignVCenter
                darkMode: root.isDarkMode
                accent: root.accentColor
                windowActive: titleBar.windowActive
                useWindowPopup: root.isRemotePage && Qt.platform.pluginName !== "offscreen"
                activeTab: root.activeTab
                settingsOpen: root.settingsOpen
                remoteLabel: launcher.remoteSessionLabel
                remotePlatform: launcher.remoteSessionPlatform
                remoteConnected: launcher.remoteSessionConnected
                remoteFrameReady: launcher.remoteFrameReady
                remoteStatus: launcher.remoteSessionStatus
                remoteStats: launcher.remoteSessionStats

                onHomeTabClicked: {
                    root.settingsOpen = false
                    root.activeTab = "home"
                    homePage.forceActiveFocus()
                }
                onRemoteTabClicked: {
                    if (!launcher.hasActiveSession)
                        return
                    root.settingsOpen = false
                    root.activeTab = "remote"
                    Qt.callLater(remoteViewport.syncRect)
                    launcher.focusRemoteSession()
                }
                onCloseRemoteRequested: root.requestCloseRemoteSession()
            }
        ]

        rightContent: [
            // 3-state Account Pill (.acct / .acct.login / .acct.srv)
            Item {
                id: accountButton
                objectName: "titleBarAccountButton"
                property bool hitTestInteractive: true
                readonly property bool hasServerAddr: launcher.serverAddress.trim().length > 0
                readonly property bool isLoginCta: !launcher.serverLoggedIn && hasServerAddr
                readonly property bool isSrvWarn: !launcher.serverLoggedIn && !hasServerAddr
                readonly property bool compactInSession: launcher.hasActiveSession

                Layout.alignment: Qt.AlignVCenter
                implicitHeight: compactInSession ? 28 : 34
                implicitWidth: acctRow.implicitWidth + (launcher.serverLoggedIn ? 20 : 24)

                // Accent CTA background when server configured & logged out (.acct.login)
                Rectangle {
                    visible: accountButton.isLoginCta
                    anchors.fill: parent
                    radius: 999
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: theme.accentTop }
                        GradientStop { position: 1.0; color: theme.accent }
                    }
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.36)
                }

                // Glass pill background when logged in or unconfigured (.acct / .acct.srv)
                PfGlass {
                    visible: !accountButton.isLoginCta && !accountButton.compactInSession
                    anchors.fill: parent
                    darkMode: root.isDarkMode
                    mode: "overlay"
                    strong: accountArea.containsMouse || accountMenu.open
                    glassRadius: 999
                    shadowStrength: 0.24
                }

                Rectangle {
                    visible: !accountButton.isLoginCta && accountButton.compactInSession && (accountArea.containsMouse || accountMenu.open)
                    anchors.fill: parent
                    radius: 999
                    color: theme.g1
                }

                RowLayout {
                    id: acctRow
                    anchors.centerIn: parent
                    spacing: 8

                    // Logged-in avatar + dot (.pill-av)
                    Item {
                        visible: launcher.serverLoggedIn
                        width: 22
                        height: 22
                        Layout.leftMargin: -4

                        Rectangle {
                            anchors.fill: parent
                            radius: 11
                            gradient: Gradient {
                                GradientStop { position: 0.0; color: "#7AA8FF" }
                                GradientStop { position: 1.0; color: "#6A5CFF" }
                            }

                            Text {
                                anchors.centerIn: parent
                                text: launcher.serverUsername.length > 0
                                    ? launcher.serverUsername.charAt(0).toUpperCase()
                                    : "U"
                                color: "#FFFFFF"
                                font.family: theme.uiFont
                                font.pixelSize: 11
                                font.weight: Font.Bold
                            }
                        }

                        PfDot {
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.rightMargin: -2
                            anchors.bottomMargin: -2
                            darkMode: root.isDarkMode
                            status: launcher.signalingOnline ? "ok" : "warn"
                            dotSize: 8
                            halo: false
                            outlineWidth: 2
                            outlineColor: theme.wall
                        }
                    }

                    HomeIcon {
                        visible: accountButton.isSrvWarn
                        width: 15; height: 15
                        glyph: "globe"
                        ink: theme.warn
                    }

                    HomeIcon {
                        visible: accountButton.isLoginCta
                        width: 15; height: 15
                        glyph: "user"
                        ink: theme.accentInk
                    }

                    Text {
                        objectName: "titleBarAccountLabel"
                        text: launcher.serverLoggedIn
                            ? launcher.serverUsername
                            : (accountButton.hasServerAddr ? qsTr("登录") : qsTr("填写中转服务器"))
                        color: accountButton.isLoginCta
                            ? theme.accentInk
                            : (accountButton.isSrvWarn ? theme.warn : theme.ink)
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.maximumWidth: 148
                    }

                    HomeIcon {
                        visible: launcher.serverLoggedIn && !accountButton.compactInSession
                        width: 13; height: 13
                        glyph: "chevd"
                        ink: theme.muted
                    }
                }

                MouseArea {
                    id: accountArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    acceptedButtons: Qt.LeftButton
                    onClicked: {
                        if (!launcher.serverLoggedIn) {
                            if (!accountButton.hasServerAddr)
                                root.openNetworkSettings()
                            else
                                root.openServerAuthDialog("login")
                        } else if (accountMenu.open) {
                            accountMenu.close()
                        } else {
                            if (root.isRemotePage)
                                root.activeTab = "home"
                            const pt = accountButton.mapToItem(root.contentItem, accountButton.width - 240, accountButton.height + 8)
                            accountMenu.popupAt(pt.x, pt.y)
                        }
                    }
                }
            },

            // Settings Gear (.ib.glassy)
            PfIconButton {
                id: settingsButton
                objectName: "titleBarSettingsButton"
                property bool hitTestInteractive: true
                Layout.alignment: Qt.AlignVCenter
                darkMode: root.isDarkMode
                size: launcher.hasActiveSession ? "sm" : "md"
                glassy: !launcher.hasActiveSession
                active: root.settingsOpen
                glyph: "gear"
                iconSize: launcher.hasActiveSession ? 16 : 17
                tooltipText: root.settingsOpen ? qsTr("返回") : qsTr("设置")
                onClicked: {
                    root.settingsOpen = !root.settingsOpen
                    if (root.settingsOpen) {
                        Qt.callLater(() => {
                            if (settingsPageLoader.item)
                                settingsPageLoader.item.forceActiveFocus()
                        })
                    } else if (root.activeTab === "remote" && launcher.hasActiveSession) {
                        Qt.callLater(remoteViewport.syncRect)
                        launcher.focusRemoteSession()
                    } else {
                        homePage.forceActiveFocus()
                    }
                }
            }
        ]
    }

    // ═════════════════════════════════════════════════════════════
    // Top-Right Account Dropdown Menu (D.account: 240px)
    // ═════════════════════════════════════════════════════════════
    PfMenu {
        id: accountMenu
        objectName: "titleBarAccountMenu"
        darkMode: root.isDarkMode
        menuWidth: 240

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 10
            Layout.bottomMargin: 10
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            spacing: 10

            Item {
                width: 34; height: 34
                Rectangle {
                    anchors.fill: parent
                    radius: 17
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: "#7AA8FF" }
                        GradientStop { position: 1.0; color: "#6A5CFF" }
                    }
                    Text {
                        anchors.centerIn: parent
                        text: launcher.serverUsername.length > 0
                            ? launcher.serverUsername.charAt(0).toUpperCase()
                            : "U"
                        color: "#FFFFFF"
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.Bold
                    }
                }
                PfDot {
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.rightMargin: -1
                    anchors.bottomMargin: -1
                    darkMode: root.isDarkMode
                    status: launcher.signalingOnline ? "ok" : "warn"
                    dotSize: 8
                    halo: false
                    outlineWidth: 2
                    outlineColor: theme.wall
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Text {
                    text: launcher.serverUsername
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Text {
                    text: launcher.serverAddress
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 8; Layout.rightMargin: 8
            Layout.topMargin: 4; Layout.bottomMargin: 4
            height: 1; color: theme.hair
        }

        PfMenuItem {
            objectName: "accountMenuOpenWebButton"
            darkMode: root.isDarkMode
            iconGlyph: "ext"
            text: qsTr("打开网页")
            onTriggered: {
                accountMenu.close()
                launcher.openServerWebPortal()
            }
        }

        PfMenuItem {
            objectName: "accountMenuNetworkButton"
            darkMode: root.isDarkMode
            iconGlyph: "globe"
            text: qsTr("网络与账号设置")
            onTriggered: {
                accountMenu.close()
                root.openNetworkSettings()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 8; Layout.rightMargin: 8
            Layout.topMargin: 4; Layout.bottomMargin: 4
            height: 1; color: theme.hair
        }

        PfMenuItem {
            objectName: "accountMenuLogoutButton"
            darkMode: root.isDarkMode
            iconGlyph: "logout"
            danger: true
            text: qsTr("退出登录")
            onTriggered: {
                accountMenu.close()
                launcher.logoutServerAccount()
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Server Login / Register Modal Dialog (D.login)
    // ═════════════════════════════════════════════════════════════
    ServerAuthDialog {
        id: serverAuthDialog
        backend: launcher
        darkMode: root.isDarkMode
        accent: root.accentColor
        backdropSource: pageStage
    }

    // ═════════════════════════════════════════════════════════════
    // In-Session Remote Lock Unlock Modal Window (D.rUnlock: 400px)
    // ═════════════════════════════════════════════════════════════
    Window {
        id: inSessionUnlockWindow
        transientParent: root
        modality: Qt.WindowModal
        flags: Qt.Tool | Qt.FramelessWindowHint
        color: "transparent"
        visible: false
        x: root.x
        y: root.y
        width: Math.max(1, root.width)
        height: Math.max(1, root.height)

        property string unlockKind: "password"
        property bool saveToLocal: true
        property bool autoUnlock: true
        property string errorText: ""

        onVisibleChanged: {
            if (!visible) {
                inSessionUnlockInput.text = ""
                errorText = ""
                inSessionUnlockInput.passwordRevealed = false
                if (root.isRemotePage) {
                    root.requestActivate()
                    Qt.callLater(launcher.focusRemoteSession)
                }
            }
        }

        PfDialog {
            anchors.fill: parent
            darkMode: root.isDarkMode
            surfaceMode: "overlay"
            open: inSessionUnlockWindow.visible
            dialogWidth: 400
            title: qsTr("解锁远端")
            onClosed: inSessionUnlockWindow.close()

            PfSegmented {
                Layout.topMargin: 16
                Layout.bottomMargin: 12
                darkMode: root.isDarkMode
                currentValue: inSessionUnlockWindow.unlockKind
                options: [
                    { value: "password", label: qsTr("密码") },
                    { value: "pin",      label: "PIN" }
                ]
                onActivated: val => { inSessionUnlockWindow.unlockKind = String(val) }
            }

            PfTextField {
                id: inSessionUnlockInput
                Layout.fillWidth: true
                darkMode: root.isDarkMode
                iconGlyph: "lock"
                passwordField: true
                maximumLength: 128
                error: inSessionUnlockWindow.errorText.length > 0
                placeholderText: inSessionUnlockWindow.unlockKind === "pin"
                    ? qsTr("远端电脑的 PIN")
                    : qsTr("远端电脑的登录密码")
                onTextEdited: inSessionUnlockWindow.errorText = ""
                onAccepted: if (inSessionUnlockConfirm.enabled) inSessionUnlockConfirm.clicked()
            }

            RowLayout {
                visible: launcher.remoteSessionDeviceId.length > 0
                Layout.fillWidth: true
                Layout.topMargin: 14
                spacing: 10

                PfSwitch {
                    darkMode: root.isDarkMode
                    checked: inSessionUnlockWindow.saveToLocal
                    onToggled: val => { inSessionUnlockWindow.saveToLocal = val }
                }
                Text {
                    text: qsTr("记住密码")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                }

                Item { width: 12 }

                PfSwitch {
                    darkMode: root.isDarkMode
                    enabled: inSessionUnlockWindow.saveToLocal
                    checked: inSessionUnlockWindow.saveToLocal && inSessionUnlockWindow.autoUnlock
                    onToggled: val => { inSessionUnlockWindow.autoUnlock = val }
                }
                Text {
                    text: qsTr("自动解锁")
                    color: theme.ink
                    opacity: inSessionUnlockWindow.saveToLocal ? 1.0 : 0.45
                    font.family: theme.uiFont
                    font.pixelSize: 13
                }
            }

            Text {
                objectName: "inSessionUnlockErrorText"
                visible: inSessionUnlockWindow.errorText.length > 0
                text: inSessionUnlockWindow.errorText
                color: theme.err
                font.family: theme.uiFont
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.topMargin: 12
            }

            actionsData: [
                Item { Layout.fillWidth: true },
                PfButton {
                    darkMode: root.isDarkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("取消")
                    onClicked: inSessionUnlockWindow.close()
                },
                PfButton {
                    id: inSessionUnlockConfirm
                    darkMode: root.isDarkMode
                    kind: "cta"
                    size: "sm"
                    enabled: inSessionUnlockInput.text.length > 0 && !launcher.remoteUnlockBusy
                    text: qsTr("解锁")
                    onClicked: {
                        const sec = inSessionUnlockInput.text
                        inSessionUnlockWindow.errorText = ""
                        const ok = launcher.unlockRemoteWithSecret(
                            sec,
                            inSessionUnlockWindow.unlockKind,
                            inSessionUnlockWindow.saveToLocal,
                            inSessionUnlockWindow.saveToLocal && inSessionUnlockWindow.autoUnlock,
                            false)
                        if (ok) {
                            inSessionUnlockInput.text = ""
                            inSessionUnlockWindow.close()
                        } else {
                            inSessionUnlockWindow.errorText = launcher.remoteUnlockStatusText.length
                                ? launcher.remoteUnlockStatusText
                                : qsTr("解锁失败，请检查密码")
                        }
                    }
                }
            ]
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Portable First-Run System Service Onboarding Dialog (D.service)
    // ═════════════════════════════════════════════════════════════
    Loader {
        id: serviceGuideLoader
        objectName: "serviceGuideLoader"
        anchors.fill: parent
        z: 50
        active: launcher.serviceOnboardingVisible
            && !root.settingsOpen
            && !root.closeRemoteConfirmOpen
            && !root.isRemotePage
        sourceComponent: Component {
            ServiceGuideDialog {
                objectName: "serviceGuideDialog"
                anchors.fill: parent
                darkMode: root.isDarkMode
                accent: root.accentColor
                serviceInstallState: launcher.serviceInstallState
                serviceActionBusy: launcher.serviceActionBusy
                serviceActionMessage: launcher.serviceActionMessage
                cornerRounded: !(windowChrome.maximized || root.remoteFullscreen || root.visibility === Window.FullScreen)
                onAcceptRequested: launcher.acceptServiceOnboarding()
                onDismissRequested: launcher.dismissServiceOnboarding()
                Component.onCompleted: Qt.callLater(focusDefaultAction)
            }
        }
    }
}
