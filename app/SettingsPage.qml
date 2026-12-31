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
    readonly property bool updateChecking: Boolean(backend && backend.updateCheckBusy)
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
                                text: qsTr("默认普通用户模式下，受 Windows 用户界面特权隔离（UIPI）限制，远端无法操作管理员权限窗口（如任务管理器、安装程序、管理员终端）、UAC 授权弹窗及系统锁屏界面。安装并启用 Windows SYSTEM 后台服务后，即使主窗口最小化到托盘或完全退出，也能在全桌面及锁屏场景下保持完整键鼠控制，且本机控制码与配对码保持不变。")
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

                    // 检查更新行
                    RowLayout {
                        Layout.topMargin: 22
                        Layout.bottomMargin: 20
                        Layout.fillWidth: true
                        spacing: 16

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4

                            Text {
                                text: qsTr("检查更新")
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
                                color: page.updateStatusText.indexOf("最新") >= 0 ? page.success : page.muted
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                            }
                        }

                        Button {
                            id: checkUpdateButton
                            objectName: "checkUpdateButton"
                            implicitHeight: 36
                            leftPadding: 16
                            rightPadding: 16
                            hoverEnabled: true
                            enabled: !page.updateChecking
                            text: page.updateChecking ? qsTr("检查中…") : qsTr("检查更新")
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
                                if (typeof page.backend.checkForUpdates === "function")
                                    page.backend.checkForUpdates()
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
