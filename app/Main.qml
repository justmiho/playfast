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
    readonly property bool agentBarOpen: Boolean(launcher.agentSupported && launcher.agentBarEnabled)
    readonly property bool remoteFullscreen: root.isRemotePage
        && (root.visibility === Window.FullScreen || windowChrome.fullscreen)
    readonly property bool remoteToolbarPopupOpen: remoteToolbarLoader.item ? remoteToolbarLoader.item.popupOpen : false
    readonly property bool fullscreenToolbarPopupOpen: fullscreenToolbarLoader.item ? fullscreenToolbarLoader.item.toolbarPopupOpen : false
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }

    function toggleAgentBar() {
        if (!launcher.agentSupported) return
        const nextEnabled = !launcher.agentBarEnabled
        launcher.setAgentBarEnabled(nextEnabled)
        if (nextEnabled) {
            Qt.callLater(() => {
                if (agentFloatingLoader.item) agentFloatingLoader.item.focusInput()
            })
        } else if (launcher.agentInRemoteMode) {
            Qt.callLater(launcher.focusRemoteSession)
        } else {
            Qt.callLater(launcher.restorePreviousForegroundWindow)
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
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
            root.fullscreenToolbarShown = false
            root.hideFullscreenToolbarWindow()
        }
    }
    onWindowMinimizedChanged: launcher.setWindowMinimized(root.windowMinimized)
    onIsRemotePageChanged: {
        if (!root.isRemotePage) {
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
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
            if (inSessionUnlockWindow.visible)
                inSessionUnlockWindow.close()
            if (root.visibility === Window.FullScreen || windowChrome.fullscreen)
                root.exitRemoteFullscreen(root.wasMaximizedBeforeFullscreen)
            root.closeRemoteToolbarPopups()
            root.closeFullscreenToolbarPopups()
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
                        onResolutionModeSelected: (mode) => {
                            launcher.setRemoteResolutionMode(mode)
                            root.requestActivate()
                            launcher.focusRemoteSession()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                        onDisplayModeSelected: (width, height, refreshHz) => {
                            launcher.setRemoteDisplayMode(width, height, refreshHz)
                            root.requestActivate()
                            launcher.focusRemoteSession()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                        onRestoreDisplayModeRequested: {
                            launcher.restoreRemoteDisplayMode()
                            root.requestActivate()
                            launcher.focusRemoteSession()
                            Qt.callLater(launcher.focusRemoteSession)
                        }
                        onBitrateChanged: (bitrateKbps, fixedMode) => {
                            launcher.setRemoteBitrate(bitrateKbps, fixedMode)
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

    // MiniSkydive 同源透明叠加层（仅绘制屏幕标注、虚拟光标与点击波纹，绑定目标屏/远控画面）
    Loader {
        id: agentOverlayLoader
        active: launcher.agentSupported
            && ((!launcher.agentInRemoteMode && launcher.agentBarEnabled)
                || (launcher.agentInRemoteMode && root.isRemotePage && launcher.remoteViewportVisible))
            && Boolean(launcher.agent && (launcher.agent.inkItems.length > 0 || launcher.agent.cursorVisible
                                          || launcher.agent.ripples.length > 0))
        sourceComponent: Component {
            AgentOverlayWindow {
                id: agentOverlayWin
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: localDesktopMode ? null : root
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: true
                onCaptureExclusionSyncRequested: (winObj, excluded) => launcher.setWindowCaptureExcluded(winObj, excluded)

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

                x: localDesktopMode
                    ? launcher.localAgentOverlayRect.x
                    : (root.x + Math.round(viewportOrigin.x + viewportInset + fittedVideoRect.x))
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

    // 独立点击穿透毛玻璃字幕窗口：始终锚定在悬浮条/悬浮球当前所在的显示器（彻底解决多屏拖动后字幕错位）
    Loader {
        id: agentCaptionLoader
        active: launcher.agentSupported
            && ((!launcher.agentInRemoteMode && launcher.agentBarEnabled)
                || (launcher.agentInRemoteMode && root.isRemotePage && launcher.remoteViewportVisible))
            && Boolean(launcher.agent && launcher.agent.captionText.length > 0)
        sourceComponent: Component {
            AgentCaptionWindow {
                id: agentCaptionWin
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: localDesktopMode ? null : root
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

    // MiniSkydive 统一悬浮条 / 悬浮球（未连远端或最小化时控本机，连上远端即原地切换为远端 AI 状态）
    Loader {
        id: agentFloatingLoader
        active: launcher.agentSupported && launcher.agentBarEnabled
            && (!launcher.agentInRemoteMode || (root.isRemotePage && launcher.remoteViewportVisible))
        sourceComponent: Component {
            AgentFloatingWindow {
                localDesktopMode: !launcher.agentInRemoteMode
                transientParent: localDesktopMode ? null : root
                agent: launcher.agent
                targetLabel: launcher.activeAgentTargetLabel
                targetBounds: launcher.localAgentOverlayRect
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

    // MiniSkydive 完整任务历史窗口
    Loader {
        id: agentHistoryLoader
        active: launcher.agentSupported && root.agentHistoryOpen
        sourceComponent: Component {
            AgentHistoryWindow {
                id: historyWin
                transientParent: launcher.agentInRemoteMode ? root : null
                agent: launcher.agent
                darkMode: root.isDarkMode
                visible: launcher.agentInRemoteMode ? (root.visible && !root.windowMinimized) : true
                Component.onCompleted: Qt.callLater(() => launcher.setWindowCaptureExcluded(historyWin, !launcher.agentInRemoteMode))
                onVisibleChanged: if (visible) Qt.callLater(() => launcher.setWindowCaptureExcluded(historyWin, !launcher.agentInRemoteMode))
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
                    onResolutionModeSelected: (mode) => {
                        launcher.setRemoteResolutionMode(mode)
                        root.requestActivate()
                        launcher.focusRemoteSession()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onDisplayModeSelected: (width, height, refreshHz) => {
                        launcher.setRemoteDisplayMode(width, height, refreshHz)
                        root.requestActivate()
                        launcher.focusRemoteSession()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onRestoreDisplayModeRequested: {
                        launcher.restoreRemoteDisplayMode()
                        root.requestActivate()
                        launcher.focusRemoteSession()
                        Qt.callLater(launcher.focusRemoteSession)
                    }
                    onBitrateChanged: (bitrateKbps, fixedMode) => {
                        launcher.setRemoteBitrate(bitrateKbps, fixedMode)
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

        // 远端锁屏自动/一键解锁提示条（停靠于工具栏下方；全屏锁屏时同样显示，避免全屏无法解锁）
        Rectangle {
            id: remoteLockBanner
            objectName: "remoteLockBanner"
            visible: root.isRemotePage && launcher.hasActiveSession && launcher.remoteLocked
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 36 : 0
            color: root.isDarkMode ? "#1b1d24" : "#eef4ff"
            onVisibleChanged: Qt.callLater(remoteViewport.syncRect)
            onHeightChanged: Qt.callLater(remoteViewport.syncRect)

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: root.isDarkMode ? "#2c3140" : "#cddcf5"
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8

                HomeIcon {
                    width: 14
                    height: 14
                    glyph: "lock"
                    ink: launcher.remoteUnlockError
                        ? (root.isDarkMode ? "#ff7b72" : "#c6372c")
                        : root.accentColor
                }

                Text {
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    font.pixelSize: 12
                    color: launcher.remoteUnlockError
                        ? (root.isDarkMode ? "#ff9e96" : "#b82e25")
                        : (root.isDarkMode ? "#eef0f4" : "#1c2028")
                    text: {
                        if (!launcher.remoteCanUnlock)
                            return qsTr("远端处于锁屏状态，需在被控端启用 SYSTEM 系统服务才能操作锁屏")
                        if (launcher.remoteUnlockStatusText.length)
                            return launcher.remoteUnlockStatusText
                        if (launcher.remoteHasUnlockSecret)
                            return qsTr("远端已锁定 · 已保存本机加密解锁凭据")
                        return qsTr("远端已锁定 · 可设置本机加密解锁密码以便下次自动解锁")
                    }
                }

                Button {
                    visible: launcher.remoteCanUnlock && launcher.remoteHasUnlockSecret
                    enabled: !launcher.remoteUnlockBusy
                    implicitHeight: 24
                    leftPadding: 10
                    rightPadding: 10
                    text: launcher.remoteUnlockBusy ? qsTr("解锁中…") : qsTr("一键解锁")
                    contentItem: Text {
                        text: parent.text
                        color: "#ffffff"
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? root.accentColor : Qt.alpha(root.accentColor, 0.45)
                    }
                    onClicked: launcher.unlockRemoteNow(false)
                }

                Button {
                    visible: launcher.remoteCanUnlock
                    enabled: !launcher.remoteUnlockBusy
                    implicitHeight: 24
                    leftPadding: 9
                    rightPadding: 9
                    text: launcher.remoteHasUnlockSecret ? qsTr("修改密码") : qsTr("输入并保存解锁密码")
                    contentItem: Text {
                        text: parent.text
                        color: root.isDarkMode ? "#eef0f4" : "#1c2028"
                        font.pixelSize: 11
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: root.isDarkMode ? "#262a35" : "#ffffff"
                        border.color: root.isDarkMode ? "#383d4c" : "#c8d4e6"
                    }
                    onClicked: {
                        inSessionUnlockInput.text = ""
                        inSessionUnlockWindow.errorText = ""
                        inSessionUnlockWindow.unlockKind = launcher.remoteUnlockKind || "password"
                        inSessionUnlockWindow.saveToLocal = true
                        inSessionUnlockWindow.autoUnlock = launcher.remoteHasUnlockSecret ? launcher.remoteAutoUnlockEnabled : true
                        inSessionUnlockWindow.showSecret = false
                        inSessionUnlockWindow.x = root.x + Math.round((root.width - inSessionUnlockWindow.width) / 2)
                        inSessionUnlockWindow.y = root.y + Math.round((root.height - inSessionUnlockWindow.height) / 2)
                        inSessionUnlockWindow.show()
                        inSessionUnlockWindow.requestActivate()
                        Qt.callLater(() => inSessionUnlockInput.forceActiveFocus())
                    }
                }

                Button {
                    visible: launcher.remoteCanUnlock
                    enabled: !launcher.remoteUnlockBusy
                    implicitHeight: 24
                    leftPadding: 8
                    rightPadding: 8
                    text: "Ctrl+Alt+Del"
                    contentItem: Text {
                        text: parent.text
                        color: root.isDarkMode ? "#a7a9b4" : "#5d6572"
                        font.family: "Cascadia Mono, Consolas, monospace"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: "transparent"
                        border.color: root.isDarkMode ? "#383d4c" : "#c8d4e6"
                    }
                    onClicked: launcher.sendRemoteCtrlAltDel()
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

    // 会话内锁屏解锁录入浮窗（独立 Window 浮于原生 Win32 视频子窗口之上）
    Window {
        id: inSessionUnlockWindow
        transientParent: root
        modality: Qt.WindowModal
        flags: Qt.Dialog | Qt.WindowTitleHint | Qt.WindowCloseButtonHint
        title: qsTr("远程锁屏解锁")
        width: 400
        height: 316
        minimumWidth: 360
        minimumHeight: 292
        color: root.isDarkMode ? "#19191c" : "#ffffff"
        visible: false

        property string unlockKind: "password"
        property bool saveToLocal: true
        property bool autoUnlock: true
        property bool showSecret: false
        property string errorText: ""

        onVisibleChanged: {
            if (!visible) {
                inSessionUnlockInput.text = ""
                errorText = ""
                showSecret = false
                if (root.isRemotePage) {
                    root.requestActivate()
                    Qt.callLater(launcher.focusRemoteSession)
                }
            }
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 11

            Text {
                Layout.fillWidth: true
                text: qsTr("输入远端 Windows 解锁密码或 PIN 码（仅在本机 DPAPI 加密保存，绝不留在被控端）")
                color: root.isDarkMode ? "#a7a9b4" : "#5d6572"
                font.pixelSize: 12
                lineHeight: 1.35
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { id: "password", label: qsTr("系统密码（回车）") },
                        { id: "pin", label: qsTr("Windows PIN 码") }
                    ]
                    delegate: AbstractButton {
                        id: sessKindBtn
                        required property var modelData
                        readonly property bool selected: inSessionUnlockWindow.unlockKind === modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 32
                        background: Rectangle {
                            radius: 8
                            color: sessKindBtn.selected
                                ? Qt.alpha(root.accentColor, root.isDarkMode ? 0.24 : 0.14)
                                : (root.isDarkMode ? "#131315" : "#f1f3f7")
                            border.width: sessKindBtn.selected ? 1.5 : 1
                            border.color: sessKindBtn.selected ? root.accentColor : (root.isDarkMode ? "#303036" : "#dce0e6")
                        }
                        contentItem: Text {
                            text: sessKindBtn.modelData.label
                            color: sessKindBtn.selected ? root.accentColor : (root.isDarkMode ? "#f2f3f6" : "#20252d")
                            font.pixelSize: 12
                            font.weight: sessKindBtn.selected ? Font.DemiBold : Font.Normal
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: inSessionUnlockWindow.unlockKind = sessKindBtn.modelData.id
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                TextField {
                    id: inSessionUnlockInput
                    Layout.fillWidth: true
                    implicitHeight: 38
                    font.pixelSize: 14
                    maximumLength: 128
                    color: root.isDarkMode ? "#f2f3f6" : "#20252d"
                    placeholderText: inSessionUnlockWindow.unlockKind === "pin" ? qsTr("输入 PIN 码") : qsTr("输入登录密码")
                    echoMode: inSessionUnlockWindow.showSecret ? TextInput.Normal : TextInput.Password
                    passwordMaskDelay: 0
                    inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                    background: Rectangle {
                        radius: 8
                        color: root.isDarkMode ? "#131315" : "#f6f7fa"
                        border.color: parent.activeFocus ? root.accentColor : (root.isDarkMode ? "#303036" : "#dce0e6")
                    }
                    onTextEdited: inSessionUnlockWindow.errorText = ""
                    onAccepted: if (inSessionUnlockConfirm.enabled) inSessionUnlockConfirm.clicked()
                }
                Button {
                    implicitWidth: 36
                    implicitHeight: 38
                    contentItem: Item {
                        HomeIcon {
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            glyph: inSessionUnlockWindow.showSecret ? "eye" : "eye-off"
                            ink: root.isDarkMode ? "#a7a9b4" : "#5d6572"
                        }
                    }
                    background: Rectangle {
                        radius: 8
                        color: root.isDarkMode ? "#202024" : "#f1f3f7"
                        border.color: root.isDarkMode ? "#303036" : "#dce0e6"
                    }
                    onClicked: inSessionUnlockWindow.showSecret = !inSessionUnlockWindow.showSecret
                }
            }

            RowLayout {
                visible: launcher.remoteSessionDeviceId.length > 0
                Layout.fillWidth: true
                spacing: 12

                CheckBox {
                    checked: inSessionUnlockWindow.saveToLocal
                    text: qsTr("加密保存在本机")
                    onToggled: inSessionUnlockWindow.saveToLocal = checked
                }

                CheckBox {
                    enabled: inSessionUnlockWindow.saveToLocal
                    checked: inSessionUnlockWindow.saveToLocal && inSessionUnlockWindow.autoUnlock
                    text: qsTr("下次自动解锁")
                    onToggled: inSessionUnlockWindow.autoUnlock = checked
                }
            }

            Text {
                objectName: "inSessionUnlockErrorText"
                visible: inSessionUnlockWindow.errorText.length > 0
                Layout.fillWidth: true
                text: inSessionUnlockWindow.errorText
                color: root.isDarkMode ? "#ff9e96" : "#b82e25"
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            Item { Layout.fillHeight: true }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    implicitWidth: 74
                    implicitHeight: 34
                    text: qsTr("取消")
                    onClicked: inSessionUnlockWindow.close()
                }
                Button {
                    id: inSessionUnlockConfirm
                    implicitWidth: 96
                    implicitHeight: 34
                    enabled: inSessionUnlockInput.text.length > 0 && !launcher.remoteUnlockBusy
                    text: qsTr("立即解锁")
                    contentItem: Text {
                        text: parent.text
                        color: "#ffffff"
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 8
                        color: parent.enabled ? root.accentColor : Qt.alpha(root.accentColor, 0.45)
                    }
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
                                : qsTr("解锁密码格式无效或当前无法解锁，请检查后重试")
                        }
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
