pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: bar

    required property bool darkMode
    property color accent: "#3B8CFF"
    property bool floatingOverlay: false
    property bool useWindowPopup: Qt.platform.pluginName !== "offscreen"

    property int remoteWidth: 0
    property int remoteHeight: 0
    property int remotePhysicalWidth: 0
    property int remotePhysicalHeight: 0
    property string resolutionText: ""
    property string resolutionMode: "native"
    property string bitrateMode: "auto"
    property int bitrateKbps: 20000
    property int targetBitrateKbps: 0
    property int rxBitrateKbps: 0
    property var displayModes: []
    property bool displayModeModified: false
    property int originalPhysicalWidth: 0
    property int originalPhysicalHeight: 0
    property int localScreenWidth: 0
    property int localScreenHeight: 0

    property double latencyMs: -1
    property double rttMs: -1
    property string latencyText: ""
    property string remoteStats: ""

    property var displays: []
    property int activeDisplayIndex: 0
    property int displayCount: 1
    property string activeDisplayLabel: ""

    property int activeCodec: 0
    property bool activeChroma444: false
    property bool currentCodecSupports444: false
    property bool currentCodecSupports420: true
    property string activeFormatLabel: ""
    property var availableFormats: []

    // 0 = unknown, 1 = P2P/LAN direct, 2 = UDP Relay
    property int connectionMode: 0
    property bool connectionDirectIp: false
    property bool canForceRelay: false
    property bool canRestoreDirect: false
    property bool connectionSwitching: false
    property int connectionSwitchTarget: 0

    property bool audioActive: true
    property bool audioMuted: false
    property bool systemKeysGrabbed: true
    property bool mouseLocked: false
    property bool privacySupported: false
    property bool privacyEnabled: false
    property bool transferActive: false
    property int transferProgressPermille: 0
    property string transferStatusText: ""
    property bool agentReady: false
    property bool agentActive: false
    property bool fullscreen: false

    readonly property int barHeight: 44
    readonly property real pillWidth: pillFrame.width
    readonly property bool hovered: pillHover.hovered
    readonly property bool popupOpen: resolutionPopup.visible
        || displayPopup.visible
        || codecPopup.visible
        || bitratePopup.visible
        || connectionPopup.visible
        || shortcutsPopup.visible

    signal displaySelected(int displayIndex)
    signal formatSelected(int codec, bool chroma444)
    signal resolutionModeSelected(string mode)
    signal displayModeSelected(int width, int height, int refreshHz)
    signal restoreDisplayModeRequested()
    signal bitrateChanged(int bitrateKbps, bool fixedMode)
    signal forceRelayRequested()
    signal restoreDirectRequested()
    signal audioMuteToggleRequested()
    signal systemKeysGrabToggleRequested()
    signal privacyToggleRequested()
    signal relativeMouseToggleRequested()
    signal oneToOneRequested()
    signal fullscreenToggleRequested()
    signal agentRequested()

    function closePopups() {
        resolutionPopup.close()
        displayPopup.close()
        codecPopup.close()
        bitratePopup.close()
        connectionPopup.close()
        shortcutsPopup.close()
    }

    function openPopupBelow(popup, anchorBtn) {
        const wasOpen = popup.visible
        closePopups()
        if (wasOpen)
            return
        const pt = anchorBtn.mapToItem(bar, 0, anchorBtn.height + 8)
        popup.x = Math.max(6, Math.min(Math.round(pt.x + (anchorBtn.width - popup.width) * 0.5),
                                       Math.max(6, bar.width - popup.width - 6)))
        popup.y = Math.round(pt.y)
        popup.open()
    }

    Theme {
        id: theme
        dark: bar.darkMode
    }

    implicitWidth: 760
    implicitHeight: barHeight
    height: barHeight

    // Responsive compaction levels so the centered pill never overflows narrow windows (down to 460px)
    readonly property bool compact1: width < (agentReady ? 1000 : 740)
    readonly property bool compact2: width < (agentReady ? 860 : 680)
    readonly property bool compact3: width < (agentReady ? 700 : 580)
    readonly property real btnPad: compact3 ? 4 : (compact2 ? 6 : 9)
    readonly property real icoBtnW: compact3 ? 25 : 30

    readonly property bool hasMultiDisplays: displayCount > 1 || (displays && displays.length > 1)
    readonly property bool hasMultiCodecs: availableFormats && availableFormats.length > 1
    readonly property bool canSwitchConnection: !connectionDirectIp && !connectionSwitching
        && ((connectionMode === 1 && canForceRelay) || (connectionMode === 2 && canRestoreDirect))

    readonly property string resolvedResolutionText: {
        if (resolutionText && resolutionText.length > 0)
            return resolutionText
        if (remoteWidth > 0 && remoteHeight > 0)
            return remoteWidth + "×" + remoteHeight
        return "--"
    }

    readonly property string resolvedLatencyText: {
        if (latencyText && latencyText.length > 0)
            return latencyText
        if (latencyMs >= 0)
            return Math.round(latencyMs) + " ms"
        return "-- ms"
    }

    readonly property string resolvedBitrateLabel: {
        const mbps = Math.max(2, Math.round((bitrateKbps > 0 ? bitrateKbps : 20000) / 1000))
        return mbps + "M"
    }

    readonly property string resolvedConnectionText: {
        if (connectionSwitching)
            return qsTr("切换中…")
        if (connectionDirectIp)
            return qsTr("IP 直连")
        if (connectionMode === 2)
            return qsTr("中继")
        if (connectionMode === 1)
            return qsTr("P2P 直连")
        return "--"
    }

    readonly property string resolvedConnectionTip: {
        if (connectionSwitching) {
            return connectionSwitchTarget === 2
                ? qsTr("正在切换至中继…")
                : qsTr("正在切回 P2P 直连…")
        }
        return resolvedConnectionText
    }

    onCanSwitchConnectionChanged: {
        if (!canSwitchConnection && connectionPopup.visible)
            connectionPopup.close()
    }

    // ═════════════════════════════════════════════════════════════
    // Centered Pill Overlay Toolbar (.glass.toolbar — strictly NO blur)
    // ═════════════════════════════════════════════════════════════
    Item {
        id: pillFrame
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(Math.max(120, bar.width - 4), pillRow.implicitWidth + (bar.compact3 ? 6 : 12))
        height: 38

        HoverHandler {
            id: pillHover
        }

        PfGlass {
            anchors.fill: parent
            darkMode: bar.darkMode
            mode: "overlay"
            floatingWindowSurface: true
            glassRadius: 999
            shadowStrength: 0.6
        }

        RowLayout {
            id: pillRow
            anchors.centerIn: parent
            spacing: bar.compact3 ? 1 : 2

            // Reusable pill button (.toolbar .tb)
            component TbPill: Item {
                id: tb
                property bool isOpen: false
                property bool isActive: false
                property bool iconOnly: false
                property bool interactiveClick: true
                property string tipText: ""
                property string tipObjectName: ""
                default property alias inner: tbRow.data
                signal clicked()

                implicitWidth: iconOnly ? bar.icoBtnW : (tbRow.implicitWidth + bar.btnPad * 2)
                implicitHeight: 30
                opacity: enabled ? ((isActive || isOpen || tbArea.containsMouse) ? 1.0 : 0.90) : 0.40

                readonly property color activeTone: bar.darkMode ? "#8FC0FF" : theme.accent
                readonly property color itemInk: isActive ? activeTone : theme.ink

                Rectangle {
                    anchors.fill: parent
                    radius: 999
                    color: (tb.isOpen || (tbArea.containsMouse && tb.interactiveClick && tb.enabled))
                        ? (bar.darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.06))
                        : "transparent"
                }

                RowLayout {
                    id: tbRow
                    anchors.centerIn: parent
                    spacing: bar.compact3 ? 3 : 5
                }

                MouseArea {
                    id: tbArea
                    anchors.fill: parent
                    enabled: tb.enabled && tb.interactiveClick
                    hoverEnabled: true
                    cursorShape: (tb.enabled && tb.interactiveClick) ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: tb.clicked()
                }

                AppToolTip {
                    objectName: tb.tipObjectName
                    darkMode: bar.darkMode
                    useWindowPopup: bar.useWindowPopup
                    visible: tbArea.containsMouse && tb.tipText.length > 0 && !bar.popupOpen
                    delay: 420
                    text: tb.tipText
                    y: parent.height + 6
                }
            }

            component TbSep: Rectangle {
                width: 1
                height: 16
                color: theme.ink
                opacity: 0.16
                Layout.alignment: Qt.AlignVCenter
                Layout.leftMargin: bar.compact3 ? 1 : 3
                Layout.rightMargin: bar.compact3 ? 1 : 3
            }

            // 1. Resolution ([res 2560×1440 ▾])
            TbPill {
                id: resBtn
                objectName: "toolbarResolution"
                isOpen: resolutionPopup.visible
                tipObjectName: "toolbarResolutionToolTip"
                tipText: (bar.remotePhysicalWidth > 0 && bar.remotePhysicalHeight > 0
                    && bar.remoteWidth > 0 && bar.remoteHeight > 0
                    && (bar.remoteWidth !== bar.remotePhysicalWidth || bar.remoteHeight !== bar.remotePhysicalHeight))
                    ? qsTr("当前编码分辨率 %1×%2 · 远端 %3×%4")
                        .arg(bar.remoteWidth).arg(bar.remoteHeight)
                        .arg(bar.remotePhysicalWidth).arg(bar.remotePhysicalHeight)
                    : qsTr("分辨率")
                onClicked: bar.openPopupBelow(resolutionPopup, resBtn)

                HomeIcon {
                    visible: !bar.compact2
                    width: 15; height: 15
                    glyph: "res"
                    ink: resBtn.itemInk
                }
                Text {
                    objectName: "toolbarResolutionText"
                    text: bar.resolvedResolutionText
                    color: resBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
                HomeIcon {
                    visible: !bar.compact3
                    width: 12; height: 12
                    glyph: "chevd"
                    ink: resBtn.itemInk
                    opacity: 0.55
                }
            }

            // 2. Latency ([● 8 ms])
            TbPill {
                id: latBtn
                objectName: "toolbarLatency"
                interactiveClick: false
                tipText: bar.remoteStats.length > 0
                    ? bar.remoteStats
                    : (bar.latencyMs >= 0
                        ? qsTr("画面延迟 %1 ms").arg(Math.round(bar.latencyMs))
                            + (bar.rttMs >= 0 ? qsTr(" · 网络 RTT %1 ms").arg(Math.round(bar.rttMs)) : "")
                        : qsTr("延迟"))

                Rectangle {
                    objectName: "toolbarLatencyDot"
                    width: 7
                    height: 7
                    radius: 3.5
                    color: theme.latencyColor(bar.latencyMs)
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    objectName: "toolbarLatencyText"
                    visible: !bar.compact3
                    text: bar.resolvedLatencyText
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
            }

            // 3. Multi-Display Single-Click Cycle ([屏 1/2] — hidden on single monitor, single click cycles next)
            TbPill {
                id: dispBtn
                objectName: "toolbarDisplayButton"
                visible: bar.hasMultiDisplays
                isOpen: false
                interactiveClick: bar.hasMultiDisplays
                tipText: qsTr("单击切换下一块显示器")
                onClicked: {
                    if (!bar.hasMultiDisplays)
                        return
                    const list = bar.displays && bar.displays.length > 0 ? bar.displays : null
                    if (list && list.length > 1) {
                        let curPos = 0
                        for (let i = 0; i < list.length; ++i) {
                            const dIdx = list[i].index !== undefined ? Number(list[i].index) : i
                            if (dIdx === bar.activeDisplayIndex) {
                                curPos = i
                                break
                            }
                        }
                        const nextItem = list[(curPos + 1) % list.length]
                        const nextIdx = nextItem.index !== undefined ? Number(nextItem.index) : ((curPos + 1) % list.length)
                        bar.displaySelected(nextIdx)
                    } else {
                        const total = Math.max(2, bar.displayCount)
                        bar.displaySelected((bar.activeDisplayIndex + 1) % total)
                    }
                }

                HomeIcon {
                    width: 15; height: 15
                    glyph: "monitor"
                    ink: dispBtn.itemInk
                }
                Text {
                    objectName: "toolbarDisplayText"
                    visible: !bar.compact1
                    text: {
                        const total = Math.max(bar.displayCount, bar.displays ? bar.displays.length : 1)
                        let curOrder = bar.activeDisplayIndex + 1
                        if (bar.displays && bar.displays.length > 0) {
                            for (let i = 0; i < bar.displays.length; ++i) {
                                const dIdx = bar.displays[i].index !== undefined ? Number(bar.displays[i].index) : i
                                if (dIdx === bar.activeDisplayIndex) {
                                    curOrder = i + 1
                                    break
                                }
                            }
                        }
                        return qsTr("屏 %1/%2").arg(curOrder).arg(total)
                    }
                    color: dispBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
                HomeIcon {
                    objectName: "toolbarDisplayChevron"
                    visible: false
                    width: 12; height: 12
                    glyph: "chevd"
                    ink: dispBtn.itemInk
                    opacity: 0.55
                }
            }

            // 4. Codec ([HEVC ▾])
            TbPill {
                id: codecBtn
                objectName: "toolbarCodecButton"
                isOpen: codecPopup.visible
                interactiveClick: bar.hasMultiCodecs
                tipText: qsTr("编码格式")
                onClicked: if (bar.hasMultiCodecs) bar.openPopupBelow(codecPopup, codecBtn)

                Text {
                    objectName: "toolbarCodecText"
                    text: bar.activeFormatLabel.length > 0 ? bar.activeFormatLabel : "HEVC"
                    color: codecBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                HomeIcon {
                    objectName: "toolbarCodecChevron"
                    visible: bar.hasMultiCodecs && !bar.compact3
                    width: 12; height: 12
                    glyph: "chevd"
                    ink: codecBtn.itemInk
                    opacity: 0.55
                }
            }

            // 5. Chroma 4:4:4 ([4:4:4])
            TbPill {
                id: chromaBtn
                objectName: "toolbarChroma444Button"
                visible: bar.currentCodecSupports444 && !bar.compact3
                isActive: bar.activeChroma444
                tipText: qsTr("4:4:4 色度")
                onClicked: bar.formatSelected(bar.activeCodec, !bar.activeChroma444)

                Text {
                    text: "4:4:4"
                    color: chromaBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
            }

            // 6. Bitrate ([gauge 20M])
            TbPill {
                id: bitrateBtn
                objectName: "toolbarBitrateButton"
                visible: !bar.compact3
                isOpen: bitratePopup.visible
                tipText: qsTr("码率")
                onClicked: bar.openPopupBelow(bitratePopup, bitrateBtn)

                HomeIcon {
                    width: 15; height: 15
                    glyph: "gauge"
                    ink: bitrateBtn.itemInk
                }
                Text {
                    objectName: "toolbarBitrateText"
                    visible: !bar.compact2
                    text: bar.resolvedBitrateLabel
                    color: bitrateBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
            }

            // 7. Route / Connection Mode ([route P2P 直连 / 中继 / IP 直连])
            TbPill {
                id: connBtn
                objectName: "toolbarConnectionButton"
                isOpen: connectionPopup.visible
                interactiveClick: bar.canSwitchConnection
                tipObjectName: "toolbarConnectionToolTip"
                tipText: bar.resolvedConnectionTip
                onClicked: if (bar.canSwitchConnection) bar.openPopupBelow(connectionPopup, connBtn)

                PfSpinner {
                    visible: bar.connectionSwitching
                    size: 13
                    strokeWidth: 1.8
                    spinColor: connBtn.itemInk
                }
                HomeIcon {
                    visible: !bar.connectionSwitching
                    width: 15; height: 15
                    glyph: "route"
                    ink: connBtn.itemInk
                }
                Text {
                    objectName: "toolbarConnectionText"
                    visible: !bar.compact1
                    text: bar.resolvedConnectionText
                    color: connBtn.itemInk
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                HomeIcon {
                    objectName: "toolbarConnectionChevron"
                    visible: bar.canSwitchConnection && !bar.compact2
                    width: 12; height: 12
                    glyph: "chevd"
                    ink: connBtn.itemInk
                    opacity: 0.55
                }
            }

            // 8. Conditional File Transfer Progress
            TbSep { visible: bar.transferActive && !bar.compact2 }

            TbPill {
                objectName: "toolbarTransferBadge"
                visible: bar.transferActive
                interactiveClick: false
                tipText: bar.transferStatusText

                HomeIcon {
                    width: 15; height: 15
                    glyph: "file"
                    ink: theme.ink
                }
                Text {
                    objectName: "toolbarTransferText"
                    visible: !bar.compact2
                    text: bar.transferStatusText.length > 0
                        ? bar.transferStatusText
                        : (Math.round(bar.transferProgressPermille / 10) + "%")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                }
            }

            TbSep {}

            // 9. AI Assistant ([spark])
            TbPill {
                objectName: "toolbarAgentButton"
                visible: bar.agentReady
                iconOnly: true
                isActive: bar.agentActive
                tipText: qsTr("AI 助手 (Ctrl+Alt+A)")
                onClicked: bar.agentRequested()

                HomeIcon {
                    width: 16; height: 16
                    glyph: "spark"
                    ink: parent.parent.itemInk
                }
            }

            // 10. Privacy Screen ([privacy])
            TbPill {
                id: privBtn
                objectName: "toolbarPrivacyButton"
                visible: bar.privacySupported && !bar.compact3
                iconOnly: true
                isActive: bar.privacyEnabled
                tipText: qsTr("隐私屏")
                onClicked: bar.privacyToggleRequested()

                HomeIcon {
                    objectName: "toolbarPrivacyIcon"
                    width: 16; height: 16
                    glyph: bar.privacyEnabled ? "eye-off" : "privacy"
                    ink: privBtn.itemInk
                }
            }

            // 11. Audio Mute ([vol / mute])
            TbPill {
                id: muteBtn
                objectName: "toolbarMuteButton"
                iconOnly: true
                isActive: bar.audioMuted
                tipText: qsTr("静音 (Ctrl+Alt+M)")
                onClicked: bar.audioMuteToggleRequested()

                HomeIcon {
                    objectName: "toolbarMuteIcon"
                    width: 16; height: 16
                    glyph: bar.audioMuted ? "volume-off" : "volume"
                    ink: muteBtn.itemInk
                }
            }

            // 12. System Keys Grab ([kbd])
            TbPill {
                id: sysKeysBtn
                objectName: "toolbarSysKeysButton"
                iconOnly: true
                isActive: bar.systemKeysGrabbed
                tipText: qsTr("拦截系统快捷键 (Ctrl+Alt+G)")
                onClicked: bar.systemKeysGrabToggleRequested()

                HomeIcon {
                    objectName: "toolbarSysKeysIcon"
                    width: 16; height: 16
                    glyph: "kbd"
                    ink: sysKeysBtn.itemInk
                }
            }

            // 13. Shortcuts & Switches Menu ([cmd])
            TbPill {
                id: keysBtn
                objectName: "toolbarShortcutsButton"
                iconOnly: true
                isOpen: shortcutsPopup.visible
                tipText: qsTr("快捷键")
                onClicked: bar.openPopupBelow(shortcutsPopup, keysBtn)

                HomeIcon {
                    width: 16; height: 16
                    glyph: "cmd"
                    ink: keysBtn.itemInk
                }
            }

            TbSep {}

            // 14. 1:1 Window Size ([one])
            TbPill {
                id: oneBtn
                objectName: "toolbarOneToOneButton"
                iconOnly: true
                enabled: bar.remoteWidth > 0 && bar.remoteHeight > 0
                tipText: "1:1"
                onClicked: bar.oneToOneRequested()

                HomeIcon {
                    width: 16; height: 16
                    glyph: "one"
                    ink: oneBtn.itemInk
                }
            }

            // 15. Fullscreen ([full])
            TbPill {
                id: fsBtn
                objectName: "toolbarFullscreenButton"
                iconOnly: true
                isActive: bar.fullscreen
                tipText: bar.fullscreen ? qsTr("退出全屏 (Ctrl+Alt+Enter)") : qsTr("全屏 (Ctrl+Alt+Enter)")
                onClicked: bar.fullscreenToggleRequested()

                HomeIcon {
                    objectName: "toolbarFullscreenIcon"
                    width: 16; height: 16
                    glyph: bar.fullscreen ? "fullscreen-exit" : "fullscreen"
                    ink: fsBtn.itemInk
                }

                Text {
                    objectName: "toolbarFullscreenText"
                    visible: false
                    text: bar.fullscreen ? qsTr("退出全屏") : qsTr("全屏")
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Popups (strictly overlay surface — NO blur over video)
    // ═════════════════════════════════════════════════════════════
    component OverlayPopup: Popup {
        id: pop
        property real popRadius: 20
        popupType: bar.useWindowPopup ? Popup.Window : Popup.Item
        padding: 8
        margins: 6
        modal: false
        dim: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: PfGlass {
            darkMode: bar.darkMode
            mode: "overlay"
            menuSurface: true
            glassRadius: pop.popRadius
            shadowStrength: 0.65
        }
    }

    component PopupHeader: Text {
        Layout.fillWidth: true
        Layout.leftMargin: 10
        Layout.rightMargin: 10
        Layout.topMargin: 6
        Layout.bottomMargin: 4
        color: theme.faint
        font.family: theme.uiFont
        font.pixelSize: 12
        font.weight: Font.DemiBold
        font.letterSpacing: 0.6
    }

    component PopupSep: Rectangle {
        Layout.fillWidth: true
        Layout.leftMargin: 8
        Layout.rightMargin: 8
        Layout.topMargin: 4
        Layout.bottomMargin: 4
        height: 1
        color: theme.hair
    }

    // 1. Resolution Popup (MENUS.res: 300px)
    OverlayPopup {
        id: resolutionPopup
        objectName: "toolbarResolutionPopup"
        width: 300

        contentItem: ColumnLayout {
            spacing: 2

            PopupHeader { text: qsTr("画面") }

            Repeater {
                model: [
                    {
                        id: "match_device",
                        label: (bar.localScreenWidth > 0 && bar.localScreenHeight > 0)
                            ? qsTr("匹配本设备 %1×%2").arg(bar.localScreenWidth).arg(bar.localScreenHeight)
                            : qsTr("匹配本设备")
                    },
                    { id: "native",    label: qsTr("原生") },
                    { id: "adaptive",  label: qsTr("自适应窗口") },
                    { id: "cap_2160p", label: qsTr("最高 4K") },
                    { id: "cap_1440p", label: qsTr("最高 2K") },
                    { id: "cap_1080p", label: qsTr("最高 1080p") },
                    { id: "cap_720p",  label: qsTr("最高 720p") }
                ]
                delegate: PfMenuItem {
                    required property var modelData
                    objectName: "toolbarResModeOption-" + modelData.id
                    darkMode: bar.darkMode
                    checkableSlot: true
                    checked: bar.resolutionMode === modelData.id
                    text: modelData.label
                    onTriggered: {
                        resolutionPopup.close()
                        bar.resolutionModeSelected(modelData.id)
                        if (modelData.id === "match_device" && bar.localScreenWidth > 0 && bar.localScreenHeight > 0)
                            bar.displayModeSelected(bar.localScreenWidth, bar.localScreenHeight, 0)
                    }
                }
            }

            PopupSep {
                visible: bar.displayModeModified
                    || (bar.localScreenWidth > 0 && bar.localScreenHeight > 0)
                    || (bar.displayModes && bar.displayModes.length > 0)
            }

            PopupHeader {
                visible: bar.displayModeModified
                    || (bar.localScreenWidth > 0 && bar.localScreenHeight > 0)
                    || (bar.displayModes && bar.displayModes.length > 0)
                text: qsTr("远端分辨率")
            }

            PfMenuItem {
                objectName: "toolbarRestoreDisplayModeOption"
                visible: bar.displayModeModified
                darkMode: bar.darkMode
                iconGlyph: "undo"
                active: true
                text: qsTr("恢复原分辨率")
                shortcutText: (bar.originalPhysicalWidth > 0 && bar.originalPhysicalHeight > 0)
                    ? (bar.originalPhysicalWidth + "×" + bar.originalPhysicalHeight)
                    : ""
                onTriggered: {
                    resolutionPopup.close()
                    bar.restoreDisplayModeRequested()
                }
            }

            PopupSep { visible: bar.displayModeModified }

            PfMenuItem {
                objectName: "toolbarMatchLocalModeOption"
                visible: bar.localScreenWidth > 0 && bar.localScreenHeight > 0
                darkMode: bar.darkMode
                checkableSlot: true
                checked: false
                text: qsTr("匹配本设备 %1×%2").arg(bar.localScreenWidth).arg(bar.localScreenHeight)
                onTriggered: {
                    resolutionPopup.close()
                    bar.displayModeSelected(bar.localScreenWidth, bar.localScreenHeight, 0)
                }
            }

            Repeater {
                model: bar.displayModes ? bar.displayModes : []
                delegate: PfMenuItem {
                    required property var modelData
                    readonly property int mw: Number(modelData.width || 0)
                    readonly property int mh: Number(modelData.height || 0)
                    readonly property int mhz: Number(modelData.refreshHz || 0)
                    objectName: "toolbarDisplayModeOption-" + mw + "x" + mh
                    darkMode: bar.darkMode
                    checkableSlot: true
                    checked: mw === bar.remotePhysicalWidth && mh === bar.remotePhysicalHeight
                    text: mw + "×" + mh
                    shortcutText: mhz > 0 ? (mhz + " Hz") : ""
                    onTriggered: {
                        resolutionPopup.close()
                        bar.displayModeSelected(mw, mh, mhz)
                    }
                }
            }
        }
    }

    // 2. Display Switcher Popup
    OverlayPopup {
        id: displayPopup
        objectName: "toolbarDisplayPopup"
        width: 240

        contentItem: ColumnLayout {
            spacing: 2
            PopupHeader { text: qsTr("显示器") }

            Repeater {
                model: bar.displays ? bar.displays : []
                delegate: PfMenuItem {
                    required property var modelData
                    readonly property int dIdx: modelData.index !== undefined ? Number(modelData.index) : 0
                    objectName: "toolbarDisplayOption-" + dIdx
                    darkMode: bar.darkMode
                    checkableSlot: true
                    checked: dIdx === bar.activeDisplayIndex
                    text: modelData.label ? String(modelData.label) : qsTr("显示器 %1").arg(dIdx + 1)
                    shortcutText: modelData.resolution
                        ? String(modelData.resolution)
                        : ((modelData.width && modelData.height) ? (modelData.width + "×" + modelData.height) : "")
                    onTriggered: {
                        displayPopup.close()
                        bar.displaySelected(dIdx)
                    }
                }
            }
        }
    }

    // 3. Codec Popup
    OverlayPopup {
        id: codecPopup
        objectName: "toolbarCodecPopup"
        width: 210

        contentItem: ColumnLayout {
            spacing: 2
            PopupHeader { text: qsTr("编码格式") }

            Repeater {
                model: bar.availableFormats ? bar.availableFormats : []
                delegate: PfMenuItem {
                    required property var modelData
                    readonly property int optCodec: Number(modelData.codec || 0)
                    readonly property bool sup444: Boolean(modelData.supports444)
                    readonly property bool sup420: modelData.supports420 !== false
                    objectName: "toolbarFormatOption-" + optCodec
                    darkMode: bar.darkMode
                    checkableSlot: true
                    checked: optCodec === bar.activeCodec
                    text: String(modelData.label || "HEVC")
                    onTriggered: {
                        codecPopup.close()
                        const next444 = bar.activeChroma444 ? sup444 : (!sup420 && sup444)
                        bar.formatSelected(optCodec, next444)
                    }
                }
            }
        }
    }

    // 4. Bitrate Popup (MENUS.bitrate: 340px)
    OverlayPopup {
        id: bitratePopup
        objectName: "toolbarBitratePopup"
        width: 340
        padding: 16
        closePolicy: brPresetSelector.dropdownOpen
            ? Popup.CloseOnEscape
            : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)
        onClosed: brPresetSelector.closeDropdown()

        contentItem: ColumnLayout {
            id: brPopCol
            spacing: 12

            readonly property bool isFixed: bar.bitrateMode === "fixed"
            readonly property int curMbps: Math.max(2, Math.min(100, Math.round((bar.bitrateKbps > 0 ? bar.bitrateKbps : 20000) / 1000)))
            readonly property real liveMbps: (bar.rxBitrateKbps > 0 ? bar.rxBitrateKbps : bar.targetBitrateKbps) / 1000.0

            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: qsTr("码率")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.Bold
                }
                Item { Layout.fillWidth: true }
                Text {
                    visible: brPopCol.liveMbps > 0
                    text: qsTr("实时 %1 Mbps").arg(brPopCol.liveMbps.toFixed(1))
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.features: ({ "tnum": 1 })
                }
            }

            PfSegmented {
                darkMode: bar.darkMode
                currentValue: brPopCol.isFixed ? "fixed" : "auto"
                options: [
                    { value: "auto",  label: qsTr("自适应"), objectName: "toolbarBitrateMode-auto" },
                    { value: "fixed", label: qsTr("固定"),   objectName: "toolbarBitrateMode-fixed" }
                ]
                onActivated: val => {
                    const fixed = (String(val) === "fixed")
                    bar.bitrateChanged(Math.round(toolbarBrSlider.value) * 1000, fixed)
                }
            }

            PfOptionGroup {
                id: brPresetSelector
                objectName: "toolbarBitratePresetSelector"
                Layout.fillWidth: true
                darkMode: bar.darkMode
                optionHeight: 30
                optionPadding: 10
                fontPixelSize: 12
                tabularNums: true
                currentValue: Math.round(toolbarBrSlider.value) * 1000
                options: [
                    { value: 4000,  label: "4 Mbps",  objectName: "toolbarBitratePreset-4000" },
                    { value: 8000,  label: "8 Mbps",  objectName: "toolbarBitratePreset-8000" },
                    { value: 15000, label: "15 Mbps", objectName: "toolbarBitratePreset-15000" },
                    { value: 20000, label: "20 Mbps", objectName: "toolbarBitratePreset-20000" },
                    { value: 35000, label: "35 Mbps", objectName: "toolbarBitratePreset-35000" },
                    { value: 50000, label: "50 Mbps", objectName: "toolbarBitratePreset-50000" }
                ]
                onActivated: val => {
                    const kbps = Number(val)
                    toolbarBrSlider.value = Math.round(kbps / 1000)
                    bar.bitrateChanged(kbps, brPopCol.isFixed)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: brPopCol.isFixed ? qsTr("固定码率") : qsTr("上限")
                        color: theme.muted
                        font.family: theme.uiFont
                        font.pixelSize: 12
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        objectName: "toolbarBitrateSliderValue"
                        text: Math.round(toolbarBrSlider.value) + " Mbps"
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        font.features: ({ "tnum": 1 })
                    }
                }

                PfSlider {
                    id: toolbarBrSlider
                    objectName: "toolbarBitrateSlider"
                    Layout.fillWidth: true
                    darkMode: bar.darkMode
                    from: 2
                    to: 100
                    stepSize: 1
                    value: brPopCol.curMbps
                    Binding {
                        target: toolbarBrSlider
                        property: "value"
                        value: brPopCol.curMbps
                        when: !toolbarBrSlider.pressed
                        restoreMode: Binding.RestoreBindingOrValue
                    }
                    onMoved: bar.bitrateChanged(Math.round(toolbarBrSlider.value) * 1000, brPopCol.isFixed)
                }
            }
        }
    }

    // 5. Connection Route Popup (MENUS.route: 230px)
    OverlayPopup {
        id: connectionPopup
        objectName: "toolbarConnectionPopup"
        width: 230
        popRadius: 18

        contentItem: ColumnLayout {
            spacing: 2
            PopupHeader { text: qsTr("连接方式") }

            Item {
                id: forceRelayItem
                objectName: "toolbarForceRelayOption"
                visible: bar.connectionMode === 1 && bar.canForceRelay
                Layout.fillWidth: true
                Layout.preferredWidth: 214
                Layout.preferredHeight: 36
                implicitWidth: 214
                implicitHeight: 36
                width: 214
                height: 36

                Rectangle {
                    anchors.fill: parent
                    radius: theme.rSm
                    color: frHover.hovered ? theme.g1 : "transparent"
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 10
                    HomeIcon { width: 16; height: 16; glyph: "route"; ink: theme.ink }
                    Text {
                        objectName: "toolbarForceRelayOptionText"
                        text: qsTr("强制中继")
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        Layout.fillWidth: true
                    }
                }

                HoverHandler { id: frHover; cursorShape: Qt.PointingHandCursor }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        connectionPopup.close()
                        bar.forceRelayRequested()
                    }
                }
            }

            Item {
                id: restoreDirectItem
                objectName: "toolbarRestoreDirectOption"
                visible: bar.connectionMode === 2 && bar.canRestoreDirect
                Layout.fillWidth: true
                Layout.preferredWidth: 214
                Layout.preferredHeight: 36
                implicitWidth: 214
                implicitHeight: 36
                width: 214
                height: 36

                Rectangle {
                    anchors.fill: parent
                    radius: theme.rSm
                    color: rdHover.hovered ? theme.g1 : "transparent"
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 10
                    HomeIcon { width: 16; height: 16; glyph: "route"; ink: theme.ink }
                    Text {
                        objectName: "toolbarRestoreDirectOptionText"
                        text: qsTr("切回直连")
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        Layout.fillWidth: true
                    }
                }

                HoverHandler { id: rdHover; cursorShape: Qt.PointingHandCursor }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        connectionPopup.close()
                        bar.restoreDirectRequested()
                    }
                }
            }

            PfMenuItem {
                darkMode: bar.darkMode
                checkableSlot: true
                checked: true
                enabled: false
                text: bar.connectionMode === 2 ? qsTr("中继") : qsTr("P2P 直连")
            }
        }
    }

    // 6. Shortcuts & Switches Popup (MENUS.keys: 380px)
    OverlayPopup {
        id: shortcutsPopup
        objectName: "toolbarShortcutsPopup"
        width: 380
        padding: 10

        contentItem: ColumnLayout {
            spacing: 2

            PopupHeader { text: qsTr("开关") }

            // Switch rows inside keys popup
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 6
                spacing: 10
                PfSwitch {
                    objectName: "popupToggleSysKeys"
                    darkMode: bar.darkMode
                    checked: bar.systemKeysGrabbed
                    onClicked: bar.systemKeysGrabToggleRequested()
                }
                Text {
                    text: qsTr("拦截系统快捷键")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                    Layout.fillWidth: true
                }
                Text {
                    text: "Ctrl + Alt + G"
                    color: theme.faint
                    font.family: theme.uiFont
                    font.pixelSize: 12
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 6
                spacing: 10
                PfSwitch {
                    objectName: "popupToggleMute"
                    darkMode: bar.darkMode
                    checked: bar.audioMuted
                    onClicked: bar.audioMuteToggleRequested()
                }
                Text {
                    text: qsTr("静音")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                    Layout.fillWidth: true
                }
                Text {
                    text: "Ctrl + Alt + M"
                    color: theme.faint
                    font.family: theme.uiFont
                    font.pixelSize: 12
                }
            }

            RowLayout {
                visible: bar.privacySupported
                Layout.fillWidth: true
                Layout.margins: 6
                spacing: 10
                PfSwitch {
                    objectName: "popupTogglePrivacy"
                    darkMode: bar.darkMode
                    checked: bar.privacyEnabled
                    onClicked: bar.privacyToggleRequested()
                }
                Text {
                    text: qsTr("隐私屏")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                    Layout.fillWidth: true
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 6
                spacing: 10
                PfSwitch {
                    objectName: "popupToggleRelMouse"
                    darkMode: bar.darkMode
                    checked: bar.mouseLocked
                    onClicked: {
                        shortcutsPopup.close()
                        bar.relativeMouseToggleRequested()
                    }
                }
                Text {
                    text: qsTr("释放鼠标锁定")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                    Layout.fillWidth: true
                }
                Text {
                    text: "Ctrl + Alt + R"
                    color: theme.faint
                    font.family: theme.uiFont
                    font.pixelSize: 12
                }
            }

            PopupSep {}

            PopupHeader { text: qsTr("快捷键") }

            Repeater {
                model: [
                    { label: qsTr("全屏"),         keys: "Ctrl + Alt + Enter" },
                    { label: qsTr("下一块显示器"), keys: "Ctrl + Alt + N" },
                    { label: qsTr("AI 助手"),      keys: "Ctrl + Alt + A" },
                    { label: qsTr("实时语音"),     keys: "Ctrl + Space" }
                ]
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.margins: 6
                    spacing: 10
                    Text {
                        text: modelData.label
                        color: theme.muted
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        Layout.fillWidth: true
                    }
                    PfKbd {
                        darkMode: bar.darkMode
                        keysText: modelData.keys
                    }
                }
            }
        }
    }
}
