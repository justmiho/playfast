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
    title: "playfast"

    readonly property bool isDarkMode: Application.styleHints.colorScheme === Qt.ColorScheme.Dark
        || (Application.styleHints.colorScheme === Qt.ColorScheme.Unknown && palette.window.hslLightness < 0.5)
    readonly property color accentColor: windowChrome.windowsAccent.a > 0 ? windowChrome.windowsAccent : systemColors.accent

    Binding on color {
        when: root.isDarkMode
        value: "#000000"
    }

    property bool settingsOpen: false
    property string settingsInitialTab: "display"
    property bool agentHistoryOpen: false
    property string activeTab: "home"
    property bool wasMaximizedBeforeFullscreen: false
    property bool fullscreenToolbarShown: false
    property bool quitting: false
    property bool closeRemoteConfirmOpen: false
    readonly property bool isRemotePage: !root.settingsOpen && root.activeTab === "remote" && launcher.hasActiveSession
    readonly property bool windowMinimized: root.visibility === Window.Minimized || windowChrome.minimized
    readonly property bool agentBarOpen: Boolean(launcher.agent && launcher.agent.barVisible)
    readonly property bool remoteFullscreen: root.isRemotePage
        && (root.visibility === Window.FullScreen || windowChrome.fullscreen)
    readonly property bool remoteToolbarPopupOpen: remoteToolbarLoader.item ? remoteToolbarLoader.item.popupOpen : false
    readonly property bool fullscreenToolbarPopupOpen: fullscreenToolbarLoader.item ? fullscreenToolbarLoader.item.toolbarPopupOpen : false
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }

    function toggleAgentBar() {
        if (!launcher.agentSupported || !launcher.agent) return
        if (!launcher.agent.barVisible) {
            launcher.agent.barVisible = true
            Qt.callLater(() => {
                if (agentFloatingLoader.item) agentFloatingLoader.item.focusInput()
            })
        } else {
            launcher.agent.barVisible = false
            Qt.callLater(launcher.focusRemoteSession)
        }
    }

    function openAgentSettings() {
        root.settingsInitialTab = "agent"
        root.settingsOpen = true
        if (settingsPageLoader.item) settingsPageLoader.item.currentTab = "agent"
    }

    function closeRemoteToolbarPopups() {
        if (remoteToolbarLoader.item)
            remoteToolbarLoader.item.closePopups()
    }

    function closeFullscreenToolbarPopups() {
        if (fullscreenToolbarLoader.item)
            fullscreenToolbarLoader.item.closePopups()
    }

    function hideFullscreenToolbarWindow() {
        if (fullscreenToolbarLoader.item)
            fullscreenToolbarLoader.item.visible = false
    }

    Component.onCompleted: {
        windowChrome.window = root
        launcher.hostWindow = root
        root.visible = true
    }

    onActiveChanged: {
        if (root.active && launcher.remoteViewportVisible && launcher.remoteFrameReady
                && !root.remoteToolbarPopupOpen && !root.fullscreenToolbarPopupOpen
                && !root.closeRemoteConfirmOpen)
            launcher.focusRemoteSession()
    }
    onVisibleChanged: {
        launcher.setWindowHiddenInTray(!root.visible)
        if (!root.visible) {
            root.closeRemoteConfirmOpen = false
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.fullscreenToolbarShown = false
            root.hideFullscreenToolbarWindow()
        }
    }
    onIsRemotePageChanged: {
        if (!root.isRemotePage) {
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.fullscreenToolbarShown = false
            root.hideFullscreenToolbarWindow()
            if (root.visibility === Window.FullScreen || windowChrome.fullscreen)
                root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
        }
        Qt.callLater(remoteViewport.syncRect)
    }
    onRemoteFullscreenChanged: {
        if (!root.remoteFullscreen) {
            root.closeFullscreenToolbarPopups()
            root.fullscreenToolbarShown = false
            root.hideFullscreenToolbarWindow()
        }
        Qt.callLater(remoteViewport.syncRect)
    }
    onFullscreenToolbarShownChanged: {
        if (!root.fullscreenToolbarShown && fullscreenToolbarLoader.item && fullscreenToolbarLoader.item.toolbarHiddenY)
            fullscreenToolbarLoader.item.visible = false
    }
    onWidthChanged: Qt.callLater(remoteViewport.syncRect)
    onHeightChanged: Qt.callLater(remoteViewport.syncRect)
    onVisibilityChanged: Qt.callLater(remoteViewport.syncRect)
    onScreenChanged: Qt.callLater(remoteViewport.syncRect)

    function enterRemoteFullscreen() {
        if (!root.isRemotePage || root.remoteFullscreen)
            return
        root.closeRemoteToolbarPopups()
        root.closeFullscreenToolbarPopups()
        root.wasMaximizedBeforeFullscreen = windowChrome.maximized
        root.fullscreenToolbarShown = false
        root.hideFullscreenToolbarWindow()
        windowChrome.enterFullscreen()
        Qt.callLater(remoteViewport.syncRect)
        Qt.callLater(launcher.focusRemoteSession)
    }

    function exitRemoteFullscreen(restoreMaximized) {
        if (!root.remoteFullscreen && root.visibility !== Window.FullScreen && !windowChrome.fullscreen)
            return
        root.closeFullscreenToolbarPopups()
        root.fullscreenToolbarShown = false
        root.hideFullscreenToolbarWindow()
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
        const toolbarH = remoteToolbarLoader.item ? remoteToolbarLoader.item.barHeight : 36
        const topChrome = titleBar.barHeight + toolbarH
        if (root.remoteFullscreen || root.visibility === Window.FullScreen || windowChrome.fullscreen) {
            root.exitRemoteFullscreen(false)
            Qt.callLater(() => {
                launcher.resizeWindowToRemoteOneToOne(topChrome, 4, 4)
                Qt.callLater(remoteViewport.syncRect)
                Qt.callLater(launcher.focusRemoteSession)
            })
            return
        }
        launcher.resizeWindowToRemoteOneToOne(topChrome, 4, 4)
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

    // 隐藏到托盘且无活跃远程会话满 3 秒后释放 Qt Quick SceneGraph / D3D11 RHI 渲染资源并裁剪工作集。
    Timer {
        id: trayReleaseTimer
        interval: 3000
        repeat: false
        running: !root.visible && !root.quitting && !launcher.hasActiveSession
        onTriggered: windowChrome.releaseResourcesForTray()
    }

    // 远程会话断开或设置页关闭返回首页后（主窗口仍可见），延迟 1.5 秒回收弹窗 D3D11 上下文、QML 垃圾与堆工作集。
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
        root.closeRemoteToolbarPopups()
        root.closeFullscreenToolbarPopups()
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
        fullscreenOverlayWindow: fullscreenToolbarLoader.item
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
            if (root.visibility === Window.FullScreen || windowChrome.fullscreen)
                root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.activeTab = "home"
            if (!root.settingsOpen)
                homePage.forceActiveFocus()
            postSessionReclaimTimer.restart()
        }
        onToggleFullscreenRequested: root.toggleRemoteFullscreen()
        onOpenAgentRequested: root.toggleAgentBar()
        onQuitRequested: {
            root.quitting = true
            root.closeRemoteConfirmOpen = false
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.hideFullscreenToolbarWindow()
            Qt.quit()
        }
        onRemoteSessionChanged: {
            if (launcher.remoteMouseLocked && root.fullscreenToolbarShown) {
                root.closeFullscreenToolbarPopups()
                root.fullscreenToolbarShown = false
            }
        }
    }

    // 全屏模式下，鼠标停留在屏幕最上方满 500ms 时下滑展示工具栏
    Timer {
        id: fullscreenTopEdgeTimer
        objectName: "fullscreenTopEdgeTimer"
        interval: 500
        repeat: false
        running: root.remoteFullscreen && !root.fullscreenToolbarShown && windowChrome.cursorAtTopEdge
        onTriggered: {
            if (root.remoteFullscreen && windowChrome.cursorAtTopEdge && fullscreenToolbarLoader.item) {
                fullscreenToolbarLoader.item.visible = true
                Qt.callLater(() => {
                    if (root.remoteFullscreen)
                        root.fullscreenToolbarShown = true
                })
            }
        }
    }

    // 鼠标离开下滑工具栏且无下拉菜单打开时，短暂缓冲后上滑收起
    Timer {
        id: fullscreenToolbarHideTimer
        objectName: "fullscreenToolbarHideTimer"
        interval: 260
        repeat: false
        running: root.remoteFullscreen
            && root.fullscreenToolbarShown
            && !windowChrome.cursorAtTopEdge
            && !windowChrome.cursorOverFullscreenOverlay
            && !(fullscreenToolbarLoader.item && fullscreenToolbarLoader.item.toolbarHovered)
            && !root.fullscreenToolbarPopupOpen
        onTriggered: {
            root.fullscreenToolbarShown = false
        }
    }

    // 全屏悬浮工具栏窗口：按需懒加载，仅在远程全屏模式激活时创建顶层工具窗与第二套 RemoteToolbar。
    Loader {
        id: fullscreenToolbarLoader
        active: root.remoteFullscreen
        sourceComponent: Component {
            Window {
                id: fullscreenToolbarWindow
                objectName: "fullscreenToolbarOverlayWindow"
                transientParent: root
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
                color: "transparent"
                visible: false
                x: root.x
                y: root.y
                width: Math.max(1, root.width)
                height: fullscreenToolbar.barHeight

                readonly property bool toolbarHovered: fullscreenToolbar.hovered
                readonly property bool toolbarPopupOpen: fullscreenToolbar.popupOpen
                readonly property bool toolbarHiddenY: fullscreenToolbar.y <= -fullscreenToolbar.height + 0.5
                function closePopups() { fullscreenToolbar.closePopups() }

                Item {
                    anchors.fill: parent
                    clip: true
                    AppToolTipStyle {
                        darkMode: root.isDarkMode
                        useWindowPopup: Qt.platform.pluginName !== "offscreen"
                    }

                    RemoteToolbar {
                        id: fullscreenToolbar
                        objectName: "fullscreenRemoteToolbar"
                        width: parent.width
                        height: barHeight
                        y: root.fullscreenToolbarShown ? 0 : -height
                        floatingOverlay: true
                        darkMode: root.isDarkMode
                        accent: root.accentColor
                        remoteWidth: launcher.remoteVideoWidth
                        remoteHeight: launcher.remoteVideoHeight
                        remotePhysicalWidth: launcher.remotePhysicalWidth
                        remotePhysicalHeight: launcher.remotePhysicalHeight
                        resolutionText: launcher.remoteResolutionText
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
                        agentReady: launcher.agentSupported && launcher.remoteFrameReady && Boolean(launcher.agent && launcher.agent.hostAvailable)
                        fullscreen: true

                        Behavior on y {
                            NumberAnimation {
                                duration: root.fullscreenToolbarShown ? 200 : 170
                                easing.type: root.fullscreenToolbarShown ? Easing.OutCubic : Easing.InCubic
                            }
                        }

                        onYChanged: {
                            if (!root.fullscreenToolbarShown && y <= -height + 0.5 && fullscreenToolbarWindow.visible) {
                                fullscreenToolbar.closePopups()
                                fullscreenToolbarWindow.visible = false
                                if (root.active && root.isRemotePage)
                                    launcher.focusRemoteSession()
                            }
                        }

                        onPopupOpenChanged: {
                            if (!popupOpen && root.isRemotePage) {
                                root.requestActivate()
                                Qt.callLater(launcher.focusRemoteSession)
                            }
                        }

                        onDisplaySelected: (displayIndex) => {
                            launcher.selectRemoteDisplay(displayIndex)
                            root.requestActivate()
                            launcher.focusRemoteSession()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                        onFormatSelected: (codec, chroma444) => {
                            launcher.selectRemoteFormat(codec, chroma444)
                            root.requestActivate()
                            launcher.focusRemoteSession()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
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
    }

    // MiniSkydive 同源透明叠加层（屏幕标注 ink / 虚拟 AI 光标 / 点击波纹 / 底部字幕，完全点击穿透）
    Loader {
        id: agentOverlayLoader
        active: launcher.agentSupported && root.isRemotePage && launcher.remoteViewportVisible
            && Boolean(launcher.agent && (launcher.agent.inkItems.length > 0 || launcher.agent.cursorVisible
                                          || launcher.agent.ripples.length > 0 || launcher.agent.captionText.length > 0))
        sourceComponent: Component {
            AgentOverlayWindow {
                id: agentOverlayWin
                transientParent: root
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: true

                readonly property int viewportInset: (windowChrome.maximized || root.remoteFullscreen || root.visibility === Window.FullScreen) ? 0 : 4
                readonly property point viewportOrigin: remoteViewport.mapToItem(root.contentItem, 0, 0)
                readonly property real hostW: Math.max(1, remoteViewport.width - viewportInset * 2)
                readonly property real hostH: Math.max(1, remoteViewport.height - viewportInset)
                readonly property rect fittedVideoRect: {
                    const fw = launcher.remoteVideoWidth
                    const fh = launcher.remoteVideoHeight
                    if (fw <= 0 || fh <= 0) {
                        return Qt.rect(0, 0, hostW, hostH)
                    }
                    const scale = Math.min(hostW / fw, hostH / fh)
                    let vw = fw * scale
                    let vh = fh * scale
                    if (fw <= hostW && fh <= hostH && Math.abs(vw - fw) <= 2 && Math.abs(vh - fh) <= 2) {
                        vw = fw
                        vh = fh
                    } else {
                        vw = Math.round(vw)
                        vh = Math.round(vh)
                    }
                    vw = Math.max(1, vw)
                    vh = Math.max(1, vh)
                    const ox = Math.floor((hostW - vw) * 0.5)
                    const oy = Math.floor((hostH - vh) * 0.5)
                    return Qt.rect(ox, oy, vw, vh)
                }

                x: root.x + Math.round(viewportOrigin.x + viewportInset + fittedVideoRect.x)
                y: root.y + Math.round(viewportOrigin.y + fittedVideoRect.y)
                width: Math.max(1, Math.round(fittedVideoRect.width))
                height: Math.max(1, Math.round(fittedVideoRect.height))
            }
        }
    }

    // MiniSkydive 同源底部悬浮条 + 快捷抽屉 + 回复卡片
    Loader {
        id: agentFloatingLoader
        active: launcher.agentSupported && root.isRemotePage && launcher.remoteViewportVisible && root.agentBarOpen
        sourceComponent: Component {
            AgentFloatingWindow {
                transientParent: root
                agent: launcher.agent
                darkMode: root.isDarkMode
                accent: root.accentColor
                quitting: root.quitting
                visible: true
                onOpenSettingsRequested: root.openAgentSettings()
                onOpenHistoryRequested: root.agentHistoryOpen = true
                onDismissRequested: {
                    if (launcher.agent) launcher.agent.barVisible = false
                    Qt.callLater(launcher.focusRemoteSession)
                }
            }
        }
    }

    // MiniSkydive 完整任务历史窗口
    Loader {
        id: agentHistoryLoader
        active: launcher.agentSupported && root.agentHistoryOpen
        sourceComponent: Component {
            AgentHistoryWindow {
                transientParent: root
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: root.visible && !root.windowMinimized
                onClosing: root.agentHistoryOpen = false
            }
        }
    }

    // 断开远程连接二次确认弹窗：按需懒加载，关闭即销毁全窗口透明 SwapChain。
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

        onShowWindowRequested: root.bringToFront()
        onEnableServiceRequested: {
            if (launcher.serviceInstallState === "stopped")
                launcher.startSystemService()
            else if (!launcher.serviceManaged)
                launcher.installAndStartService()
        }
        onQuitRequested: {
            root.quitting = true
            root.closeRemoteConfirmOpen = false
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.hideFullscreenToolbarWindow()
            Qt.quit()
        }
    }

    ColumnLayout {
        id: mainLayout
        anchors.fill: parent
        spacing: 0
        AppToolTipStyle {
            darkMode: root.isDarkMode
            useWindowPopup: root.isRemotePage && Qt.platform.pluginName !== "offscreen"
        }

        CustomTitleBar {
            id: titleBar
            visible: !root.remoteFullscreen
            Layout.fillWidth: true
            Layout.preferredHeight: barHeight
            chrome: windowChrome
            targetWindow: root
            titleText: root.title
            showBrandWordmark: !launcher.hasActiveSession || root.width >= 580
            darkMode: root.isDarkMode
            onVisibleChanged: Qt.callLater(remoteViewport.syncRect)

            leftContent: [
                SessionTabBar {
                    id: sessionTabs
                    objectName: "titleBarSessionTabs"
                    visible: launcher.hasActiveSession
                    Layout.fillHeight: true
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
                Rectangle {
                    id: settingsButton
                    objectName: "titleBarSettingsButton"
                    property bool hitTestInteractive: true
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 34
                    implicitHeight: 28
                    radius: 6
                    color: settingsArea.pressed
                        ? titleBar.pressBg
                        : (settingsArea.containsMouse || root.settingsOpen ? titleBar.hoverBg : "transparent")

                    Behavior on color { ColorAnimation { duration: 90 } }

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 15
                        height: 15
                        glyph: "settings"
                        ink: root.settingsOpen ? root.accentColor : titleBar.fgColor
                    }

                    MouseArea {
                        id: settingsArea
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton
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

                    AppToolTip {
                        objectName: "titleBarSettingsToolTip"
                        darkMode: root.isDarkMode
                        useWindowPopup: root.isRemotePage && Qt.platform.pluginName !== "offscreen"
                        visible: settingsArea.containsMouse
                        delay: 450
                        text: root.settingsOpen ? qsTr("返回") : qsTr("设置")
                        y: parent.height + 6
                    }
                }
            ]
        }

        // 当前页面为远程画面（非全屏）时显示在标题栏下方的工具栏（无活跃远程会话时完全卸载）
        Loader {
            id: remoteToolbarLoader
            active: launcher.hasActiveSession
            visible: root.isRemotePage && !root.remoteFullscreen
            Layout.fillWidth: true
            Layout.preferredHeight: visible && item ? item.barHeight : 0
            onVisibleChanged: Qt.callLater(remoteViewport.syncRect)
            onHeightChanged: Qt.callLater(remoteViewport.syncRect)
            sourceComponent: Component {
                RemoteToolbar {
                    id: remoteToolbar
                    objectName: "remoteSessionToolbar"
                    darkMode: root.isDarkMode
                    accent: root.accentColor
                    remoteWidth: launcher.remoteVideoWidth
                    remoteHeight: launcher.remoteVideoHeight
                    remotePhysicalWidth: launcher.remotePhysicalWidth
                    remotePhysicalHeight: launcher.remotePhysicalHeight
                    resolutionText: launcher.remoteResolutionText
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
                    agentReady: launcher.agentSupported && launcher.remoteFrameReady && Boolean(launcher.agent && launcher.agent.hostAvailable)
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
                        launcher.focusRemoteSession()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onFormatSelected: (codec, chroma444) => {
                        launcher.selectRemoteFormat(codec, chroma444)
                        root.requestActivate()
                        launcher.focusRemoteSession()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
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

        StackLayout {
            id: mainStack
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: root.settingsOpen
                ? 1
                : ((root.activeTab === "remote" && launcher.hasActiveSession) ? 2 : 0)
            onXChanged: remoteViewport.syncRect()
            onYChanged: remoteViewport.syncRect()
            onWidthChanged: remoteViewport.syncRect()
            onHeightChanged: remoteViewport.syncRect()

            HomePage {
                id: homePage
                Layout.fillWidth: true
                Layout.fillHeight: true
                backend: launcher
                darkMode: root.isDarkMode
                accent: root.accentColor
            }

            // 设置页按需懒加载：主页待机时释放全部设置控件、图标曲线网格与图标纹理。
            Loader {
                id: settingsPageLoader
                active: root.settingsOpen
                Layout.fillWidth: true
                Layout.fillHeight: true
                sourceComponent: Component {
                    SettingsPage {
                        id: settingsPage
                        backend: launcher
                        darkMode: root.isDarkMode
                        accent: root.accentColor
                        currentTab: root.settingsInitialTab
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

            Rectangle {
                id: remoteViewport
                objectName: "remoteSessionViewport"
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: "#000000"

                function syncRect() {
                    if (!root.contentItem || width < 1 || height < 1)
                        return
                    const inset = (windowChrome.maximized || root.remoteFullscreen || root.visibility === Window.FullScreen) ? 0 : 4
                    const pos = mapToItem(root.contentItem, 0, 0)
                    const vw = Math.max(1, width - inset * 2)
                    const vh = Math.max(1, height - inset)
                    launcher.updateRemoteViewportRect(pos.x + inset, pos.y, vw, vh)
                }

                onXChanged: syncRect()
                onYChanged: syncRect()
                onWidthChanged: syncRect()
                onHeightChanged: syncRect()
                Component.onCompleted: Qt.callLater(syncRect)

                // 首帧画面尚未就绪前显示简洁的深色连接等待界面，避免黑屏闪烁
                ColumnLayout {
                    anchors.centerIn: parent
                    visible: !launcher.remoteFrameReady
                    spacing: 14

                    Rectangle {
                        Layout.alignment: Qt.AlignHCenter
                        implicitWidth: 56
                        implicitHeight: 56
                        radius: 16
                        color: "#19191c"
                        border.width: 1
                        border.color: "#303036"

                        HomeIcon {
                            anchors.centerIn: parent
                            width: 26
                            height: 26
                            glyph: launcher.remoteSessionPlatform.length ? launcher.remoteSessionPlatform : "device"
                            ink: "#f2f3f6"
                        }
                    }

                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: launcher.remoteSessionLabel.length ? launcher.remoteSessionLabel : qsTr("远程设备")
                        color: "#f2f3f6"
                        font.pixelSize: 18
                        font.weight: Font.DemiBold
                    }

                    Text {
                        objectName: "remoteConnectingStatus"
                        Layout.alignment: Qt.AlignHCenter
                        Layout.maximumWidth: 460
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        lineHeight: 1.35
                        text: launcher.remoteSessionStatus.length ? launcher.remoteSessionStatus : qsTr("正在连接…")
                        color: "#a7a9b4"
                        font.pixelSize: 13
                    }

                    Button {
                        id: cancelConnectButton
                        objectName: "cancelRemoteConnectButton"
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: 6
                        implicitWidth: 112
                        implicitHeight: 36
                        hoverEnabled: true
                        text: qsTr("取消连接")
                        contentItem: Text {
                            text: cancelConnectButton.text
                            color: "#e6e7ec"
                            font.pixelSize: 13
                            font.weight: Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 9
                            color: cancelConnectButton.down
                                ? "#2c2c34"
                                : (cancelConnectButton.hovered ? "#232329" : "#19191c")
                            border.width: 1
                            border.color: "#303036"
                        }
                        onClicked: launcher.closeRemoteSession()
                    }
                }
            }
        }
    }

    // 绿色便携版首次启动权限引导（安装版已默认注册 SYSTEM 服务，不会弹出；选择后持久化不再重复打扰）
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
                id: serviceGuideDialog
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
