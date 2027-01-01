pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

FocusScope {
    id: page
    required property var backend
    required property bool darkMode
    required property color accent
    signal backRequested()

    property string currentTab: "display"
    readonly property bool showServiceTab: Boolean(backend && backend.serviceSupported)
    readonly property bool serviceManaged: Boolean(backend && backend.serviceManaged)
    readonly property string serviceInstallState: backend && backend.serviceInstallState ? String(backend.serviceInstallState) : "not_installed"
    readonly property bool serviceBusy: Boolean(backend && backend.serviceActionBusy)
    readonly property string serviceMessage: backend && backend.serviceActionMessage ? String(backend.serviceActionMessage) : ""
    readonly property bool showAgentTab: Boolean(backend && backend.agentSupported)
    readonly property var tabs: {
        const items = [{ id: "display", label: qsTr("显示"), glyph: "device" },
                       { id: "control", label: qsTr("控制与快捷键"), glyph: "keyboard" },
                       { id: "network", label: qsTr("网络"), glyph: "network" }]
        if (showAgentTab) items.push({ id: "agent", label: qsTr("AI 助手"), glyph: "assistant" })
        if (showServiceTab) items.push({ id: "service", label: qsTr("系统服务"), glyph: "shield" })
        items.push({ id: "about", label: qsTr("关于"), glyph: "info" })
        return items
    }
    onCurrentTabChanged: contentScroll.contentY = 0

    property bool serverKeyVisible: false
    property bool qtLicenseExpanded: false
    readonly property string savedServerAddress: backend && backend.serverAddress ? backend.serverAddress : ""
    readonly property string savedServerKey: backend && backend.serverKey ? backend.serverKey : ""
    readonly property bool hasConfiguredServer: backend
        ? (backend.hasServerConfig !== undefined ? Boolean(backend.hasServerConfig) : savedServerAddress.length > 0)
        : false
    readonly property bool relayOnline: Boolean(backend && backend.signalingOnline)
    readonly property string appVersion: backend && backend.coreVersion ? backend.coreVersion : "0.1.0"
    readonly property string qtVersionText: backend && backend.qtVersion ? backend.qtVersion : ""
    readonly property var pkgs: backend && backend.packages ? backend.packages : null
    readonly property bool updateChecking: Boolean(backend && backend.updateCheckBusy)
    readonly property bool updateAvailable: Boolean(backend && backend.updateAvailable)
    readonly property bool updateDownloading: Boolean(backend && backend.updateDownloading)
    readonly property bool updateError: Boolean(backend && backend.updateError)
    readonly property double updateProgress: backend && backend.updateProgress !== undefined ? Number(backend.updateProgress) : 0
    readonly property string updateAvailableVersion: backend && backend.updateAvailableVersion ? String(backend.updateAvailableVersion) : ""
    readonly property string updateStatusText: backend && backend.updateCheckStatus ? backend.updateCheckStatus : ""

    readonly property color sidebarBg: darkMode ? "#0a0a0c" : "#f5f6f8"
    readonly property color panel: darkMode ? "#19191c" : "#ffffff"
    readonly property color inset: darkMode ? "#202024" : "#f6f7fa"
    readonly property color well: darkMode ? "#131315" : "#f1f3f7"
    readonly property color line: darkMode ? "#26262b" : "#dce0e6"
    readonly property color ink: darkMode ? "#f2f3f6" : "#20252d"
    readonly property color muted: darkMode ? "#a7a9b4" : "#5d6572"
    readonly property color success: darkMode ? "#67da96" : "#167642"
    readonly property color warning: darkMode ? "#ffab9b" : "#ac392d"
    readonly property color hoverFill: darkMode ? Qt.rgba(1, 1, 1, 0.06) : Qt.rgba(0, 0, 0, 0.05)
    readonly property color activeFill: darkMode ? Qt.rgba(1, 1, 1, 0.10) : Qt.rgba(0, 0, 0, 0.08)

    function contrastingInk(fill: color): color {
        const linear = value => value <= 0.04045 ? value / 12.92 : Math.pow((value + 0.055) / 1.055, 2.4)
        const luminance = 0.2126 * linear(fill.r) + 0.7152 * linear(fill.g) + 0.0722 * linear(fill.b)
        return luminance > 0.179 ? "black" : "white"
    }

    function networkMessage(message, tone) {
        networkFeedback.text = message
        networkFeedback.color = tone
        clearNetworkFeedback.restart()
    }

    function syncServerInputs() {
        serverAddressInput.text = savedServerAddress
        serverKeyInput.text = savedServerKey
    }

    function saveRelayServer() {
        const addr = serverAddressInput.text.trim()
        const key = serverKeyInput.text.trim()
        if (!addr.length && key.length) {
            networkMessage(qsTr("请输入服务器地址"), page.warning)
            serverAddressInput.forceActiveFocus()
            return
        }
        if (addr.length && !key.length && !addr.includes("@")) {
            networkMessage(qsTr("请输入服务器 KEY"), page.warning)
            serverKeyInput.forceActiveFocus()
            return
        }
        const failure = page.backend.saveServerConfig(addr, key)
        if (failure) {
            networkMessage(failure, page.warning)
            return
        }
        serverAddressInput.text = savedServerAddress
        serverKeyInput.text = savedServerKey
        if (!addr.length)
            networkMessage(page.hasConfiguredServer
                           ? qsTr("已清除自定义配置，正在连接默认中转服务…")
                           : qsTr("已清除中转服务配置"), page.muted)
        else
            networkMessage(qsTr("已保存，正在连接中转服务…"), page.success)
    }

    onSavedServerAddressChanged: Qt.callLater(syncServerInputs)
    onSavedServerKeyChanged: Qt.callLater(syncServerInputs)
    Component.onCompleted: syncServerInputs()

    Timer { id: clearNetworkFeedback; interval: 4000; onTriggered: networkFeedback.text = "" }

    AppToolTipStyle { darkMode: page.darkMode }

    Keys.onEscapePressed: page.backRequested()

    component SettingsTextField: TextField {
        id: field
        Layout.fillWidth: true
        implicitHeight: 44
        selectByMouse: true
        font.pixelSize: 14
        color: page.ink
        selectionColor: page.accent
        selectedTextColor: page.contrastingInk(page.accent)
        placeholderTextColor: Qt.alpha(page.muted, 0.72)
        leftPadding: 14
        rightPadding: 14
        cursorDelegate: Rectangle { width: 1; color: page.accent }
        ContextMenu.menu: AppTextContextMenu {
            targetField: field
            darkMode: page.darkMode
        }
        background: Rectangle {
            radius: 10
            color: page.darkMode ? page.well : page.panel
            border.width: 1
            border.color: field.activeFocus ? page.accent : page.line
            Rectangle {
                objectName: "focusRing"
                visible: field.activeFocus
                anchors.fill: parent
                anchors.margins: -3
                radius: 13
                color: "transparent"
                border.width: 2
                border.color: Qt.alpha(page.accent, page.darkMode ? 0.45 : 0.35)
            }
        }
    }

    component ThemeMockWindow: Item {
        id: mock
        required property bool dark
        required property color accent

        Rectangle {
            anchors.fill: parent
            radius: 10
            color: mock.dark ? "#202126" : "#f2f3f6"
        }

        Rectangle {
            x: 6
            y: 6
            width: mock.width - 12
            height: mock.height - 12
            radius: 6
            color: mock.dark ? "#0e0f12" : "#ffffff"
            border.width: 1
            border.color: mock.dark ? "#2a2b32" : "#e3e5ea"

            Rectangle {
                x: 1
                y: 1
                width: 14
                height: parent.height - 2
                radius: 5
                color: mock.dark ? "#25262c" : "#f4f5f8"

                Rectangle {
                    x: 4
                    y: 5
                    width: 6
                    height: 6
                    radius: 3
                    color: mock.dark ? "#4b4d57" : "#c5c9d2"
                }
            }

            Item {
                x: 20
                y: 6
                width: parent.width - 25
                height: parent.height - 12

                Rectangle {
                    x: 14
                    y: 0
                    width: parent.width - 16
                    height: 2.5
                    radius: 1.25
                    color: mock.accent
                }

                Rectangle {
                    x: 2
                    y: 8
                    width: parent.width * 0.54
                    height: 2.5
                    radius: 1.25
                    color: mock.dark ? "#3f414b" : "#d6d9e0"
                }

                Rectangle {
                    x: 2
                    y: 13.5
                    width: parent.width * 0.78
                    height: 2.5
                    radius: 1.25
                    color: mock.dark ? "#3f414b" : "#d6d9e0"
                }

                Rectangle {
                    x: 2
                    y: 19
                    width: parent.width * 0.36
                    height: 2.5
                    radius: 1.25
                    color: mock.dark ? "#3f414b" : "#d6d9e0"
                }

                Rectangle {
                    x: parent.width * 0.44
                    y: 19
                    width: parent.width * 0.52
                    height: 2.5
                    radius: 1.25
                    color: mock.accent
                }

                Rectangle {
                    x: 0
                    y: parent.height - 11
                    width: parent.width
                    height: 11
                    radius: 5.5
                    color: mock.dark ? "#14151a" : "#ffffff"
                    border.width: 1
                    border.color: mock.dark ? "#2e3038" : "#e0e3ea"

                    Rectangle {
                        anchors.right: parent.right
                        anchors.rightMargin: 3
                        anchors.verticalCenter: parent.verticalCenter
                        width: 5
                        height: 5
                        radius: 2.5
                        color: mock.accent
                    }
                }
            }
        }
    }

    component ThemeModeOption: AbstractButton {
        id: option
        required property string mode
        required property string label
        readonly property bool selected: page.backend.themeMode === mode

        objectName: "themeMode-" + mode
        implicitWidth: 96
        implicitHeight: 84
        padding: 0
        hoverEnabled: true
        focusPolicy: Qt.TabFocus
        Accessible.name: qsTr("颜色模式：%1").arg(label)
        ToolTip.visible: hovered
        ToolTip.delay: 400
        ToolTip.text: label

        contentItem: Column {
            spacing: 7
            Item {
                id: previewBox
                width: option.implicitWidth
                height: 62

                ThemeMockWindow {
                    visible: option.mode !== "system"
                    anchors.fill: parent
                    dark: option.mode === "dark"
                    accent: page.accent
                }

                Item {
                    visible: option.mode === "system"
                    anchors.fill: parent

                    Item {
                        x: 0
                        y: 0
                        width: Math.floor(parent.width / 2)
                        height: parent.height
                        clip: true
                        ThemeMockWindow {
                            x: 0
                            y: 0
                            width: previewBox.width
                            height: previewBox.height
                            dark: false
                            accent: page.accent
                        }
                    }

                    Item {
                        x: Math.floor(parent.width / 2)
                        y: 0
                        width: parent.width - x
                        height: parent.height
                        clip: true
                        ThemeMockWindow {
                            x: -parent.x
                            y: 0
                            width: previewBox.width
                            height: previewBox.height
                            dark: true
                            accent: page.accent
                        }
                    }
                }

                Rectangle {
                    objectName: "themeModeBorder"
                    anchors.fill: parent
                    radius: 10
                    color: "transparent"
                    border.width: option.selected || option.visualFocus ? 2 : 1
                    border.color: option.selected || option.visualFocus
                        ? page.accent
                        : (option.hovered ? Qt.alpha(page.ink, 0.35) : page.line)
                }
            }

            Text {
                width: option.implicitWidth
                text: option.label
                horizontalAlignment: Text.AlignHCenter
                font.pixelSize: 12
                font.weight: option.selected ? Font.DemiBold : Font.Normal
                color: option.selected ? page.ink : page.muted
            }
        }

        background: Item {}
        onClicked: page.backend.themeMode = option.mode
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // 左侧侧边栏
        Rectangle {
            id: sidebar
            objectName: "settingsSidebar"
            Layout.fillHeight: true
            Layout.preferredWidth: Math.min(220, Math.max(156, Math.round(page.width * 0.23)))
            color: page.sidebarBg

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 10
                    spacing: 8

                    AbstractButton {
                        id: backButton
                        objectName: "settingsBackButton"
                        implicitWidth: 32
                        implicitHeight: 32
                        padding: 0
                        hoverEnabled: true
                        focusPolicy: Qt.TabFocus
                        Accessible.name: qsTr("返回首页")
                        ToolTip.visible: hovered
                        ToolTip.delay: 400
                        ToolTip.text: qsTr("返回首页")
                        contentItem: Item {
                            HomeIcon {
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                glyph: "back"
                                ink: page.ink
                            }
                        }
                        background: Rectangle {
                            radius: 8
                            color: backButton.down ? page.activeFill : (backButton.hovered ? page.hoverFill : "transparent")
                            border.color: backButton.visualFocus ? page.accent : "transparent"
                        }
                        onClicked: page.backRequested()
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("设置")
                        color: page.ink
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                }

                Repeater {
                    model: page.tabs
                    delegate: AbstractButton {
                        id: tabButton
                        required property var modelData
                        readonly property bool selected: page.currentTab === modelData.id

                        objectName: "settingsTab-" + modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 38
                        leftPadding: 12
                        rightPadding: 12
                        topPadding: 0
                        bottomPadding: 0
                        hoverEnabled: true
                        focusPolicy: Qt.TabFocus
                        Accessible.name: modelData.label

                        background: Rectangle {
                            radius: 8
                            color: tabButton.selected
                                ? page.activeFill
                                : (tabButton.down ? page.activeFill : (tabButton.hovered ? page.hoverFill : "transparent"))
                            border.color: tabButton.visualFocus ? page.accent : "transparent"

                            Rectangle {
                                visible: tabButton.selected
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                width: 3
                                height: 16
                                radius: 1.5
                                color: page.accent
                            }
                        }

                        contentItem: RowLayout {
                            spacing: 10

                            HomeIcon {
                                width: 16
                                height: 16
                                glyph: tabButton.modelData.glyph
                                ink: tabButton.selected ? page.accent : page.muted
                            }

                            Text {
                                Layout.fillWidth: true
                                text: tabButton.modelData.label
                                color: tabButton.selected ? page.ink : page.muted
                                font.pixelSize: 14
                                font.weight: tabButton.selected ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                        }

                        onClicked: page.currentTab = tabButton.modelData.id
                    }
                }

                Item { Layout.fillHeight: true }
            }

            Rectangle {
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: 1
                color: page.line
            }
        }

        // 右侧设置内容区
        Flickable {
            id: contentScroll
            objectName: "settingsContentScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentHeight: contentColumn.y + contentColumn.implicitHeight + 36
            flickableDirection: Flickable.VerticalFlick
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: contentColumn
                x: Math.min(36, Math.max(18, Math.round((contentScroll.width - width) / 2)))
                y: 26
                width: Math.min(780, Math.max(240, contentScroll.width - 72))
                spacing: 0

                // “显示” Tab 内容
                ColumnLayout {
                    objectName: "settingsPanel-display"
                    visible: page.currentTab === "display"
                    Layout.fillWidth: true
                    spacing: 0

                    Text {
                        text: qsTr("显示")
                        color: page.ink
                        font.pixelSize: 22
                        font.weight: Font.DemiBold
                    }

                    Rectangle {
                        Layout.topMargin: 18
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.bottomMargin: 20
                        columns: contentColumn.width >= 560 ? 2 : 1
                        columnSpacing: 24
                        rowSpacing: 14

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            spacing: 6

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("颜色模式")
                                color: page.ink
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("使用浅色或深色模式，或跟随系统设置")
                                color: page.muted
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                            }
                        }

                        Row {
                            Layout.alignment: contentColumn.width >= 560 ? (Qt.AlignRight | Qt.AlignVCenter) : Qt.AlignLeft
                            spacing: 12

                            ThemeModeOption { mode: "system"; label: qsTr("跟随系统") }
                            ThemeModeOption { mode: "light"; label: qsTr("浅色") }
                            ThemeModeOption { mode: "dark"; label: qsTr("深色") }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    // 远控画质与分辨率默认设置
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.bottomMargin: 20
                        spacing: 14

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("默认远程分辨率")
                                color: page.ink
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("默认按被控端物理分辨率原生传输，避免窗口略小导致画面降采样变糊；弱网或带宽受限时可改为自适应窗口或上限档位。会话中也可随时热切换远端系统物理分辨率。")
                                color: page.muted
                                font.pixelSize: 13
                                lineHeight: 1.3
                                wrapMode: Text.Wrap
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: [
                                    { id: "native", label: qsTr("原生物理分辨率") },
                                    { id: "adaptive", label: qsTr("自适应窗口") },
                                    { id: "cap_2160p", label: qsTr("上限 4K") },
                                    { id: "cap_1440p", label: qsTr("上限 2K") },
                                    { id: "cap_1080p", label: qsTr("上限 1080p") },
                                    { id: "cap_720p", label: qsTr("上限 720p") }
                                ]
                                delegate: AbstractButton {
                                    id: resChoiceBtn
                                    required property var modelData
                                    readonly property bool selected: (page.backend && page.backend.defaultResolutionMode
                                        ? String(page.backend.defaultResolutionMode)
                                        : "native") === modelData.id

                                    objectName: "settingsResMode-" + modelData.id
                                    implicitWidth: resChoiceLabel.implicitWidth + 24
                                    implicitHeight: 34
                                    hoverEnabled: true
                                    focusPolicy: Qt.TabFocus

                                    background: Rectangle {
                                        radius: 8
                                        color: resChoiceBtn.selected
                                            ? Qt.alpha(page.accent, page.darkMode ? 0.22 : 0.12)
                                            : (resChoiceBtn.hovered ? page.hoverFill : page.inset)
                                        border.width: resChoiceBtn.selected ? 1.5 : 1
                                        border.color: resChoiceBtn.selected ? page.accent : page.line
                                    }

                                    contentItem: Text {
                                        id: resChoiceLabel
                                        text: resChoiceBtn.modelData.label
                                        color: resChoiceBtn.selected ? page.accent : page.ink
                                        font.pixelSize: 13
                                        font.weight: resChoiceBtn.selected ? Font.DemiBold : Font.Normal
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }

                                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                                    onClicked: {
                                        if (page.backend && page.backend.defaultResolutionMode !== undefined)
                                            page.backend.defaultResolutionMode = resChoiceBtn.modelData.id
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.bottomMargin: 20
                        spacing: 14

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 16

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("默认视频码率")
                                    color: page.ink
                                    font.pixelSize: 15
                                    font.weight: Font.DemiBold
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("自适应模式（ABR）根据网络拥塞动态调节且不超过设定上限；固定码率模式锁定设定值（中继路径仍受服务端上限保护）。会话中支持零黑屏热切换。")
                                    color: page.muted
                                    font.pixelSize: 13
                                    lineHeight: 1.3
                                    wrapMode: Text.Wrap
                                }
                            }

                            Row {
                                spacing: 8
                                Repeater {
                                    model: [
                                        { id: "auto", label: qsTr("自适应 (ABR)") },
                                        { id: "fixed", label: qsTr("固定码率") }
                                    ]
                                    delegate: AbstractButton {
                                        id: brModeChoice
                                        required property var modelData
                                        readonly property bool selected: (page.backend && page.backend.defaultBitrateMode
                                            ? String(page.backend.defaultBitrateMode)
                                            : "auto") === modelData.id

                                        objectName: "settingsBitrateMode-" + modelData.id
                                        implicitWidth: brModeChoiceLbl.implicitWidth + 22
                                        implicitHeight: 34
                                        hoverEnabled: true
                                        focusPolicy: Qt.TabFocus

                                        background: Rectangle {
                                            radius: 8
                                            color: brModeChoice.selected
                                                ? Qt.alpha(page.accent, page.darkMode ? 0.22 : 0.12)
                                                : (brModeChoice.hovered ? page.hoverFill : page.inset)
                                            border.width: brModeChoice.selected ? 1.5 : 1
                                            border.color: brModeChoice.selected ? page.accent : page.line
                                        }
                                        contentItem: Text {
                                            id: brModeChoiceLbl
                                            text: brModeChoice.modelData.label
                                            color: brModeChoice.selected ? page.accent : page.ink
                                            font.pixelSize: 13
                                            font.weight: brModeChoice.selected ? Font.DemiBold : Font.Normal
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                                        onClicked: {
                                            if (page.backend && page.backend.defaultBitrateMode !== undefined)
                                                page.backend.defaultBitrateMode = brModeChoice.modelData.id
                                        }
                                    }
                                }
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: [
                                    { kbps: 4000, label: qsTr("流畅 · 4 Mbps") },
                                    { kbps: 8000, label: qsTr("标清 · 8 Mbps") },
                                    { kbps: 15000, label: qsTr("高清 · 15 Mbps") },
                                    { kbps: 20000, label: qsTr("超清 · 20 Mbps") },
                                    { kbps: 35000, label: qsTr("原画 · 35 Mbps") },
                                    { kbps: 50000, label: qsTr("极清 · 50 Mbps") }
                                ]
                                delegate: AbstractButton {
                                    id: brPresetChoice
                                    required property var modelData
                                    readonly property int curKbps: page.backend && page.backend.defaultBitrateKbps !== undefined
                                        ? Number(page.backend.defaultBitrateKbps)
                                        : 20000
                                    readonly property bool selected: Math.round(curKbps / 1000) === Math.round(modelData.kbps / 1000)

                                    objectName: "settingsBitratePreset-" + modelData.kbps
                                    implicitWidth: brPresetLbl.implicitWidth + 22
                                    implicitHeight: 32
                                    hoverEnabled: true
                                    focusPolicy: Qt.TabFocus

                                    background: Rectangle {
                                        radius: 8
                                        color: brPresetChoice.selected
                                            ? Qt.alpha(page.accent, page.darkMode ? 0.22 : 0.12)
                                            : (brPresetChoice.hovered ? page.hoverFill : page.inset)
                                        border.width: brPresetChoice.selected ? 1.5 : 1
                                        border.color: brPresetChoice.selected ? page.accent : page.line
                                    }
                                    contentItem: Text {
                                        id: brPresetLbl
                                        text: brPresetChoice.modelData.label
                                        color: brPresetChoice.selected ? page.accent : page.ink
                                        font.pixelSize: 12
                                        font.weight: brPresetChoice.selected ? Font.DemiBold : Font.Normal
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                                    onClicked: {
                                        if (page.backend && page.backend.defaultBitrateKbps !== undefined)
                                            page.backend.defaultBitrateKbps = brPresetChoice.modelData.kbps
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 14

                            Slider {
                                id: settingsBitrateSlider
                                objectName: "settingsBitrateSlider"
                                Layout.fillWidth: true
                                from: 2
                                to: 100
                                stepSize: 1
                                live: true
                                property bool dragging: false
                                property int pendingMbps: 20
                                Binding {
                                    target: settingsBitrateSlider
                                    property: "value"
                                    value: Math.max(2, Math.min(100, Math.round(
                                        (page.backend && page.backend.defaultBitrateKbps !== undefined
                                            ? Number(page.backend.defaultBitrateKbps)
                                            : 20000) / 1000)))
                                    when: !settingsBitrateSlider.pressed && !settingsBitrateSlider.dragging
                                    restoreMode: Binding.RestoreBindingOrValue
                                }
                                onPressedChanged: {
                                    if (pressed) {
                                        dragging = true
                                        pendingMbps = Math.round(value)
                                    } else if (dragging) {
                                        const commitMbps = pendingMbps
                                        if (page.backend && page.backend.defaultBitrateKbps !== undefined)
                                            page.backend.defaultBitrateKbps = commitMbps * 1000
                                        dragging = false
                                    }
                                }
                                onMoved: {
                                    pendingMbps = Math.round(value)
                                    if (!pressed && page.backend && page.backend.defaultBitrateKbps !== undefined)
                                        page.backend.defaultBitrateKbps = pendingMbps * 1000
                                }
                            }

                            Text {
                                objectName: "settingsBitrateSliderValue"
                                Layout.preferredWidth: 68
                                horizontalAlignment: Text.AlignRight
                                text: Math.round(settingsBitrateSlider.value) + " Mbps"
                                color: page.ink
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }
                }

                // “控制与快捷键” Tab 内容
                ColumnLayout {
                    objectName: "settingsPanel-control"
                    visible: page.currentTab === "control"
                    Layout.fillWidth: true
                    spacing: 0

                    component SettingsSwitchRow: RowLayout {
                        id: swRow
                        required property string toggleName
                        required property string title
                        required property string subtitle
                        required property bool checked
                        property bool switchEnabled: true
                        signal toggled(bool nextChecked)

                        Layout.fillWidth: true
                        Layout.topMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 20

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4

                            Text {
                                Layout.fillWidth: true
                                text: swRow.title
                                color: swRow.switchEnabled ? page.ink : page.muted
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                                wrapMode: Text.Wrap
                            }

                            Text {
                                Layout.fillWidth: true
                                text: swRow.subtitle
                                color: page.muted
                                font.pixelSize: 13
                                lineHeight: 1.3
                                wrapMode: Text.Wrap
                            }
                        }

                        AbstractButton {
                            id: pillToggle
                            objectName: swRow.toggleName
                            Layout.alignment: Qt.AlignVCenter
                            implicitWidth: 44
                            implicitHeight: 24
                            enabled: swRow.switchEnabled
                            opacity: enabled ? 1.0 : 0.45
                            hoverEnabled: true
                            Accessible.role: Accessible.CheckBox
                            Accessible.name: swRow.title
                            Accessible.checked: swRow.checked

                            background: Rectangle {
                                radius: 12
                                color: swRow.checked
                                    ? (pillToggle.down ? Qt.darker(page.accent, 1.12) : page.accent)
                                    : (page.darkMode ? "#2e3038" : "#cfd5df")
                                border.width: 1
                                border.color: swRow.checked ? page.accent : page.line
                                Behavior on color { ColorAnimation { duration: 120 } }

                                Rectangle {
                                    width: 18
                                    height: 18
                                    radius: 9
                                    y: 2
                                    x: swRow.checked ? 23 : 3
                                    color: swRow.checked ? page.contrastingInk(page.accent) : "#ffffff"
                                    Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                                }
                            }

                            HoverHandler {
                                cursorShape: pillToggle.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            }

                            onClicked: swRow.toggled(!swRow.checked)
                        }
                    }

                    Text {
                        text: qsTr("控制与快捷键")
                        color: page.ink
                        font.pixelSize: 22
                        font.weight: Font.DemiBold
                    }

                    Text {
                        Layout.topMargin: 8
                        Layout.fillWidth: true
                        text: qsTr("管理远控时的系统按键拦截、此电脑作为被控端的共享权限，以及所有远控与 AI 快捷键。")
                        color: page.muted
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    Rectangle {
                        Layout.topMargin: 18
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    // 1. 主控端体验
                    Text {
                        Layout.topMargin: 20
                        text: qsTr("主控端（控制远端电脑时）")
                        color: page.muted
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }

                    SettingsSwitchRow {
                        toggleName: "toggleGrabSystemKeys"
                        title: qsTr("默认锁定系统快捷键（Win / Alt+Tab / Alt+F4）")
                        subtitle: qsTr("当焦点在远控画面上时，将 Win、Win+组合键、Alt+Tab、Alt+F4 仅发给远端电脑，避免同时触发本机开始菜单或切走本机窗口。远控中可随时在顶部工具栏或按 Ctrl+Alt+G 切换。")
                        checked: page.backend && page.backend.grabSystemKeysByDefault !== undefined
                            ? Boolean(page.backend.grabSystemKeysByDefault)
                            : true
                        onToggled: (next) => {
                            if (page.backend && page.backend.grabSystemKeysByDefault !== undefined)
                                page.backend.grabSystemKeysByDefault = next
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    // 2. 被控端权限与防争抢
                    Text {
                        Layout.topMargin: 22
                        text: qsTr("被控端（此电脑被远控时）")
                        color: page.muted
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }

                    SettingsSwitchRow {
                        toggleName: "toggleHostEnabled"
                        title: qsTr("允许此电脑接受远程连接")
                        subtitle: qsTr("关闭后停止被控监听，其他设备将无法连接此电脑。")
                        checked: page.backend && page.backend.hostEnabled !== undefined
                            ? Boolean(page.backend.hostEnabled)
                            : true
                        onToggled: (next) => {
                            if (page.backend && page.backend.hostEnabled !== undefined)
                                page.backend.hostEnabled = next
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: page.line }

                    SettingsSwitchRow {
                        toggleName: "toggleAllowRemoteInput"
                        title: qsTr("允许远端控制键盘与鼠标")
                        subtitle: qsTr("关闭后连接方仅可观看画面，无法向此电脑注入任何键鼠输入。")
                        switchEnabled: page.backend && page.backend.hostEnabled !== undefined ? Boolean(page.backend.hostEnabled) : true
                        checked: page.backend && page.backend.allowRemoteInput !== undefined
                            ? Boolean(page.backend.allowRemoteInput)
                            : true
                        onToggled: (next) => {
                            if (page.backend && page.backend.allowRemoteInput !== undefined)
                                page.backend.allowRemoteInput = next
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: page.line }

                    SettingsSwitchRow {
                        toggleName: "toggleShareAudio"
                        title: qsTr("共享此电脑系统声音")
                        subtitle: qsTr("允许控制端同步收听此电脑正在播放的系统音频。")
                        switchEnabled: page.backend && page.backend.hostEnabled !== undefined ? Boolean(page.backend.hostEnabled) : true
                        checked: page.backend && page.backend.shareAudio !== undefined
                            ? Boolean(page.backend.shareAudio)
                            : true
                        onToggled: (next) => {
                            if (page.backend && page.backend.shareAudio !== undefined)
                                page.backend.shareAudio = next
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: page.line }

                    SettingsSwitchRow {
                        toggleName: "toggleShareClipboard"
                        title: qsTr("双向同步文本剪贴板")
                        subtitle: qsTr("支持在主控端与此电脑之间直接复制粘贴文本。")
                        switchEnabled: page.backend && page.backend.hostEnabled !== undefined ? Boolean(page.backend.hostEnabled) : true
                        checked: page.backend && page.backend.shareClipboard !== undefined
                            ? Boolean(page.backend.shareClipboard)
                            : true
                        onToggled: (next) => {
                            if (page.backend && page.backend.shareClipboard !== undefined)
                                page.backend.shareClipboard = next
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: page.line }

                    SettingsSwitchRow {
                        toggleName: "toggleLocalInputPreempt"
                        title: qsTr("本机物理键鼠活动时暂停远控 5 秒")
                        subtitle: qsTr("默认关闭（两边键鼠可同时随时操作，不会因物理鼠标微动锁死远控）。仅在被控电脑前有人现场协助且希望本地优先时开启。")
                        switchEnabled: page.backend && page.backend.hostEnabled !== undefined
                            ? (Boolean(page.backend.hostEnabled) && (page.backend.allowRemoteInput === undefined || Boolean(page.backend.allowRemoteInput)))
                            : true
                        checked: page.backend && page.backend.localInputPreempt !== undefined
                            ? Boolean(page.backend.localInputPreempt)
                            : false
                        onToggled: (next) => {
                            if (page.backend && page.backend.localInputPreempt !== undefined)
                                page.backend.localInputPreempt = next
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: page.line }

                    // 3. 远控与 AI 快捷键总览
                    Text {
                        Layout.topMargin: 24
                        Layout.bottomMargin: 12
                        text: qsTr("快捷键总览")
                        color: page.muted
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }

                    Rectangle {
                        objectName: "shortcutsSummaryCard"
                        Layout.fillWidth: true
                        implicitHeight: shortcutListCol.implicitHeight + 28
                        radius: 12
                        color: page.inset
                        border.width: 1
                        border.color: page.line

                        ColumnLayout {
                            id: shortcutListCol
                            anchors.fill: parent
                            anchors.margins: 14
                            spacing: 10

                            Repeater {
                                model: [
                                    { label: qsTr("锁定 / 释放系统按键（Win、Alt+Tab、Alt+F4）"), key: "Ctrl + Alt + G" },
                                    { label: qsTr("静音 / 恢复远端声音"), key: "Ctrl + Alt + M" },
                                    { label: qsTr("释放 / 恢复 3D 游戏相对鼠标锁定"), key: "Ctrl + Alt + R" },
                                    { label: qsTr("全屏 / 退出全屏显示远程画面"), key: "Ctrl + Alt + Enter" },
                                    { label: qsTr("切换到下一块远端显示器"), key: "Ctrl + Alt + N" },
                                    { label: qsTr("直接切换到第 1 ~ 9 块远端显示器"), key: "Ctrl + Alt + 1~9" },
                                    { label: qsTr("打开 / 聚焦 AI 助手悬浮条"), key: "Ctrl + Alt + A" },
                                    { label: qsTr("开启 / 暂停 AI 实时语音监听"), key: "Ctrl + Space" }
                                ]
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 12

                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.label
                                        color: page.ink
                                        font.pixelSize: 13
                                        wrapMode: Text.Wrap
                                    }

                                    Rectangle {
                                        radius: 6
                                        color: page.panel
                                        border.width: 1
                                        border.color: page.line
                                        implicitHeight: 26
                                        implicitWidth: keyBadgeText.implicitWidth + 16

                                        Text {
                                            id: keyBadgeText
                                            anchors.centerIn: parent
                                            text: modelData.key
                                            color: page.ink
                                            font.family: "Cascadia Mono, Consolas, monospace"
                                            font.pixelSize: 12
                                            font.weight: Font.Medium
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // “网络” Tab 内容
                ColumnLayout {
                    objectName: "settingsPanel-network"
                    visible: page.currentTab === "network"
                    Layout.fillWidth: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("网络")
                            color: page.ink
                            font.pixelSize: 22
                            font.weight: Font.DemiBold
                        }

                        Rectangle {
                            id: relayStatusBadge
                            objectName: "networkRelayStatusBadge"
                            readonly property color tone: !page.hasConfiguredServer
                                ? page.muted
                                : (page.relayOnline ? page.success : page.muted)
                            implicitWidth: relayStatusRow.implicitWidth + 20
                            implicitHeight: 26
                            radius: 13
                            color: Qt.alpha(tone, 0.12)

                            RowLayout {
                                id: relayStatusRow
                                anchors.centerIn: parent
                                spacing: 6

                                Rectangle {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: 6
                                    implicitHeight: 6
                                    radius: 3
                                    color: relayStatusBadge.tone
                                }

                                Text {
                                    objectName: "networkRelayStatusText"
                                    text: !page.hasConfiguredServer
                                        ? qsTr("未配置中转服务")
                                        : (page.relayOnline ? qsTr("中转服务已连接") : qsTr("等待中转服务连接"))
                                    color: relayStatusBadge.tone
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.topMargin: 18
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.bottomMargin: 22
                        spacing: 14

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 5

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("中转服务")
                                color: page.ink
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("配置信令与中继服务器地址及密钥，用于 9 位控制码连接与跨网穿透；留空则仅使用 IP 直连")
                                color: page.muted
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 7

                            Text {
                                text: qsTr("服务器地址")
                                color: page.muted
                                font.pixelSize: 13
                            }

                            SettingsTextField {
                                id: serverAddressInput
                                objectName: "relayServerAddressInput"
                                placeholderText: qsTr("例如 relay.example.com:36881 或 1.2.3.4:36881")
                                Accessible.name: qsTr("服务器地址")
                                inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                                onAccepted: serverKeyInput.forceActiveFocus()
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 7

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("服务器 KEY")
                                    color: page.muted
                                    font.pixelSize: 13
                                }

                                ToolButton {
                                    id: toggleServerKeyVisibility
                                    objectName: "toggleServerKeyVisibility"
                                    readonly property string glyph: page.serverKeyVisible ? "eye" : "eye-off"
                                    implicitWidth: 26
                                    implicitHeight: 26
                                    focusPolicy: Qt.TabFocus
                                    Accessible.name: page.serverKeyVisible ? qsTr("隐藏服务器 KEY") : qsTr("显示服务器 KEY")
                                    ToolTip.visible: hovered
                                    ToolTip.delay: 400
                                    ToolTip.text: Accessible.name
                                    contentItem: Item {
                                        HomeIcon {
                                            anchors.centerIn: parent
                                            glyph: toggleServerKeyVisibility.glyph
                                            ink: page.muted
                                        }
                                    }
                                    background: Rectangle {
                                        radius: 6
                                        color: toggleServerKeyVisibility.down || toggleServerKeyVisibility.hovered
                                            ? page.hoverFill : "transparent"
                                        border.color: toggleServerKeyVisibility.visualFocus ? page.accent : "transparent"
                                    }
                                    onClicked: page.serverKeyVisible = !page.serverKeyVisible
                                }
                            }

                            SettingsTextField {
                                id: serverKeyInput
                                objectName: "relayServerKeyInput"
                                placeholderText: qsTr("输入服务器密钥（如 pfk_...）")
                                Accessible.name: qsTr("服务器 KEY")
                                echoMode: page.serverKeyVisible ? TextInput.Normal : TextInput.Password
                                passwordMaskDelay: 0
                                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                                onAccepted: page.saveRelayServer()
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 10

                            Text {
                                id: networkFeedback
                                objectName: "networkFeedback"
                                Layout.fillWidth: true
                                font.pixelSize: 12
                                color: page.muted
                                wrapMode: Text.Wrap
                            }

                            Button {
                                id: clearServerButton
                                objectName: "clearServerConfigButton"
                                implicitHeight: 36
                                leftPadding: 14
                                rightPadding: 14
                                hoverEnabled: true
                                enabled: serverAddressInput.text.trim().length > 0
                                         || serverKeyInput.text.trim().length > 0
                                         || page.savedServerAddress.length > 0
                                         || page.savedServerKey.length > 0
                                text: qsTr("清空")
                                contentItem: Text {
                                    text: clearServerButton.text
                                    color: clearServerButton.enabled ? page.ink : page.muted
                                    font.pixelSize: 13
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 9
                                    color: clearServerButton.down
                                        ? page.activeFill
                                        : (clearServerButton.hovered ? page.hoverFill : "transparent")
                                    border.color: clearServerButton.visualFocus ? page.accent : page.line
                                }
                                onClicked: {
                                    const hadSaved = page.savedServerAddress.length > 0 || page.savedServerKey.length > 0
                                    serverAddressInput.text = ""
                                    serverKeyInput.text = ""
                                    if (hadSaved)
                                        page.saveRelayServer()
                                }
                            }

                            Button {
                                id: saveServerButton
                                objectName: "saveServerConfigButton"
                                readonly property bool dirty: serverAddressInput.text.trim() !== page.savedServerAddress
                                                              || serverKeyInput.text.trim() !== page.savedServerKey
                                readonly property color fill: !enabled ? page.well
                                    : down ? Qt.darker(page.accent, 1.15)
                                    : hovered ? Qt.lighter(page.accent, 1.08)
                                    : page.accent
                                implicitHeight: 36
                                leftPadding: 20
                                rightPadding: 20
                                hoverEnabled: true
                                enabled: dirty || (serverAddressInput.text.trim().length > 0 && !page.relayOnline)
                                text: qsTr("保存")
                                contentItem: Text {
                                    text: saveServerButton.text
                                    color: saveServerButton.enabled ? page.contrastingInk(saveServerButton.fill) : page.muted
                                    font.weight: Font.DemiBold
                                    font.pixelSize: 13
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 9
                                    color: saveServerButton.fill
                                    border.color: saveServerButton.visualFocus ? page.accent : page.line
                                }
                                onClicked: page.saveRelayServer()
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }
                }

                Loader {
                    objectName: "settingsPanel-agent"
                    active: page.showAgentTab && page.currentTab === "agent"
                    visible: active
                    Layout.fillWidth: true
                    sourceComponent: AgentSettingsPanel { theme: page; backend: page.backend }
                }

                // “系统服务” Tab 内容（Windows SYSTEM 后台被控服务）
                ColumnLayout {
                    objectName: "settingsPanel-service"
                    visible: page.showServiceTab && page.currentTab === "service"
                    Layout.fillWidth: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("系统服务")
                            color: page.ink
                            font.pixelSize: 22
                            font.weight: Font.DemiBold
                        }

                        Rectangle {
                            id: serviceStatusBadge
                            objectName: "serviceStatusBadge"
                            readonly property color tone: page.serviceManaged ? page.success : page.muted
                            implicitWidth: serviceStatusRow.implicitWidth + 20
                            implicitHeight: 26
                            radius: 13
                            color: Qt.alpha(tone, 0.12)

                            RowLayout {
                                id: serviceStatusRow
                                anchors.centerIn: parent
                                spacing: 6

                                Rectangle {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: 6
                                    implicitHeight: 6
                                    radius: 3
                                    color: serviceStatusBadge.tone
                                }

                                Text {
                                    objectName: "serviceStatusText"
                                    text: page.serviceManaged
                                        ? qsTr("系统服务运行中")
                                        : (page.serviceInstallState === "stopped"
                                            ? qsTr("系统服务已停止")
                                            : qsTr("当前为普通用户模式"))
                                    color: serviceStatusBadge.tone
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.topMargin: 18
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.bottomMargin: 22
                        spacing: 16

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("后台被控与管理员权限控制")
                                color: page.ink
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("默认普通用户模式下，受 Windows 用户界面特权隔离（UIPI）限制，远端无法操作管理员权限窗口（如任务管理器、安装程序、管理员终端）、UAC 授权弹窗及系统锁屏界面。安装并启用 Windows SYSTEM 后台服务后，即使主窗口最小化到托盘或完全退出，也能在全桌面及锁屏场景下保持完整键鼠控制与远程自动解锁，且本机控制码与配对码保持不变。")
                                color: page.muted
                                font.pixelSize: 13
                                lineHeight: 1.35
                                wrapMode: Text.Wrap
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 10

                            Text {
                                id: serviceActionFeedback
                                objectName: "serviceActionFeedback"
                                Layout.fillWidth: true
                                text: page.serviceMessage
                                font.pixelSize: 12
                                color: page.serviceMessage.indexOf("失败") >= 0 || page.serviceMessage.indexOf("未成功") >= 0
                                    ? page.warning
                                    : (page.serviceMessage.indexOf("完成") >= 0 ? page.success : page.muted)
                                wrapMode: Text.Wrap
                            }

                            Button {
                                id: uninstallServiceButton
                                objectName: "uninstallServiceButton"
                                visible: page.serviceManaged
                                         || page.serviceInstallState === "stopped"
                                         || page.serviceInstallState === "running"
                                enabled: !page.serviceBusy
                                implicitHeight: 36
                                leftPadding: 14
                                rightPadding: 14
                                hoverEnabled: true
                                text: qsTr("卸载服务")
                                contentItem: Text {
                                    text: uninstallServiceButton.text
                                    color: uninstallServiceButton.enabled ? page.ink : page.muted
                                    font.pixelSize: 13
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 9
                                    color: !uninstallServiceButton.enabled
                                        ? page.well
                                        : (uninstallServiceButton.down
                                            ? page.activeFill
                                            : (uninstallServiceButton.hovered ? page.hoverFill : "transparent"))
                                    border.color: uninstallServiceButton.visualFocus ? page.accent : page.line
                                }
                                onClicked: {
                                    if (typeof page.backend.uninstallSystemService === "function")
                                        page.backend.uninstallSystemService()
                                }
                            }

                            Button {
                                id: primaryServiceActionButton
                                objectName: "primaryServiceActionButton"
                                readonly property bool isStopAction: page.serviceManaged
                                readonly property color fill: !enabled
                                    ? page.well
                                    : (isStopAction
                                        ? (down ? page.activeFill : (hovered ? page.hoverFill : page.panel))
                                        : (down ? Qt.darker(page.accent, 1.15) : (hovered ? Qt.lighter(page.accent, 1.08) : page.accent)))
                                enabled: !page.serviceBusy
                                implicitHeight: 36
                                leftPadding: 18
                                rightPadding: 18
                                hoverEnabled: true
                                text: page.serviceBusy
                                    ? qsTr("处理中…")
                                    : (page.serviceManaged
                                        ? qsTr("停止服务")
                                        : (page.serviceInstallState === "stopped"
                                            ? qsTr("启动服务")
                                            : qsTr("安装并启用服务")))
                                contentItem: Text {
                                    text: primaryServiceActionButton.text
                                    color: !primaryServiceActionButton.enabled
                                        ? page.muted
                                        : (primaryServiceActionButton.isStopAction
                                            ? page.ink
                                            : page.contrastingInk(primaryServiceActionButton.fill))
                                    font.weight: Font.DemiBold
                                    font.pixelSize: 13
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 9
                                    color: primaryServiceActionButton.fill
                                    border.color: primaryServiceActionButton.visualFocus ? page.accent : page.line
                                }
                                onClicked: {
                                    if (page.serviceManaged) {
                                        if (typeof page.backend.stopSystemService === "function")
                                            page.backend.stopSystemService()
                                    } else if (page.serviceInstallState === "stopped") {
                                        if (typeof page.backend.startSystemService === "function")
                                            page.backend.startSystemService()
                                    } else {
                                        if (typeof page.backend.installAndStartService === "function")
                                            page.backend.installAndStartService()
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }
                }

                // “关于” Tab 内容
                ColumnLayout {
                    objectName: "settingsPanel-about"
                    visible: page.currentTab === "about"
                    Layout.fillWidth: true
                    spacing: 0

                    Text {
                        text: qsTr("关于")
                        color: page.ink
                        font.pixelSize: 22
                        font.weight: Font.DemiBold
                    }

                    Rectangle {
                        Layout.topMargin: 18
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    // 软件信息卡片
                    Rectangle {
                        Layout.topMargin: 20
                        Layout.fillWidth: true
                        implicitHeight: aboutInfoColumn.implicitHeight + 36
                        radius: 14
                        color: page.panel
                        border.color: page.line

                        ColumnLayout {
                            id: aboutInfoColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 18
                            spacing: 14

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 14

                                Image {
                                    source: "qrc:/icons/ios_icon_1024.png"
                                    sourceSize.width: 96
                                    sourceSize.height: 96
                                    Layout.preferredWidth: 48
                                    Layout.preferredHeight: 48
                                    fillMode: Image.PreserveAspectFit
                                    smooth: true
                                    mipmap: true
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 5

                                    RowLayout {
                                        spacing: 8

                                        Text {
                                            objectName: "aboutAppName"
                                            text: "playfast"
                                            color: page.ink
                                            font.pixelSize: 18
                                            font.weight: Font.DemiBold
                                        }

                                        Rectangle {
                                            implicitWidth: versionBadgeText.implicitWidth + 14
                                            implicitHeight: 22
                                            radius: 11
                                            color: Qt.alpha(page.accent, page.darkMode ? 0.18 : 0.14)

                                            Text {
                                                id: versionBadgeText
                                                objectName: "aboutVersionBadge"
                                                anchors.centerIn: parent
                                                text: "v" + page.appVersion
                                                color: page.darkMode ? page.ink : page.accent
                                                font.pixelSize: 12
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        text: qsTr("追求低延迟与高画质的跨厂商硬件编解码远程桌面客户端")
                                        color: page.muted
                                        font.pixelSize: 13
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                height: 1
                                color: page.line
                            }

                            GridLayout {
                                Layout.fillWidth: true
                                columns: contentColumn.width >= 500 ? 2 : 1
                                columnSpacing: 20
                                rowSpacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: qsTr("核心版本"); color: page.muted; font.pixelSize: 13 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: "v" + page.appVersion
                                        color: page.ink
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        elide: Text.ElideRight
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: qsTr("界面框架"); color: page.muted; font.pixelSize: 13 }
                                    Text {
                                        objectName: "aboutQtVersion"
                                        Layout.fillWidth: true
                                        text: page.qtVersionText.length ? ("Qt " + page.qtVersionText + qsTr("（动态链接）")) : qsTr("Qt 6（动态链接）")
                                        color: page.ink
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        elide: Text.ElideRight
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: qsTr("视频管线"); color: page.muted; font.pixelSize: 13 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: qsTr("全显存硬件编解码（AV1 / HEVC / H.264）")
                                        color: page.ink
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        elide: Text.ElideRight
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: qsTr("安全传输"); color: page.muted; font.pixelSize: 13 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: qsTr("QUIC TLS 1.3 · SPAKE2 · AES-256-GCM")
                                        color: page.ink
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }
                    }

                    // 检查更新与手动一键升级区（纯手动模式：不后台静默轮询，升级/取消自动清理全部临时文件）
                    ColumnLayout {
                        Layout.topMargin: 22
                        Layout.bottomMargin: 20
                        Layout.fillWidth: true
                        spacing: 12

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4

                                Text {
                                    text: qsTr("版本更新")
                                    color: page.ink
                                    font.pixelSize: 15
                                    font.weight: Font.DemiBold
                                }

                                Text {
                                    objectName: "aboutUpdateStatus"
                                    Layout.fillWidth: true
                                    text: page.updateStatusText.length
                                        ? page.updateStatusText
                                        : qsTr("当前版本 v%1").arg(page.appVersion)
                                    color: page.updateError
                                        ? page.warning
                                        : (page.updateAvailable
                                           ? page.accent
                                           : (page.updateStatusText.indexOf("最新") >= 0 ? page.success : page.muted))
                                    font.pixelSize: 13
                                    wrapMode: Text.Wrap
                                }
                            }

                            RowLayout {
                                spacing: 8

                                Button {
                                    id: applyUpdateButton
                                    objectName: "applyUpdateButton"
                                    visible: page.updateAvailable && !page.updateDownloading
                                    implicitHeight: 36
                                    leftPadding: 16
                                    rightPadding: 16
                                    hoverEnabled: true
                                    enabled: !page.updateChecking && !page.updateDownloading
                                    text: page.updateAvailableVersion.length
                                        ? qsTr("立即更新 v%1").arg(page.updateAvailableVersion)
                                        : qsTr("立即更新")
                                    contentItem: Text {
                                        text: applyUpdateButton.text
                                        color: page.contrastingInk(page.accent)
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 9
                                        color: applyUpdateButton.down
                                            ? Qt.darker(page.accent, 1.15)
                                            : (applyUpdateButton.hovered ? Qt.lighter(page.accent, 1.08) : page.accent)
                                    }
                                    onClicked: {
                                        if (page.backend && typeof page.backend.startUpdate === "function")
                                            page.backend.startUpdate()
                                    }
                                }

                                Button {
                                    id: cancelUpdateButton
                                    objectName: "cancelUpdateButton"
                                    visible: page.updateDownloading
                                    implicitHeight: 36
                                    leftPadding: 16
                                    rightPadding: 16
                                    hoverEnabled: true
                                    text: qsTr("取消")
                                    contentItem: Text {
                                        text: cancelUpdateButton.text
                                        color: page.ink
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 9
                                        color: cancelUpdateButton.down
                                            ? page.activeFill
                                            : (cancelUpdateButton.hovered ? page.hoverFill : page.panel)
                                        border.color: cancelUpdateButton.visualFocus ? page.accent : page.line
                                    }
                                    onClicked: {
                                        if (page.backend && typeof page.backend.cancelUpdate === "function")
                                            page.backend.cancelUpdate()
                                    }
                                }

                                Button {
                                    id: checkUpdateButton
                                    objectName: "checkUpdateButton"
                                    visible: !page.updateDownloading
                                    implicitHeight: 36
                                    leftPadding: 16
                                    rightPadding: 16
                                    hoverEnabled: true
                                    enabled: !page.updateChecking
                                    text: page.updateChecking
                                        ? qsTr("检查中…")
                                        : (page.updateAvailable ? qsTr("重新检查") : qsTr("检查更新"))
                                    contentItem: Text {
                                        text: checkUpdateButton.text
                                        color: checkUpdateButton.enabled ? page.ink : page.muted
                                        font.pixelSize: 13
                                        font.weight: Font.Medium
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 9
                                        color: !checkUpdateButton.enabled
                                            ? page.well
                                            : (checkUpdateButton.down ? page.activeFill : (checkUpdateButton.hovered ? page.hoverFill : page.panel))
                                        border.color: checkUpdateButton.visualFocus ? page.accent : page.line
                                    }
                                    onClicked: {
                                        if (page.backend && typeof page.backend.checkForUpdates === "function")
                                            page.backend.checkForUpdates()
                                    }
                                }
                            }
                        }

                        // 下载与解压进度条
                        Rectangle {
                            id: updateProgressTrack
                            objectName: "updateProgressBar"
                            visible: page.updateDownloading
                            Layout.fillWidth: true
                            height: 6
                            radius: 3
                            color: page.well

                            Rectangle {
                                width: Math.max(6, Math.round(parent.width * Math.max(0, Math.min(1, page.updateProgress))))
                                height: parent.height
                                radius: 3
                                color: page.accent
                                Behavior on width { NumberAnimation { duration: 100; easing.type: Easing.OutCubic } }
                            }
                        }

                        // 下载源快捷切换（与 AI 助手数据包共用同一源配置）
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            visible: Boolean(page.pkgs && page.pkgs.sourcePresets && page.pkgs.sourcePresets.length > 0)

                            Text {
                                height: 26
                                text: qsTr("下载源：")
                                color: page.muted
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                            }

                            Repeater {
                                model: page.pkgs ? page.pkgs.sourcePresets : []
                                delegate: Rectangle {
                                    id: aboutSrcChip
                                    required property var modelData
                                    readonly property bool selected: Boolean(page.pkgs && page.pkgs.sourceId === modelData.id)
                                    objectName: "aboutSource-" + modelData.id
                                    implicitHeight: 26
                                    implicitWidth: aboutSrcLbl.implicitWidth + 18
                                    radius: 13
                                    color: selected
                                        ? Qt.rgba(page.accent.r, page.accent.g, page.accent.b, page.darkMode ? 0.22 : 0.12)
                                        : page.panel
                                    border.width: 1
                                    border.color: selected ? page.accent : page.line

                                    Text {
                                        id: aboutSrcLbl
                                        anchors.centerIn: parent
                                        text: aboutSrcChip.modelData.label
                                        color: aboutSrcChip.selected ? page.accent : page.ink
                                        font.pixelSize: 12
                                        font.weight: aboutSrcChip.selected ? Font.DemiBold : Font.Normal
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        enabled: !page.updateChecking && !page.updateDownloading
                                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                        onClicked: {
                                            if (!page.pkgs) return
                                            const custom = aboutCustomUrlInput ? aboutCustomUrlInput.text : page.pkgs.customSourceUrl
                                            page.pkgs.setDownloadSource(aboutSrcChip.modelData.id, custom)
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            visible: Boolean(page.pkgs && page.pkgs.sourceId === "custom")

                            TextField {
                                id: aboutCustomUrlInput
                                objectName: "aboutCustomSourceInput"
                                Layout.fillWidth: true
                                implicitHeight: 34
                                font.pixelSize: 12
                                color: page.ink
                                placeholderTextColor: page.muted
                                placeholderText: qsTr("https://mirror.example.com/playfast/releases/latest/")
                                text: page.pkgs ? page.pkgs.customSourceUrl : ""
                                enabled: !page.updateChecking && !page.updateDownloading
                                ContextMenu.menu: AppTextContextMenu {
                                    targetField: aboutCustomUrlInput
                                    darkMode: page.darkMode
                                }
                                background: Rectangle {
                                    radius: 8
                                    color: page.inset
                                    border.width: 1
                                    border.color: aboutCustomUrlInput.activeFocus ? page.accent : page.line
                                }
                                onEditingFinished: {
                                    if (page.pkgs) page.pkgs.setDownloadSource("custom", text)
                                }
                            }

                            Button {
                                id: saveAboutCustomBtn
                                objectName: "aboutSaveCustomSourceBtn"
                                implicitHeight: 34
                                leftPadding: 14
                                rightPadding: 14
                                hoverEnabled: true
                                enabled: !page.updateChecking && !page.updateDownloading
                                text: qsTr("应用源")
                                contentItem: Text {
                                    text: saveAboutCustomBtn.text
                                    color: saveAboutCustomBtn.enabled ? page.ink : page.muted
                                    font.pixelSize: 12
                                    font.weight: Font.Medium
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 8
                                    color: saveAboutCustomBtn.down
                                        ? page.activeFill
                                        : (saveAboutCustomBtn.hovered ? page.hoverFill : page.panel)
                                    border.color: page.line
                                }
                                onClicked: {
                                    if (page.pkgs) page.pkgs.setDownloadSource("custom", aboutCustomUrlInput.text)
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: page.line
                    }

                    // Qt LGPL License 声明区
                    ColumnLayout {
                        Layout.topMargin: 20
                        Layout.bottomMargin: 20
                        Layout.fillWidth: true
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4

                            Text {
                                text: qsTr("Qt 开源许可（LGPL v3）")
                                color: page.ink
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("本软件桌面端界面以动态链接方式使用 Qt 6 开源组件，遵循 GNU Lesser General Public License v3.0 协议。")
                                color: page.muted
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                            }
                        }

                        Rectangle {
                            objectName: "qtLicenseBox"
                            Layout.fillWidth: true
                            implicitHeight: licenseBoxColumn.implicitHeight + 28
                            radius: 12
                            color: page.panel
                            border.color: page.line

                            ColumnLayout {
                                id: licenseBoxColumn
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 14
                                spacing: 8

                                Text {
                                    Layout.fillWidth: true
                                    text: "Qt " + (page.qtVersionText.length ? page.qtVersionText : "6") + " — Copyright (C) The Qt Company Ltd. and other contributors."
                                    color: page.ink
                                    font.pixelSize: 13
                                    font.weight: Font.Medium
                                    wrapMode: Text.Wrap
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("使用模块：Qt6Core、Qt6Gui、Qt6Network、Qt6Qml、Qt6Quick、Qt6QuickControls2（均为动态链接库）。")
                                    color: page.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("根据 LGPL-3.0 许可条款，你拥有替换本软件同目录下兼容版本 Qt 动态链接库的权利，并可从 Qt 官方获取对应版本的完整 Qt 源代码。")
                                    color: page.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }

                                Text {
                                    objectName: "qtLicenseDetailsText"
                                    visible: page.qtLicenseExpanded
                                    Layout.fillWidth: true
                                    Layout.topMargin: 4
                                    text: "GNU LESSER GENERAL PUBLIC LICENSE\n"
                                        + "Version 3, 29 June 2007\n\n"
                                        + "This application uses the Qt framework under the terms of the GNU Lesser General Public License version 3 (LGPL-3.0) as published by the Free Software Foundation.\n\n"
                                        + "Qt is dynamically linked to this application so that users may relink or replace the Qt shared libraries with compatible modified versions, in accordance with Section 4(d) of the LGPL-3.0.\n\n"
                                        + "The Qt libraries are distributed in the hope that they will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for more details."
                                    color: page.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.topMargin: 4
                                    spacing: 14

                                    AbstractButton {
                                        id: toggleLicenseBtn
                                        objectName: "toggleQtLicenseDetails"
                                        padding: 0
                                        hoverEnabled: true
                                        contentItem: Text {
                                            text: page.qtLicenseExpanded ? qsTr("收起许可详情") : qsTr("展开许可详情")
                                            color: page.accent
                                            font.pixelSize: 12
                                            font.weight: Font.Medium
                                            font.underline: toggleLicenseBtn.hovered
                                        }
                                        background: Item {}
                                        onClicked: page.qtLicenseExpanded = !page.qtLicenseExpanded
                                    }

                                    AbstractButton {
                                        id: lgplLinkBtn
                                        objectName: "openLgplLink"
                                        padding: 0
                                        hoverEnabled: true
                                        contentItem: Text {
                                            text: qsTr("LGPL-3.0 协议全文")
                                            color: page.accent
                                            font.pixelSize: 12
                                            font.weight: Font.Medium
                                            font.underline: lgplLinkBtn.hovered
                                        }
                                        background: Item {}
                                        onClicked: {
                                            if (typeof page.backend.openExternalUrl === "function")
                                                page.backend.openExternalUrl("https://www.gnu.org/licenses/lgpl-3.0.html")
                                        }
                                    }

                                    AbstractButton {
                                        id: qtSourceLinkBtn
                                        objectName: "openQtLicenseLink"
                                        padding: 0
                                        hoverEnabled: true
                                        contentItem: Text {
                                            text: qsTr("Qt 官方许可与源码")
                                            color: page.accent
                                            font.pixelSize: 12
                                            font.weight: Font.Medium
                                            font.underline: qtSourceLinkBtn.hovered
                                        }
                                        background: Item {}
                                        onClicked: {
                                            if (typeof page.backend.openExternalUrl === "function")
                                                page.backend.openExternalUrl("https://www.qt.io/licensing/")
                                        }
                                    }

                                    Item { Layout.fillWidth: true }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
