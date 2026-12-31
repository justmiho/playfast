pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: bar

    required property bool darkMode
    required property color accent
    property int barHeight: 34
    property bool floatingOverlay: false
    property bool useWindowPopup: Qt.platform.pluginName !== "offscreen"

    property int remoteWidth: 0
    property int remoteHeight: 0
    property int remotePhysicalWidth: 0
    property int remotePhysicalHeight: 0
    property string resolutionText: "--"
    property double latencyMs: -1
    property double rttMs: -1
    property string latencyText: "--"
    property string remoteStats: ""

    property var displays: []
    property int activeDisplayIndex: -1
    property int displayCount: 0
    property string activeDisplayLabel: "--"

    property int activeCodec: 0
    property bool activeChroma444: false
    property bool currentCodecSupports444: false
    property bool currentCodecSupports420: true
    property string activeFormatLabel: "--"
    property var availableFormats: []

    // 当前连接方式：0 = 未知/连接中，1 = 直连（P2P/IP），2 = UDP Relay
    property int connectionMode: 0
    property bool connectionDirectIp: false
    property bool canForceRelay: false
    property bool canRestoreDirect: false
    property bool connectionSwitching: false
    property int connectionSwitchTarget: 0

    property bool fullscreen: false
    property bool agentReady: false
    property bool audioActive: true
    property bool audioMuted: false
    property bool systemKeysGrabbed: true
    property bool mouseLocked: false
    readonly property bool compactAgent: agentReady && width < 1060

    signal agentRequested()
    signal displaySelected(int displayIndex)
    signal formatSelected(int codec, bool chroma444)
    signal forceRelayRequested()
    signal restoreDirectRequested()
    signal audioMuteToggleRequested()
    signal systemKeysGrabToggleRequested()
    signal relativeMouseToggleRequested()
    signal oneToOneRequested()
    signal fullscreenToggleRequested()

    readonly property bool hasMultipleDisplays: displayCount > 1 && displays !== null && displays !== undefined && displays.length > 1
    readonly property bool hasMultipleFormats: availableFormats !== null && availableFormats !== undefined && availableFormats.length > 1
    readonly property bool showForceRelayOption: !connectionSwitching && connectionMode === 1 && !connectionDirectIp && canForceRelay
    readonly property bool showRestoreDirectOption: !connectionSwitching && connectionMode === 2 && !connectionDirectIp && canRestoreDirect
    readonly property bool hasConnectionDropdown: showForceRelayOption || showRestoreDirectOption
    readonly property string connectionModeLabel: {
        if (connectionSwitching)
            return qsTr("切换中…")
        if (connectionMode === 2)
            return "UDP Relay"
        if (connectionMode === 1)
            return connectionDirectIp ? qsTr("IP直连") : qsTr("P2P直连")
        return "--"
    }
    readonly property bool canOneToOne: (remotePhysicalWidth > 0 && remotePhysicalHeight > 0) || (remoteWidth > 0 && remoteHeight > 0)
    readonly property bool popupOpen: displayPopup.visible || codecPopup.visible || connectionPopup.visible || shortcutsPopup.visible
    readonly property bool hovered: barHover.hovered || displayButton.hovered || codecButton.hovered
        || chroma444Button.hovered || connectionButton.hovered || oneToOneButton.hovered || fullscreenButton.hovered
        || agentButton.hovered || muteButton.hovered || sysKeysButton.hovered || shortcutsButton.hovered

    readonly property color surfaceBg: {
        if (floatingOverlay)
            return darkMode ? Qt.rgba(0.08, 0.08, 0.10, 0.96) : Qt.rgba(0.97, 0.97, 0.98, 0.96)
        return darkMode ? "#111114" : "#f7f8fa"
    }
    readonly property color hairlineColor: darkMode ? "#26262c" : "#dfe3ea"
    readonly property color dividerColor: darkMode ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0, 0, 0, 0.12)
    readonly property color primaryInk: darkMode ? "#eef0f4" : "#1c2028"
    readonly property color mutedInk: darkMode ? "#9b9eaa" : "#5e6673"
    readonly property color hoverBg: darkMode ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.06)
    readonly property color pressBg: darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.11)
    readonly property color pillBorder: darkMode ? "#303038" : "#d4d9e2"
    readonly property color popupBg: darkMode ? "#1b1b20" : "#ffffff"
    readonly property color popupBorder: darkMode ? "#32323b" : "#d5dae3"
    readonly property color latencyDotColor: {
        if (latencyMs < 0)
            return mutedInk
        if (latencyMs < 30)
            return darkMode ? "#67da96" : "#167642"
        if (latencyMs < 80)
            return darkMode ? "#f5c542" : "#b47800"
        return darkMode ? "#ff7b72" : "#c6372c"
    }

    function closePopups() {
        displayPopup.close()
        codecPopup.close()
        connectionPopup.close()
        shortcutsPopup.close()
    }

    onHasConnectionDropdownChanged: {
        if (!hasConnectionDropdown)
            connectionPopup.close()
    }

    implicitHeight: barHeight
    height: barHeight
    color: surfaceBg

    AppToolTipStyle {
        darkMode: bar.darkMode
        useWindowPopup: bar.useWindowPopup
    }

    HoverHandler { id: barHover }

    // 顶部细分隔线（停靠模式下区分标题栏与工具栏）
    Rectangle {
        visible: !bar.floatingOverlay
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: bar.hairlineColor
    }

    // 底部细分隔线
    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: bar.hairlineColor
    }

    component ToolbarDivider: Rectangle {
        Layout.alignment: Qt.AlignVCenter
        Layout.leftMargin: 2
        Layout.rightMargin: 2
        implicitWidth: 1
        implicitHeight: 14
        color: bar.dividerColor
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: bar.compactAgent ? 6 : 12
        anchors.rightMargin: bar.compactAgent ? 6 : 10
        spacing: bar.compactAgent ? 3 : 6

        // 1. 当前远程分辨率
        Item {
            id: resolutionMetric
            objectName: "toolbarResolution"
            visible: !bar.agentReady || bar.width >= 1060
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: resolutionRow.implicitWidth + 10
            implicitHeight: 24

            RowLayout {
                id: resolutionRow
                anchors.centerIn: parent
                spacing: 5

                HomeIcon {
                    Layout.alignment: Qt.AlignVCenter
                    width: 13
                    height: 13
                    glyph: "resolution"
                    ink: bar.mutedInk
                }

                Text {
                    id: resolutionValue
                    objectName: "toolbarResolutionText"
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.resolutionText.length ? bar.resolutionText : "--"
                    color: bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }
            }

            HoverHandler { id: resolutionHover }
            AppToolTip {
                objectName: "toolbarResolutionToolTip"
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: resolutionHover.hovered
                delay: 400
                text: (bar.remotePhysicalWidth > 0 && bar.remotePhysicalHeight > 0
                       && bar.remoteWidth > 0 && bar.remoteHeight > 0
                       && (bar.remoteWidth !== bar.remotePhysicalWidth || bar.remoteHeight !== bar.remotePhysicalHeight))
                    ? qsTr("当前编码分辨率 %1×%2（被控端物理分辨率 %3×%4）")
                        .arg(bar.remoteWidth).arg(bar.remoteHeight)
                        .arg(bar.remotePhysicalWidth).arg(bar.remotePhysicalHeight)
                    : qsTr("当前远程分辨率")
                y: parent.height + 6
            }
        }

        ToolbarDivider { visible: resolutionMetric.visible }

        // 2. 延迟
        Item {
            id: latencyMetric
            objectName: "toolbarLatency"
            visible: !bar.agentReady || bar.width >= 645
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: latencyRow.implicitWidth + 10
            implicitHeight: 24

            RowLayout {
                id: latencyRow
                anchors.centerIn: parent
                spacing: 6

                Rectangle {
                    objectName: "toolbarLatencyDot"
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 7
                    implicitHeight: 7
                    radius: 3.5
                    color: bar.latencyDotColor
                }

                Text {
                    id: latencyValue
                    objectName: "toolbarLatencyText"
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.latencyText.length ? bar.latencyText : "--"
                    color: bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }
            }

            HoverHandler { id: latencyHover }
            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: latencyHover.hovered
                delay: 400
                y: parent.height + 6
                text: {
                    if (bar.remoteStats.length)
                        return bar.remoteStats
                    if (bar.latencyMs >= 0 && bar.rttMs >= 0)
                        return qsTr("画面延迟 %1 ms · 网络 RTT %2 ms").arg(bar.latencyMs.toFixed(1)).arg(bar.rttMs.toFixed(1))
                    if (bar.latencyMs >= 0)
                        return qsTr("当前延迟 %1 ms").arg(bar.latencyMs.toFixed(1))
                    return qsTr("当前延迟")
                }
            }
        }

        ToolbarDivider { visible: latencyMetric.visible }

        // 3. 当前远程屏幕序列号（多显示器时可下拉切换）
        AbstractButton {
            id: displayButton
            objectName: "toolbarDisplayButton"
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: Math.max(32, displayRow.implicitWidth + leftPadding + rightPadding)
            implicitHeight: 24
            leftPadding: 7
            rightPadding: 7
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            enabled: true
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 6
                color: {
                    if (!bar.hasMultipleDisplays)
                        return "transparent"
                    if (displayButton.down || displayPopup.visible)
                        return bar.pressBg
                    return displayButton.hovered ? bar.hoverBg : "transparent"
                }
                border.width: displayPopup.visible ? 1 : 0
                border.color: bar.pillBorder
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: RowLayout {
                id: displayRow
                spacing: 5

                HomeIcon {
                    Layout.alignment: Qt.AlignVCenter
                    width: 13
                    height: 13
                    glyph: "device"
                    ink: bar.hasMultipleDisplays ? bar.primaryInk : bar.mutedInk
                }

                Text {
                    id: displayLabel
                    objectName: "toolbarDisplayText"
                    visible: !bar.agentReady || bar.width >= 720
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.activeDisplayLabel.length ? bar.activeDisplayLabel : "--"
                    color: bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }

                HomeIcon {
                    id: displayChevron
                    objectName: "toolbarDisplayChevron"
                    visible: bar.hasMultipleDisplays
                    Layout.alignment: Qt.AlignVCenter
                    width: 11
                    height: 11
                    glyph: "chevron-down"
                    ink: bar.mutedInk
                }
            }

            HoverHandler {
                cursorShape: bar.hasMultipleDisplays ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: displayButton.hovered && !displayPopup.visible
                delay: 450
                text: bar.hasMultipleDisplays ? qsTr("切换远程显示器") : qsTr("当前远程显示器")
                y: parent.height + 6
            }

            onClicked: {
                if (!bar.hasMultipleDisplays)
                    return
                codecPopup.close()
                connectionPopup.close()
                if (displayPopup.visible)
                    displayPopup.close()
                else
                    displayPopup.open()
            }

            Popup {
                id: displayPopup
                objectName: "toolbarDisplayPopup"
                parent: displayButton
                popupType: bar.useWindowPopup ? Popup.Window : Popup.Item
                x: 0
                y: displayButton.height + 4
                width: Math.max(196, displayListCol.implicitWidth + leftPadding + rightPadding)
                padding: 5
                margins: 4
                modal: false
                focus: true
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                background: Rectangle {
                    radius: 8
                    color: bar.popupBg
                    border.width: 1
                    border.color: bar.popupBorder
                }

                contentItem: ColumnLayout {
                    id: displayListCol
                    spacing: 2

                    Text {
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.topMargin: 2
                        Layout.bottomMargin: 3
                        text: qsTr("远程显示器")
                        color: bar.mutedInk
                        font.pixelSize: 11
                    }

                    Repeater {
                        model: bar.displays
                        delegate: AbstractButton {
                            id: displayOption
                            required property var modelData
                            readonly property bool selected: Number(modelData.index) === bar.activeDisplayIndex

                            objectName: "toolbarDisplayOption-" + modelData.index
                            Layout.fillWidth: true
                            implicitWidth: optionRow.implicitWidth + leftPadding + rightPadding
                            implicitHeight: 30
                            leftPadding: 8
                            rightPadding: 8
                            topPadding: 0
                            bottomPadding: 0
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus

                            background: Rectangle {
                                radius: 6
                                color: displayOption.down
                                    ? bar.pressBg
                                    : (displayOption.hovered ? bar.hoverBg : "transparent")
                            }

                            contentItem: RowLayout {
                                id: optionRow
                                spacing: 7

                                Item {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: 13
                                    implicitHeight: 13

                                    HomeIcon {
                                        visible: displayOption.selected
                                        anchors.centerIn: parent
                                        width: 13
                                        height: 13
                                        glyph: "check"
                                        ink: bar.accent
                                    }
                                }

                                Text {
                                    Layout.alignment: Qt.AlignVCenter
                                    text: displayOption.modelData.label || qsTr("显示器 %1").arg(Number(displayOption.modelData.index) + 1)
                                    color: displayOption.selected ? bar.primaryInk : bar.primaryInk
                                    font.pixelSize: 12
                                    font.weight: displayOption.selected ? Font.DemiBold : Font.Normal
                                }

                                Rectangle {
                                    visible: Boolean(displayOption.modelData.primary)
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: primaryTag.implicitWidth + 8
                                    implicitHeight: 16
                                    radius: 4
                                    color: Qt.alpha(bar.accent, bar.darkMode ? 0.22 : 0.14)

                                    Text {
                                        id: primaryTag
                                        anchors.centerIn: parent
                                        text: qsTr("主屏")
                                        color: bar.accent
                                        font.pixelSize: 10
                                        font.weight: Font.Medium
                                    }
                                }

                                Item { Layout.fillWidth: true }

                                Text {
                                    visible: Boolean(displayOption.modelData.resolution && displayOption.modelData.resolution.length)
                                    Layout.alignment: Qt.AlignVCenter
                                    text: displayOption.modelData.resolution || ""
                                    color: bar.mutedInk
                                    font.pixelSize: 11
                                }
                            }

                            HoverHandler {
                                cursorShape: Qt.PointingHandCursor
                            }

                            onClicked: {
                                const idx = Number(displayOption.modelData.index)
                                displayPopup.close()
                                if (idx !== bar.activeDisplayIndex)
                                    bar.displaySelected(idx)
                            }
                        }
                    }
                }
            }
        }

        ToolbarDivider {}

        // 4. 当前的画面编码格式（可下拉切换两端共同支持的硬编/硬解格式）
        AbstractButton {
            id: codecButton
            objectName: "toolbarCodecButton"
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: Math.max(32, codecRow.implicitWidth + leftPadding + rightPadding)
            implicitHeight: 24
            leftPadding: 7
            rightPadding: 7
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            enabled: true
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 6
                color: {
                    if (!bar.hasMultipleFormats)
                        return "transparent"
                    if (codecButton.down || codecPopup.visible)
                        return bar.pressBg
                    return codecButton.hovered ? bar.hoverBg : "transparent"
                }
                border.width: codecPopup.visible ? 1 : 0
                border.color: bar.pillBorder
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: RowLayout {
                id: codecRow
                spacing: 5

                HomeIcon {
                    Layout.alignment: Qt.AlignVCenter
                    width: 13
                    height: 13
                    glyph: "codec"
                    ink: bar.hasMultipleFormats ? bar.primaryInk : bar.mutedInk
                }

                Text {
                    id: codecLabel
                    objectName: "toolbarCodecText"
                    visible: !bar.agentReady || bar.width >= 510
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.activeFormatLabel.length ? bar.activeFormatLabel : "--"
                    color: bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }

                HomeIcon {
                    id: codecChevron
                    objectName: "toolbarCodecChevron"
                    visible: bar.hasMultipleFormats
                    Layout.alignment: Qt.AlignVCenter
                    width: 11
                    height: 11
                    glyph: "chevron-down"
                    ink: bar.mutedInk
                }
            }

            HoverHandler {
                cursorShape: bar.hasMultipleFormats ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: codecButton.hovered && !codecPopup.visible
                delay: 450
                y: parent.height + 6
                text: bar.hasMultipleFormats
                    ? qsTr("切换两端共同支持的硬件编解码格式")
                    : qsTr("当前画面硬件编码格式")
            }

            onClicked: {
                if (!bar.hasMultipleFormats)
                    return
                displayPopup.close()
                connectionPopup.close()
                if (codecPopup.visible)
                    codecPopup.close()
                else
                    codecPopup.open()
            }

            Popup {
                id: codecPopup
                objectName: "toolbarCodecPopup"
                parent: codecButton
                popupType: bar.useWindowPopup ? Popup.Window : Popup.Item
                x: 0
                y: codecButton.height + 4
                width: Math.max(186, codecListCol.implicitWidth + leftPadding + rightPadding)
                padding: 5
                margins: 4
                modal: false
                focus: true
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                background: Rectangle {
                    radius: 8
                    color: bar.popupBg
                    border.width: 1
                    border.color: bar.popupBorder
                }

                contentItem: ColumnLayout {
                    id: codecListCol
                    spacing: 2

                    Text {
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.topMargin: 2
                        Layout.bottomMargin: 3
                        text: qsTr("硬件编码格式")
                        color: bar.mutedInk
                        font.pixelSize: 11
                    }

                    Repeater {
                        model: bar.availableFormats
                        delegate: AbstractButton {
                            id: formatOption
                            required property var modelData
                            readonly property int optCodec: Number(modelData.codec)
                            readonly property bool optSupports420: modelData.supports420 !== undefined ? Boolean(modelData.supports420) : true
                            readonly property bool optSupports444: Boolean(modelData.supports444)
                            readonly property bool selected: optCodec === bar.activeCodec

                            objectName: "toolbarFormatOption-" + optCodec
                            Layout.fillWidth: true
                            implicitWidth: fmtRow.implicitWidth + leftPadding + rightPadding
                            implicitHeight: 30
                            leftPadding: 8
                            rightPadding: 8
                            topPadding: 0
                            bottomPadding: 0
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus

                            background: Rectangle {
                                radius: 6
                                color: formatOption.down
                                    ? bar.pressBg
                                    : (formatOption.hovered ? bar.hoverBg : "transparent")
                            }

                            contentItem: RowLayout {
                                id: fmtRow
                                spacing: 7

                                Item {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: 13
                                    implicitHeight: 13

                                    HomeIcon {
                                        visible: formatOption.selected
                                        anchors.centerIn: parent
                                        width: 13
                                        height: 13
                                        glyph: "check"
                                        ink: bar.accent
                                    }
                                }

                                Text {
                                    Layout.alignment: Qt.AlignVCenter
                                    text: formatOption.modelData.label || ""
                                    color: bar.primaryInk
                                    font.pixelSize: 12
                                    font.weight: formatOption.selected ? Font.DemiBold : Font.Normal
                                }

                                Item { Layout.fillWidth: true }
                            }

                            HoverHandler {
                                cursorShape: Qt.PointingHandCursor
                            }

                            onClicked: {
                                const c = formatOption.optCodec
                                const next444 = bar.activeChroma444
                                    ? formatOption.optSupports444
                                    : (!formatOption.optSupports420 && formatOption.optSupports444)
                                codecPopup.close()
                                if (c !== bar.activeCodec || next444 !== bar.activeChroma444)
                                    bar.formatSelected(c, next444)
                            }
                        }
                    }
                }
            }
        }

        // 4b. 独立的 4:4:4 开关按钮（仅当前编码双端均支持硬件 4:4:4 时显示在编码切换右侧）
        AbstractButton {
            id: chroma444Button
            objectName: "toolbarChroma444Button"
            visible: bar.currentCodecSupports444
            readonly property bool canToggle: bar.activeChroma444
                ? bar.currentCodecSupports420
                : bar.currentCodecSupports444
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: chroma444Label.implicitWidth + leftPadding + rightPadding
            implicitHeight: 24
            leftPadding: 8
            rightPadding: 8
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            enabled: canToggle
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 6
                color: {
                    if (bar.activeChroma444) {
                        if (chroma444Button.down)
                            return Qt.alpha(bar.accent, bar.darkMode ? 0.34 : 0.24)
                        if (chroma444Button.hovered)
                            return Qt.alpha(bar.accent, bar.darkMode ? 0.28 : 0.19)
                        return Qt.alpha(bar.accent, bar.darkMode ? 0.20 : 0.13)
                    }
                    return chroma444Button.down
                        ? bar.pressBg
                        : (chroma444Button.hovered ? bar.hoverBg : "transparent")
                }
                border.width: 1
                border.color: bar.activeChroma444
                    ? bar.accent
                    : (chroma444Button.hovered ? bar.pillBorder : Qt.alpha(bar.pillBorder, 0.7))
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: Text {
                id: chroma444Label
                text: "4:4:4"
                color: bar.activeChroma444 ? bar.accent : bar.primaryInk
                font.pixelSize: 11
                font.weight: bar.activeChroma444 ? Font.DemiBold : Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }

            HoverHandler {
                cursorShape: chroma444Button.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: chroma444Button.hovered
                delay: 400
                y: parent.height + 6
                text: bar.activeChroma444
                    ? (chroma444Button.canToggle
                        ? qsTr("已开启 4:4:4 无损色度（点击切换回 4:2:0）")
                        : qsTr("当前为 4:4:4 无损色度"))
                    : qsTr("开启 4:4:4 无损色度（文字更锐利）")
            }

            onClicked: {
                if (!canToggle)
                    return
                bar.closePopups()
                bar.formatSelected(bar.activeCodec, !bar.activeChroma444)
            }
        }

        ToolbarDivider {}

        // 5. 当前连接方式（P2P直连 / UDP Relay；P2P直连可下拉强制中继，从P2P切到中继后可下拉切回直连）
        AbstractButton {
            id: connectionButton
            objectName: "toolbarConnectionButton"
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: Math.max(32, connectionRow.implicitWidth + leftPadding + rightPadding)
            implicitHeight: 24
            leftPadding: 7
            rightPadding: 7
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            enabled: true
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 6
                color: {
                    if (!bar.hasConnectionDropdown)
                        return "transparent"
                    if (connectionButton.down || connectionPopup.visible)
                        return bar.pressBg
                    return connectionButton.hovered ? bar.hoverBg : "transparent"
                }
                border.width: connectionPopup.visible ? 1 : 0
                border.color: bar.pillBorder
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: RowLayout {
                id: connectionRow
                spacing: 5

                HomeIcon {
                    Layout.alignment: Qt.AlignVCenter
                    width: 13
                    height: 13
                    glyph: "network"
                    ink: bar.hasConnectionDropdown ? bar.primaryInk : bar.mutedInk
                }

                Text {
                    id: connectionLabel
                    objectName: "toolbarConnectionText"
                    visible: !bar.agentReady || bar.width >= 585
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.connectionModeLabel
                    color: bar.connectionSwitching ? bar.mutedInk : bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }

                HomeIcon {
                    id: connectionChevron
                    objectName: "toolbarConnectionChevron"
                    visible: bar.hasConnectionDropdown
                    Layout.alignment: Qt.AlignVCenter
                    width: 11
                    height: 11
                    glyph: "chevron-down"
                    ink: bar.mutedInk
                }
            }

            HoverHandler {
                cursorShape: bar.hasConnectionDropdown ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            AppToolTip {
                objectName: "toolbarConnectionToolTip"
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: connectionButton.hovered && !connectionPopup.visible
                delay: 450
                y: parent.height + 6
                text: {
                    if (bar.connectionSwitching) {
                        if (bar.connectionSwitchTarget === 1)
                            return qsTr("正在切回 P2P 直连…")
                        if (bar.connectionSwitchTarget === 2)
                            return qsTr("正在切换为 UDP Relay 中继连接…")
                        return qsTr("正在切换连接方式…")
                    }
                    if (bar.connectionMode === 2) {
                        return bar.showRestoreDirectOption
                            ? qsTr("当前连接方式：UDP Relay 中继（点击可切回直连）")
                            : qsTr("当前连接方式：UDP Relay 中继")
                    }
                    if (bar.connectionMode === 1) {
                        if (bar.connectionDirectIp)
                            return qsTr("当前连接方式：IP 直连")
                        return bar.showForceRelayOption
                            ? qsTr("当前连接方式：P2P 直连（点击可切换为强制中继）")
                            : qsTr("当前连接方式：P2P 直连")
                    }
                    return qsTr("当前连接方式")
                }
            }

            onClicked: {
                if (!bar.hasConnectionDropdown)
                    return
                displayPopup.close()
                codecPopup.close()
                if (connectionPopup.visible)
                    connectionPopup.close()
                else
                    connectionPopup.open()
            }

            Popup {
                id: connectionPopup
                objectName: "toolbarConnectionPopup"
                parent: connectionButton
                popupType: bar.useWindowPopup ? Popup.Window : Popup.Item
                x: 0
                y: connectionButton.height + 4
                width: Math.max(146, connectionMenuCol.implicitWidth + leftPadding + rightPadding)
                padding: 5
                margins: 4
                modal: false
                focus: true
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                background: Rectangle {
                    radius: 8
                    color: bar.popupBg
                    border.width: 1
                    border.color: bar.popupBorder
                }

                contentItem: ColumnLayout {
                    id: connectionMenuCol
                    spacing: 2

                    Text {
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.topMargin: 2
                        Layout.bottomMargin: 3
                        text: qsTr("连接方式")
                        color: bar.mutedInk
                        font.pixelSize: 11
                    }

                    AbstractButton {
                        id: forceRelayOption
                        objectName: "toolbarForceRelayOption"
                        visible: bar.showForceRelayOption
                        Layout.fillWidth: true
                        implicitWidth: forceRelayRow.implicitWidth + leftPadding + rightPadding
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 8
                        topPadding: 0
                        bottomPadding: 0
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus

                        background: Rectangle {
                            radius: 6
                            color: forceRelayOption.down
                                ? bar.pressBg
                                : (forceRelayOption.hovered ? bar.hoverBg : "transparent")
                        }

                        contentItem: RowLayout {
                            id: forceRelayRow
                            spacing: 7

                            HomeIcon {
                                Layout.alignment: Qt.AlignVCenter
                                width: 13
                                height: 13
                                glyph: "network"
                                ink: bar.mutedInk
                            }

                            Text {
                                objectName: "toolbarForceRelayOptionText"
                                Layout.alignment: Qt.AlignVCenter
                                text: qsTr("强制中继")
                                color: bar.primaryInk
                                font.pixelSize: 12
                                font.weight: Font.Normal
                            }

                            Item { Layout.fillWidth: true }
                        }

                        HoverHandler {
                            cursorShape: Qt.PointingHandCursor
                        }

                        onClicked: {
                            connectionPopup.close()
                            bar.forceRelayRequested()
                        }
                    }

                    AbstractButton {
                        id: restoreDirectOption
                        objectName: "toolbarRestoreDirectOption"
                        visible: bar.showRestoreDirectOption
                        Layout.fillWidth: true
                        implicitWidth: restoreDirectRow.implicitWidth + leftPadding + rightPadding
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 8
                        topPadding: 0
                        bottomPadding: 0
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus

                        background: Rectangle {
                            radius: 6
                            color: restoreDirectOption.down
                                ? bar.pressBg
                                : (restoreDirectOption.hovered ? bar.hoverBg : "transparent")
                        }

                        contentItem: RowLayout {
                            id: restoreDirectRow
                            spacing: 7

                            HomeIcon {
                                Layout.alignment: Qt.AlignVCenter
                                width: 13
                                height: 13
                                glyph: "network"
                                ink: bar.mutedInk
                            }

                            Text {
                                objectName: "toolbarRestoreDirectOptionText"
                                Layout.alignment: Qt.AlignVCenter
                                text: qsTr("切回直连")
                                color: bar.primaryInk
                                font.pixelSize: 12
                                font.weight: Font.Normal
                            }

                            Item { Layout.fillWidth: true }
                        }

                        HoverHandler {
                            cursorShape: Qt.PointingHandCursor
                        }

                        onClicked: {
                            connectionPopup.close()
                            bar.restoreDirectRequested()
                        }
                    }
                }
            }
        }

        Item { Layout.fillWidth: true }

        AbstractButton {
            id: agentButton
            objectName: "toolbarAgentButton"
            visible: bar.agentReady
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: bar.width < 800 ? 32 : 72
            implicitHeight: 24
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: qsTr("询问当前屏幕")
            background: Rectangle {
                radius: 7
                color: Qt.alpha(bar.accent, agentButton.down ? 0.26 : agentButton.hovered ? 0.19 : 0.10)
                border.color: Qt.alpha(bar.accent, 0.28)
            }
            contentItem: Item {
                Row {
                    anchors.centerIn: parent
                    spacing: 4
                    HomeIcon { width: 15; height: 15; glyph: "assistant"; ink: bar.accent }
                    Text {
                        visible: bar.width >= 800
                        text: qsTr("问屏幕")
                        color: bar.primaryInk
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                }
            }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: agentButton.hovered
                delay: 350
                text: qsTr("询问当前屏幕 (Ctrl+Alt+A)")
                y: parent.height + 6
            }
            onClicked: {
                bar.closePopups()
                bar.agentRequested()
            }
        }

        // 远端音频静音开关按钮 (Ctrl+Alt+M)
        AbstractButton {
            id: muteButton
            objectName: "toolbarMuteButton"
            visible: bar.audioActive && bar.width >= (bar.agentReady ? 920 : 580)
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 26
            implicitHeight: 24
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: bar.audioMuted ? qsTr("恢复远端声音") : qsTr("静音远端声音")

            background: Rectangle {
                radius: 6
                color: {
                    if (bar.audioMuted)
                        return Qt.alpha("#ff7b72", muteButton.down ? 0.28 : (muteButton.hovered ? 0.20 : 0.12))
                    return muteButton.down ? bar.pressBg : (muteButton.hovered ? bar.hoverBg : "transparent")
                }
                border.width: 1
                border.color: bar.audioMuted
                    ? Qt.alpha("#ff7b72", 0.45)
                    : (muteButton.hovered ? bar.pillBorder : Qt.alpha(bar.pillBorder, 0.7))
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: Item {
                HomeIcon {
                    objectName: "toolbarMuteIcon"
                    anchors.centerIn: parent
                    width: 14
                    height: 14
                    glyph: bar.audioMuted ? "volume-off" : "volume"
                    ink: bar.audioMuted ? (bar.darkMode ? "#ff7b72" : "#c6372c") : bar.primaryInk
                }
            }

            HoverHandler { cursorShape: Qt.PointingHandCursor }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: muteButton.hovered
                delay: 350
                y: parent.height + 6
                text: bar.audioMuted
                    ? qsTr("已静音远端声音，点击恢复 (Ctrl+Alt+M)")
                    : qsTr("静音远端声音 (Ctrl+Alt+M)")
            }

            onClicked: {
                bar.closePopups()
                bar.audioMuteToggleRequested()
            }
        }

        // 系统快捷键独占拦截开关按钮 (Ctrl+Alt+G)：拦截 Win / Alt+Tab / Alt+F4 仅发给远端
        AbstractButton {
            id: sysKeysButton
            objectName: "toolbarSysKeysButton"
            visible: bar.width >= (bar.agentReady ? 880 : 540)
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 26
            implicitHeight: 24
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: bar.systemKeysGrabbed ? qsTr("已锁定系统快捷键") : qsTr("未锁定系统快捷键")

            background: Rectangle {
                radius: 6
                color: {
                    if (bar.systemKeysGrabbed)
                        return Qt.alpha(bar.accent, sysKeysButton.down ? 0.28 : (sysKeysButton.hovered ? 0.20 : 0.12))
                    return sysKeysButton.down ? bar.pressBg : (sysKeysButton.hovered ? bar.hoverBg : "transparent")
                }
                border.width: 1
                border.color: bar.systemKeysGrabbed
                    ? Qt.alpha(bar.accent, 0.45)
                    : (sysKeysButton.hovered ? bar.pillBorder : Qt.alpha(bar.pillBorder, 0.7))
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: Item {
                HomeIcon {
                    objectName: "toolbarSysKeysIcon"
                    anchors.centerIn: parent
                    width: 14
                    height: 14
                    glyph: bar.systemKeysGrabbed ? "lock" : "unlock"
                    ink: bar.systemKeysGrabbed ? bar.accent : bar.mutedInk
                }
            }

            HoverHandler { cursorShape: Qt.PointingHandCursor }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: sysKeysButton.hovered
                delay: 350
                y: parent.height + 6
                text: bar.systemKeysGrabbed
                    ? qsTr("已锁定系统键：Win / Alt+Tab / Alt+F4 仅发往远端 (Ctrl+Alt+G)")
                    : qsTr("未锁定系统键：点击开启拦截，避免同时触发本机开始菜单 (Ctrl+Alt+G)")
            }

            onClicked: {
                bar.closePopups()
                bar.systemKeysGrabToggleRequested()
            }
        }

        // 控制开关与快捷键速查面板按钮
        AbstractButton {
            id: shortcutsButton
            objectName: "toolbarShortcutsButton"
            visible: bar.width >= (bar.agentReady ? 830 : 500)
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 26
            implicitHeight: 24
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: qsTr("控制与快捷键")

            background: Rectangle {
                radius: 6
                color: (shortcutsButton.down || shortcutsPopup.visible)
                    ? bar.pressBg
                    : (shortcutsButton.hovered ? bar.hoverBg : "transparent")
                border.width: 1
                border.color: (shortcutsButton.hovered || shortcutsPopup.visible)
                    ? bar.pillBorder
                    : Qt.alpha(bar.pillBorder, 0.7)
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: Item {
                HomeIcon {
                    anchors.centerIn: parent
                    width: 14
                    height: 14
                    glyph: "keyboard"
                    ink: bar.primaryInk
                }
            }

            HoverHandler { cursorShape: Qt.PointingHandCursor }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: shortcutsButton.hovered && !shortcutsPopup.visible
                delay: 350
                y: parent.height + 6
                text: qsTr("控制开关与快捷键列表")
            }

            onClicked: {
                displayPopup.close()
                codecPopup.close()
                connectionPopup.close()
                if (shortcutsPopup.visible)
                    shortcutsPopup.close()
                else
                    shortcutsPopup.open()
            }

            Popup {
                id: shortcutsPopup
                objectName: "toolbarShortcutsPopup"
                parent: shortcutsButton
                popupType: bar.useWindowPopup ? Popup.Window : Popup.Item
                x: Math.round(shortcutsButton.width - width)
                y: shortcutsButton.height + 4
                width: 288
                padding: 6
                margins: 4
                modal: false
                focus: true
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                background: Rectangle {
                    radius: 8
                    color: bar.popupBg
                    border.width: 1
                    border.color: bar.popupBorder
                }

                contentItem: ColumnLayout {
                    id: shortcutsCol
                    spacing: 2

                    Text {
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.topMargin: 2
                        Layout.bottomMargin: 2
                        text: qsTr("实时控制开关")
                        color: bar.mutedInk
                        font.pixelSize: 11
                    }

                    // 1. 锁定系统键 (Ctrl+Alt+G)
                    AbstractButton {
                        id: popupSysKeysItem
                        objectName: "popupToggleSysKeys"
                        Layout.fillWidth: true
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 8
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus
                        background: Rectangle {
                            radius: 6
                            color: popupSysKeysItem.down ? bar.pressBg : (popupSysKeysItem.hovered ? bar.hoverBg : "transparent")
                        }
                        contentItem: RowLayout {
                            spacing: 7
                            Item {
                                implicitWidth: 13; implicitHeight: 13
                                HomeIcon {
                                    visible: bar.systemKeysGrabbed
                                    anchors.centerIn: parent
                                    width: 13; height: 13
                                    glyph: "check"
                                    ink: bar.accent
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: qsTr("锁定系统键 (Win / Alt+Tab)")
                                color: bar.primaryInk
                                font.pixelSize: 12
                                font.weight: bar.systemKeysGrabbed ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                            Text {
                                text: "Ctrl+Alt+G"
                                color: bar.mutedInk
                                font.family: "Cascadia Mono, Consolas, monospace"
                                font.pixelSize: 11
                            }
                        }
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        onClicked: bar.systemKeysGrabToggleRequested()
                    }

                    // 2. 静音远端声音 (Ctrl+Alt+M)
                    AbstractButton {
                        id: popupMuteItem
                        objectName: "popupToggleMute"
                        visible: bar.audioActive
                        Layout.fillWidth: true
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 8
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus
                        background: Rectangle {
                            radius: 6
                            color: popupMuteItem.down ? bar.pressBg : (popupMuteItem.hovered ? bar.hoverBg : "transparent")
                        }
                        contentItem: RowLayout {
                            spacing: 7
                            Item {
                                implicitWidth: 13; implicitHeight: 13
                                HomeIcon {
                                    visible: bar.audioMuted
                                    anchors.centerIn: parent
                                    width: 13; height: 13
                                    glyph: "check"
                                    ink: bar.accent
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: qsTr("静音远端声音")
                                color: bar.primaryInk
                                font.pixelSize: 12
                                font.weight: bar.audioMuted ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                            Text {
                                text: "Ctrl+Alt+M"
                                color: bar.mutedInk
                                font.family: "Cascadia Mono, Consolas, monospace"
                                font.pixelSize: 11
                            }
                        }
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        onClicked: bar.audioMuteToggleRequested()
                    }

                    // 3. 切换 3D 游戏相对鼠标捕获 (Ctrl+Alt+R)
                    AbstractButton {
                        id: popupRelMouseItem
                        objectName: "popupToggleRelMouse"
                        Layout.fillWidth: true
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 8
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus
                        background: Rectangle {
                            radius: 6
                            color: popupRelMouseItem.down ? bar.pressBg : (popupRelMouseItem.hovered ? bar.hoverBg : "transparent")
                        }
                        contentItem: RowLayout {
                            spacing: 7
                            Item {
                                implicitWidth: 13; implicitHeight: 13
                                HomeIcon {
                                    visible: bar.mouseLocked
                                    anchors.centerIn: parent
                                    width: 13; height: 13
                                    glyph: "check"
                                    ink: bar.accent
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: bar.mouseLocked ? qsTr("释放游戏鼠标锁定") : qsTr("暂停/恢复游戏鼠标锁定")
                                color: bar.primaryInk
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            Text {
                                text: "Ctrl+Alt+R"
                                color: bar.mutedInk
                                font.family: "Cascadia Mono, Consolas, monospace"
                                font.pixelSize: 11
                            }
                        }
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        onClicked: {
                            shortcutsPopup.close()
                            bar.relativeMouseToggleRequested()
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        Layout.bottomMargin: 4
                        Layout.leftMargin: 6
                        Layout.rightMargin: 6
                        height: 1
                        color: bar.hairlineColor
                    }

                    Text {
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.bottomMargin: 2
                        text: qsTr("更多快捷键")
                        color: bar.mutedInk
                        font.pixelSize: 11
                    }

                    Repeater {
                        model: [
                            { label: qsTr("全屏 / 退出全屏"), key: "Ctrl+Alt+Enter" },
                            { label: qsTr("切换下一块远端显示器"), key: "Ctrl+Alt+N" },
                            { label: qsTr("切换第 1~9 块远端显示器"), key: "Ctrl+Alt+1~9" },
                            { label: qsTr("打开 / 聚焦 AI 悬浮条"), key: "Ctrl+Alt+A" },
                            { label: qsTr("开启 / 暂停 AI 实时语音"), key: "Ctrl+Space" }
                        ]
                        delegate: Item {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: 24
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    text: modelData.label
                                    color: bar.mutedInk
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                                Text {
                                    text: modelData.key
                                    color: bar.primaryInk
                                    font.family: "Cascadia Mono, Consolas, monospace"
                                    font.pixelSize: 11
                                }
                            }
                        }
                    }
                }
            }
        }

        // 5. [1:1] 按钮：点击后调整窗口大小使远程画面尺寸等于远程分辨率
        AbstractButton {
            id: oneToOneButton
            objectName: "toolbarOneToOneButton"
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: oneToOneLabel.implicitWidth + leftPadding + rightPadding
            implicitHeight: 24
            leftPadding: 8
            rightPadding: 8
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            enabled: bar.canOneToOne
            focusPolicy: Qt.NoFocus
            opacity: enabled ? 1.0 : 0.45

            background: Rectangle {
                radius: 6
                color: oneToOneButton.down
                    ? bar.pressBg
                    : (oneToOneButton.hovered ? bar.hoverBg : "transparent")
                border.width: 1
                border.color: oneToOneButton.hovered ? bar.pillBorder : Qt.alpha(bar.pillBorder, 0.7)
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: Text {
                id: oneToOneLabel
                text: "1:1"
                color: bar.primaryInk
                font.pixelSize: 11
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }

            HoverHandler {
                cursorShape: oneToOneButton.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: oneToOneButton.hovered
                delay: 400
                text: qsTr("调整窗口大小，使远程画面按远程分辨率 1:1 显示")
                y: parent.height + 6
            }

            onClicked: {
                bar.closePopups()
                bar.oneToOneRequested()
            }
        }

        // 6. 全屏按钮
        AbstractButton {
            id: fullscreenButton
            objectName: "toolbarFullscreenButton"
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: fullscreenRow.implicitWidth + leftPadding + rightPadding
            implicitHeight: 24
            leftPadding: 7
            rightPadding: 7
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 6
                color: fullscreenButton.down
                    ? bar.pressBg
                    : (fullscreenButton.hovered ? bar.hoverBg : "transparent")
                border.width: 1
                border.color: fullscreenButton.hovered ? bar.pillBorder : Qt.alpha(bar.pillBorder, 0.7)
                Behavior on color { ColorAnimation { duration: 90 } }
            }

            contentItem: RowLayout {
                id: fullscreenRow
                spacing: 5

                HomeIcon {
                    objectName: "toolbarFullscreenIcon"
                    Layout.alignment: Qt.AlignVCenter
                    width: 13
                    height: 13
                    glyph: bar.fullscreen ? "fullscreen-exit" : "fullscreen"
                    ink: bar.primaryInk
                }

                Text {
                    objectName: "toolbarFullscreenText"
                    visible: bar.width >= (bar.agentReady ? 800 : 620)
                    Layout.alignment: Qt.AlignVCenter
                    text: bar.fullscreen ? qsTr("退出全屏") : qsTr("全屏")
                    color: bar.primaryInk
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }
            }

            HoverHandler {
                cursorShape: Qt.PointingHandCursor
            }

            AppToolTip {
                darkMode: bar.darkMode
                useWindowPopup: bar.useWindowPopup
                visible: fullscreenButton.hovered
                delay: 400
                y: parent.height + 6
                text: bar.fullscreen
                    ? qsTr("退出全屏 (Ctrl+Alt+Enter)")
                    : qsTr("全屏显示远程画面 (Ctrl+Alt+Enter)")
            }

            onClicked: {
                bar.closePopups()
                bar.fullscreenToggleRequested()
            }
        }
    }
}
