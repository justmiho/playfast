pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

FocusScope {
    id: root
    objectName: "settingsPage"

    required property var backend
    required property bool darkMode
    property color accent: "#3B8CFF"
    property string currentTab: "display"
    property bool showWallpaper: true
    property Item externalBackdrop: null
    property real topBarOffset: 0

    readonly property alias backButtonItem: backBtn

    signal backRequested()
    signal requestServerAuth(string mode)

    function focusServerAddressInput() {
        currentTab = "network"
        Qt.callLater(() => serverAddrField.forceInputFocus())
    }

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property Item activeBackdrop: externalBackdrop ? externalBackdrop : localWallpaper
    readonly property var pkgs: backend && backend.packages ? backend.packages : null
    readonly property var activeAgent: backend
        ? (backend.localAgent !== undefined && backend.localAgent !== null ? backend.localAgent : backend.agent)
        : null

    property string serverErrorText: ""
    property bool qtLicenseExpanded: false
    property string deleteAccountLocalError: ""
    property bool pendingDeleteAccount: false
    property bool unsavedAiDialogOpened: false
    property string pendingLeaveTarget: ""

    readonly property string configuredServerAddr: backend && backend.serverAddress ? String(backend.serverAddress).trim() : ""
    readonly property bool hasServerConfig: Boolean(backend && backend.hasServerConfig) || configuredServerAddr.length > 0
    readonly property bool serverLoggedIn: Boolean(backend && backend.serverLoggedIn)
    readonly property string serverUsername: backend && backend.serverUsername ? String(backend.serverUsername) : ""
    readonly property string serverRole: backend && backend.serverRole ? String(backend.serverRole) : ""
    readonly property bool serverAuthBusy: Boolean(backend && backend.serverAuthBusy)
    readonly property string serverAuthError: backend && backend.serverAuthError ? String(backend.serverAuthError) : ""

    readonly property var navTabs: {
        const list = [
            { id: "display", icon: "monitor", title: qsTr("显示") },
            { id: "control", icon: "kbd",     title: qsTr("控制与快捷键") },
            { id: "network", icon: "globe",   title: qsTr("网络") },
            { id: "agent",   icon: "spark",   title: qsTr("AI 助手") }
        ]
        if (!backend || backend.serviceSupported !== false)
            list.push({ id: "service", icon: "shield", title: qsTr("系统服务") })
        list.push({ id: "about", icon: "info", title: qsTr("关于") })
        return list
    }

    readonly property string currentTabTitle: {
        for (let i = 0; i < navTabs.length; ++i) {
            if (navTabs[i].id === currentTab)
                return navTabs[i].title
        }
        return qsTr("显示")
    }

    function cleanSourceLabel(preset) {
        const id = String(preset.id || "")
        if (id === "github") return "GitHub"
        if (id === "ghfast") return qsTr("ghfast 镜像")
        if (id === "ghproxy" || id === "gh-proxy") return qsTr("gh-proxy 镜像")
        if (id === "custom") return qsTr("自定义")
        return String(preset.label || id)
    }

    onConfiguredServerAddrChanged: {
        if (!serverAddrField.inputActiveFocus)
            serverAddrField.text = configuredServerAddr
    }

    onServerLoggedInChanged: {
        if (!serverLoggedIn && pendingDeleteAccount) {
            pendingDeleteAccount = false
            deleteServerAccountDialog.opened = false
        }
    }

    onCurrentTabChanged: {
        contentScroll.contentY = 0
        paneRiseAnim.restart()
    }

    Component.onCompleted: {
        serverAddrField.text = configuredServerAddr
    }

    Keys.onEscapePressed: (event) => {
        if (root.unsavedAiDialogOpened) {
            root.unsavedAiDialogOpened = false
            root.pendingLeaveTarget = ""
            event.accepted = true
            return
        }
        if (deleteServerAccountDialog.opened) {
            deleteServerAccountDialog.close()
            event.accepted = true
            return
        }
        event.accepted = true
        root.requestLeaveOrSwitchTab("__back__")
    }

    function requestLeaveOrSwitchTab(target) {
        if (root.currentTab === "agent" && aiSettingsPanel.hasUnsavedChanges && target !== "agent") {
            root.pendingLeaveTarget = target
            root.unsavedAiDialogOpened = true
            return
        }
        if (target === "__back__")
            root.backRequested()
        else if (target.length > 0)
            root.currentTab = target
    }

    PfWallpaper {
        id: localWallpaper
        visible: root.showWallpaper
        anchors.fill: parent
        darkMode: root.darkMode
    }

    // ═════════════════════════════════════════════════════════════
    // Left Floating Glass Settings Nav (.glass.side.snav: 276px)
    // ═════════════════════════════════════════════════════════════
    Item {
        id: sidebar
        objectName: "settingsSidebar"
        x: 12
        y: root.topBarOffset + 12
        width: 276
        height: Math.max(200, root.height - y - 12)
        z: 3

        PfGlass {
            anchors.fill: parent
            darkMode: root.darkMode
            mode: "backdrop"
            backdropSource: root.activeBackdrop
            glassRadius: theme.rGlass
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.topMargin: 16
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            anchors.bottomMargin: 14
            spacing: 2

            // Header: < 设置
            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 2
                Layout.rightMargin: 8
                Layout.bottomMargin: 12
                spacing: 4

                PfIconButton {
                    id: backBtn
                    objectName: "settingsBackButton"
                    property bool hitTestInteractive: true
                    darkMode: root.darkMode
                    size: "sm"
                    iconSize: 18
                    glyph: "back"
                    tooltipText: qsTr("返回首页")
                    onClicked: root.requestLeaveOrSwitchTab("__back__")
                }

                Text {
                    text: qsTr("设置")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 17
                    font.weight: Font.Bold
                }
            }

            Repeater {
                model: root.navTabs
                delegate: Item {
                    id: navItem
                    required property var modelData
                    readonly property bool selected: root.currentTab === modelData.id

                    objectName: "settingsTab-" + modelData.id
                    Layout.fillWidth: true
                    implicitHeight: 40

                    PfGlass {
                        visible: navItem.selected
                        anchors.fill: parent
                        darkMode: root.darkMode
                        mode: "overlay"
                        strong: true
                        glassRadius: 15
                        shadowStrength: 0.32
                    }

                    Rectangle {
                        visible: !navItem.selected && navHover.hovered
                        anchors.fill: parent
                        radius: 15
                        color: theme.g2
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 11

                        Item {
                            width: 22
                            height: 22
                            HomeIcon {
                                anchors.centerIn: parent
                                width: 18
                                height: 18
                                glyph: navItem.modelData.icon
                                ink: navItem.selected ? theme.accent : theme.muted
                            }
                        }

                        Text {
                            text: navItem.modelData.title
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: navItem.selected ? Font.DemiBold : Font.Medium
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }

                    HoverHandler {
                        id: navHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.requestLeaveOrSwitchTab(navItem.modelData.id)
                    }
                }
            }

            Item { Layout.fillHeight: true }

            Text {
                text: "Playfast v" + (root.backend && root.backend.coreVersion ? String(root.backend.coreVersion) : "0.1.0")
                    + " · " + ((root.backend && root.backend.installedBuild) ? qsTr("安装版") : qsTr("便携版"))
                color: theme.faint
                font.family: theme.uiFont
                font.pixelSize: 12
                font.features: ({ "tnum": 1 })
                Layout.leftMargin: 10
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Right Scrollable Settings Content (.set)
    // ═════════════════════════════════════════════════════════════
    Flickable {
        id: contentScroll
        objectName: "settingsContentScroll"
        anchors.left: sidebar.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: root.topBarOffset
        anchors.bottom: parent.bottom
        contentWidth: width
        contentHeight: setOuterCol.implicitHeight + 92
        boundsBehavior: Flickable.StopAtBounds
        flickDeceleration: 2800
        clip: true

        property real riseOffset: 0
        ParallelAnimation {
            id: paneRiseAnim
            NumberAnimation { target: setOuterCol; property: "opacity"; from: 0.4; to: 1.0; duration: 200; easing.type: Easing.OutCubic }
            NumberAnimation { target: contentScroll; property: "riseOffset"; from: 6; to: 0; duration: 220; easing.type: Easing.OutCubic }
        }

        ColumnLayout {
            id: setOuterCol
            x: 28
            y: (root.topBarOffset > 0 ? 24 : 52) + contentScroll.riseOffset
            width: Math.min(760, Math.max(320, contentScroll.width - 64))
            spacing: 0

            // Page Title + Contextual Status Chip (.set-h)
            RowLayout {
                Layout.fillWidth: true
                Layout.bottomMargin: 18
                spacing: 12

                Text {
                    text: root.currentTabTitle
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: theme.sizePageTitle
                    font.weight: Font.Bold
                }

                // Network badge
                PfChip {
                    id: networkStatusBadge
                    objectName: "networkRelayStatusBadge"
                    visible: root.currentTab === "network"
                    darkMode: root.darkMode
                    showDot: true
                    variant: !root.hasServerConfig ? "warn" : (root.serverLoggedIn ? "ok" : "neutral")
                    text: !root.hasServerConfig
                        ? qsTr("未填写")
                        : (root.serverLoggedIn ? qsTr("已登录") : qsTr("未登录"))

                    // Backing status text objectName for programmatic state inspection
                    Text {
                        objectName: "networkRelayStatusText"
                        visible: false
                        text: !root.hasServerConfig
                            ? qsTr("未填写")
                            : (root.serverLoggedIn ? (qsTr("已登录 · ") + root.serverUsername) : qsTr("未登录"))
                    }
                }

                // AI badge
                PfChip {
                    visible: root.currentTab === "agent"
                    darkMode: root.darkMode
                    showDot: true
                    variant: Boolean(root.activeAgent && root.activeAgent.connected) ? "ok" : "neutral"
                    text: Boolean(root.activeAgent && root.activeAgent.connected) ? qsTr("已连接") : qsTr("待机")
                }

                // Service badge
                PfChip {
                    id: svcStatusBadge
                    objectName: "serviceStatusBadge"
                    visible: root.currentTab === "service"
                    darkMode: root.darkMode
                    showDot: true
                    variant: Boolean(root.backend && root.backend.serviceManaged) ? "ok" : "neutral"
                    text: Boolean(root.backend && root.backend.serviceManaged)
                        ? qsTr("运行中")
                        : ((root.backend && root.backend.serviceInstallState === "stopped") ? qsTr("已停止") : qsTr("未启用"))

                    Text {
                        objectName: "serviceStatusText"
                        visible: false
                        text: svcStatusBadge.text
                    }
                }

                Item { Layout.fillWidth: true }

                // AI 助手顶栏平级靠右状态提示与「保存」按钮（无修改置灰、有修改变亮）
                Text {
                    visible: root.currentTab === "agent"
                        && !aiSettingsPanel.isSaving
                        && aiSettingsPanel.activeSaveNoticeText.length > 0
                    text: aiSettingsPanel.activeSaveNoticeText
                    color: aiSettingsPanel.activeSaveNoticeIsError ? theme.err : theme.ok
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                    Layout.maximumWidth: 280
                }

                PfButton {
                    id: topAiSaveBtn
                    objectName: "settingsTopAiSaveButton"
                    visible: root.currentTab === "agent"
                    darkMode: root.darkMode
                    kind: "cta"
                    size: "sm"
                    busy: aiSettingsPanel.isSaving
                    enabled: aiSettingsPanel.hasUnsavedChanges && !aiSettingsPanel.isSaving
                    text: aiSettingsPanel.isSaving ? qsTr("保存中…") : qsTr("保存")
                    onClicked: aiSettingsPanel.submitSave()
                }
            }

            // Reusable settings card & group header
            component SettingsGroupTitle: Text {
                Layout.fillWidth: true
                Layout.leftMargin: 6
                Layout.topMargin: 6
                Layout.bottomMargin: 8
                color: theme.faint
                font.family: theme.uiFont
                font.pixelSize: 12
                font.weight: Font.DemiBold
                font.letterSpacing: 0.7
            }

            component SettingsCard: Item {
                default property alias rows: cardCol.data
                Layout.fillWidth: true
                Layout.bottomMargin: 14
                implicitHeight: cardCol.implicitHeight + 12

                PfGlass {
                    anchors.fill: parent
                    darkMode: root.darkMode
                    mode: "backdrop"
                    backdropSource: root.activeBackdrop
                    glassRadius: theme.rSc
                }

                ColumnLayout {
                    id: cardCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.topMargin: 6
                    anchors.bottomMargin: 6
                    anchors.leftMargin: 20
                    anchors.rightMargin: 20
                    spacing: 0
                }
            }

            component SettingsSwitchRow: RowLayout {
                id: swRow
                required property string titleText
                property string descText: ""
                property string toggleName: ""
                property bool checked: false
                property bool switchEnabled: true
                signal toggled(bool value)

                Layout.fillWidth: true
                Layout.topMargin: 14
                Layout.bottomMargin: 14
                spacing: 18
                opacity: switchEnabled ? 1.0 : 0.45

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3

                    Text {
                        text: swRow.titleText
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }

                    Text {
                        visible: swRow.descText.length > 0
                        text: swRow.descText
                        color: theme.muted
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        lineHeight: 1.45
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                }

                PfSwitch {
                    objectName: swRow.toggleName
                    darkMode: root.darkMode
                    enabled: swRow.switchEnabled
                    checked: swRow.checked
                    accessibleLabel: swRow.titleText
                    onToggled: val => swRow.toggled(val)
                }
            }

            // ─────────────────────────────────────────────────────
            // TAB 1: 显示 (SET.display)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                objectName: "settingsPanel-display"
                visible: root.currentTab === "display"
                Layout.fillWidth: true
                spacing: 0

                SettingsCard {
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        spacing: 18

                        Text {
                            text: qsTr("颜色模式")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                        }

                        RowLayout {
                            spacing: 12

                            ThemePreviewCard {
                                mode: "system"
                                labelText: qsTr("跟随系统")
                            }
                            ThemePreviewCard {
                                mode: "light"
                                labelText: qsTr("浅色")
                            }
                            ThemePreviewCard {
                                mode: "dark"
                                labelText: qsTr("深色")
                            }
                        }
                    }
                }

                SettingsGroupTitle { text: qsTr("远程画面") }

                SettingsCard {
                    // 默认分辨率
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        spacing: 12

                        Text {
                            text: qsTr("默认分辨率")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        PfOptionGroup {
                            Layout.fillWidth: true
                            darkMode: root.darkMode
                            currentValue: root.backend && root.backend.defaultResolutionMode
                                ? String(root.backend.defaultResolutionMode)
                                : "native"
                            options: [
                                { value: "match_device", label: qsTr("匹配本设备"), objectName: "settingsResMode-match_device" },
                                { value: "native",    label: qsTr("原生"),       objectName: "settingsResMode-native" },
                                { value: "adaptive",  label: qsTr("自适应窗口"), objectName: "settingsResMode-adaptive" },
                                { value: "cap_2160p", label: qsTr("最高 4K"),    objectName: "settingsResMode-cap_2160p" },
                                { value: "cap_1440p", label: qsTr("最高 2K"),    objectName: "settingsResMode-cap_1440p" },
                                { value: "cap_1080p", label: qsTr("最高 1080p"), objectName: "settingsResMode-cap_1080p" },
                                { value: "cap_720p",  label: qsTr("最高 720p"),  objectName: "settingsResMode-cap_720p" }
                            ]
                            onActivated: val => {
                                if (root.backend)
                                    root.backend.defaultResolutionMode = String(val)
                            }
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.hair }

                    // 默认码率
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        spacing: 12

                        readonly property int curKbps: root.backend && root.backend.defaultBitrateKbps !== undefined
                            ? Number(root.backend.defaultBitrateKbps) : 20000
                        readonly property int curMbps: Math.max(2, Math.min(100, Math.round(curKbps / 1000)))

                        Text {
                            text: qsTr("默认码率")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        PfSegmented {
                            darkMode: root.darkMode
                            currentValue: root.backend && root.backend.defaultBitrateMode
                                ? String(root.backend.defaultBitrateMode)
                                : "auto"
                            options: [
                                { value: "auto",  label: qsTr("自适应"), objectName: "settingsBitrateMode-auto" },
                                { value: "fixed", label: qsTr("固定"),   objectName: "settingsBitrateMode-fixed" }
                            ]
                            onActivated: val => {
                                if (root.backend)
                                    root.backend.defaultBitrateMode = String(val)
                            }
                        }

                        PfOptionGroup {
                            Layout.fillWidth: true
                            darkMode: root.darkMode
                            tabularNums: true
                            currentValue: parent.curKbps
                            options: [
                                { value: 4000,  label: "4 Mbps",  objectName: "settingsBitratePreset-4000" },
                                { value: 8000,  label: "8 Mbps",  objectName: "settingsBitratePreset-8000" },
                                { value: 15000, label: "15 Mbps", objectName: "settingsBitratePreset-15000" },
                                { value: 20000, label: "20 Mbps", objectName: "settingsBitratePreset-20000" },
                                { value: 35000, label: "35 Mbps", objectName: "settingsBitratePreset-35000" },
                                { value: 50000, label: "50 Mbps", objectName: "settingsBitratePreset-50000" }
                            ]
                            onActivated: val => {
                                if (root.backend)
                                    root.backend.defaultBitrateKbps = Number(val)
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            PfSlider {
                                id: bitrateSlider
                                objectName: "settingsBitrateSlider"
                                Layout.fillWidth: true
                                darkMode: root.darkMode
                                from: 2
                                to: 100
                                stepSize: 1
                                value: parent.parent.curMbps
                                onMoved: {
                                    if (root.backend)
                                        root.backend.defaultBitrateKbps = Math.round(bitrateSlider.value) * 1000
                                }
                            }

                            Text {
                                objectName: "settingsBitrateSliderValue"
                                text: parent.parent.curMbps + " Mbps"
                                color: theme.ink
                                font.family: theme.uiFont
                                font.pixelSize: 13
                                font.weight: Font.Bold
                                font.features: ({ "tnum": 1 })
                                horizontalAlignment: Text.AlignRight
                                Layout.minimumWidth: 64
                            }
                        }
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // TAB 2: 控制与快捷键 (SET.control)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                objectName: "settingsPanel-control"
                visible: root.currentTab === "control"
                Layout.fillWidth: true
                spacing: 0

                SettingsGroupTitle { Layout.topMargin: 0; text: qsTr("控制远端时") }

                SettingsCard {
                    SettingsSwitchRow {
                        titleText: qsTr("拦截系统快捷键")
                        descText: qsTr("Win、Alt+Tab、Alt+F4 只发送给远端")
                        toggleName: "toggleGrabSystemKeys"
                        checked: Boolean(!root.backend || root.backend.grabSystemKeysByDefault !== false)
                        onToggled: val => { if (root.backend) root.backend.grabSystemKeysByDefault = val }
                    }
                }

                SettingsGroupTitle { text: qsTr("被远程控制时") }

                SettingsCard {
                    id: hostCtrlCard
                    readonly property bool hostOn: Boolean(!root.backend || root.backend.hostEnabled !== false)
                    readonly property bool inputOn: hostOn && Boolean(!root.backend || root.backend.allowRemoteInput !== false)

                    SettingsSwitchRow {
                        titleText: qsTr("允许远程连接")
                        toggleName: "toggleHostEnabled"
                        checked: hostCtrlCard.hostOn
                        onToggled: val => { if (root.backend) root.backend.hostEnabled = val }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.hair }

                    SettingsSwitchRow {
                        titleText: qsTr("允许控制键盘鼠标")
                        toggleName: "toggleAllowRemoteInput"
                        switchEnabled: hostCtrlCard.hostOn
                        checked: Boolean(!root.backend || root.backend.allowRemoteInput !== false)
                        onToggled: val => { if (root.backend) root.backend.allowRemoteInput = val }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.hair }

                    SettingsSwitchRow {
                        titleText: qsTr("共享系统声音")
                        toggleName: "toggleShareAudio"
                        switchEnabled: hostCtrlCard.hostOn
                        checked: Boolean(!root.backend || root.backend.shareAudio !== false)
                        onToggled: val => { if (root.backend) root.backend.shareAudio = val }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.hair }

                    SettingsSwitchRow {
                        titleText: qsTr("同步剪贴板")
                        toggleName: "toggleShareClipboard"
                        switchEnabled: hostCtrlCard.hostOn
                        checked: Boolean(!root.backend || root.backend.shareClipboard !== false)
                        onToggled: val => { if (root.backend) root.backend.shareClipboard = val }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.hair }

                    SettingsSwitchRow {
                        titleText: qsTr("本地操作时暂停远控")
                        descText: qsTr("本机键鼠活动时暂停 5 秒")
                        toggleName: "toggleLocalInputPreempt"
                        switchEnabled: hostCtrlCard.inputOn
                        checked: Boolean(root.backend && root.backend.localInputPreempt)
                        onToggled: val => { if (root.backend) root.backend.localInputPreempt = val }
                    }
                }

                SettingsGroupTitle { text: qsTr("快捷键") }

                SettingsCard {
                    id: shortcutsSummaryCard
                    objectName: "shortcutsSummaryCard"

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 10
                        Layout.bottomMargin: 10
                        spacing: 10

                        Repeater {
                            model: [
                                { name: qsTr("拦截系统快捷键"), keys: "Ctrl + Alt + G" },
                                { name: qsTr("静音"),           keys: "Ctrl + Alt + M" },
                                { name: qsTr("释放鼠标锁定"),   keys: "Ctrl + Alt + R" },
                                { name: qsTr("全屏"),           keys: "Ctrl + Alt + Enter" },
                                { name: qsTr("下一块显示器"),   keys: "Ctrl + Alt + N" },
                                { name: qsTr("切换到第 1~9 块显示器"), keys: "Ctrl + Alt + 1~9" },
                                { name: qsTr("AI 助手"),        keys: "Ctrl + Alt + A" },
                                { name: qsTr("实时语音"),       keys: "Ctrl + Space" }
                            ]
                            delegate: RowLayout {
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 16

                                Text {
                                    text: modelData.name
                                    color: theme.muted
                                    font.family: theme.uiFont
                                    font.pixelSize: 13
                                    Layout.fillWidth: true
                                }

                                PfKbd {
                                    darkMode: root.darkMode
                                    keysText: modelData.keys
                                }
                            }
                        }
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // TAB 3: 网络 (SET.network)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                objectName: "settingsPanel-network"
                visible: root.currentTab === "network"
                Layout.fillWidth: true
                spacing: 0

                SettingsGroupTitle { Layout.topMargin: 0; text: qsTr("中转服务器") }

                SettingsCard {
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            PfTextField {
                                id: serverAddrField
                                objectName: "relayServerAddressInput"
                                Layout.fillWidth: true
                                darkMode: root.darkMode
                                iconGlyph: "globe"
                                placeholderText: "pf.example.com"
                                error: root.serverErrorText.length > 0
                                onTextEdited: root.serverErrorText = ""
                                onAccepted: saveServerBtn.clicked()
                            }

                            PfButton {
                                id: saveServerBtn
                                objectName: "saveRelayServerButton"
                                darkMode: root.darkMode
                                kind: "cta"
                                size: "sm"
                                implicitHeight: 46
                                enabled: serverAddrField.text.trim().length > 0
                                text: qsTr("保存")
                                onClicked: {
                                    if (!root.backend)
                                        return
                                    const err = root.backend.saveServerConfig(serverAddrField.text.trim())
                                    root.serverErrorText = String(err || "")
                                }
                            }

                            PfButton {
                                objectName: "clearRelayServerButton"
                                visible: root.hasServerConfig
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                implicitHeight: 46
                                text: qsTr("清空")
                                onClicked: {
                                    serverAddrField.text = ""
                                    root.serverErrorText = ""
                                    if (root.backend)
                                        root.backend.saveServerConfig("")
                                }
                            }
                        }

                        Text {
                            objectName: "relayServerErrorText"
                            visible: root.serverErrorText.length > 0
                            text: root.serverErrorText
                            color: theme.err
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            Layout.leftMargin: 4
                        }
                    }
                }

                SettingsGroupTitle { text: qsTr("账号") }

                SettingsCard {
                    id: serverAccountSummaryCard
                    objectName: "serverAccountSummaryCard"

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 12

                        // 40x40 Avatar (.pill-av)
                        Rectangle {
                            width: 40
                            height: 40
                            radius: 20
                            opacity: root.serverLoggedIn ? 1.0 : 0.5
                            gradient: Gradient {
                                GradientStop { position: 0.0; color: root.serverLoggedIn ? "#7AA8FF" : "#687082" }
                                GradientStop { position: 1.0; color: root.serverLoggedIn ? "#6A5CFF" : "#4A5160" }
                            }

                            Text {
                                anchors.centerIn: parent
                                text: root.serverLoggedIn && root.serverUsername.length > 0
                                    ? root.serverUsername.charAt(0).toUpperCase()
                                    : "?"
                                color: "#FFFFFF"
                                font.family: theme.uiFont
                                font.pixelSize: 15
                                font.weight: Font.Bold
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Text {
                                objectName: "loggedInAccountSummary"
                                text: !root.hasServerConfig
                                    ? qsTr("请先填写中转服务器")
                                    : (root.serverLoggedIn ? root.serverUsername : qsTr("未登录"))
                                color: theme.ink
                                font.family: theme.uiFont
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }

                            Text {
                                visible: root.hasServerConfig
                                text: root.configuredServerAddr
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        RowLayout {
                            spacing: 8

                            PfButton {
                                objectName: "settingsLoggedInOpenWebButton"
                                visible: root.hasServerConfig
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                iconGlyph: "ext"
                                iconSize: 14
                                text: qsTr("打开网页")
                                onClicked: {
                                    if (root.backend)
                                        root.backend.openServerWebPortal(root.configuredServerAddr)
                                }
                            }

                            PfButton {
                                objectName: "settingsOpenAuthDialogButton"
                                visible: root.hasServerConfig && !root.serverLoggedIn
                                darkMode: root.darkMode
                                kind: "cta"
                                size: "sm"
                                text: qsTr("登录")
                                onClicked: root.requestServerAuth("login")
                            }

                            PfButton {
                                objectName: "logoutServerAccountButton"
                                visible: root.serverLoggedIn
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                text: qsTr("退出登录")
                                onClicked: {
                                    if (root.backend)
                                        root.backend.logoutServerAccount()
                                }
                            }

                            PfButton {
                                objectName: "deleteServerAccountButton"
                                visible: root.serverLoggedIn && root.serverRole !== "admin"
                                darkMode: root.darkMode
                                kind: "glass"
                                danger: true
                                size: "sm"
                                text: qsTr("注销账号")
                                onClicked: {
                                    root.deleteAccountLocalError = ""
                                    if (root.backend && typeof root.backend.clearServerAuthError === "function")
                                        root.backend.clearServerAuthError()
                                    deleteAccountPasswordInput.text = ""
                                    deleteServerAccountDialog.opened = true
                                    Qt.callLater(() => deleteAccountPasswordInput.forceInputFocus())
                                }
                            }
                        }
                    }
                }

                SettingsGroupTitle { text: qsTr("连接") }

                SettingsCard {
                    SettingsSwitchRow {
                        titleText: qsTr("始终使用中继")
                        toggleName: "toggleForceRelay"
                        checked: Boolean(root.backend && root.backend.forceRelay)
                        onToggled: val => { if (root.backend) root.backend.forceRelay = val }
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // TAB 4: AI 助手 (AgentSettingsPanel)
            // ─────────────────────────────────────────────────────
            AgentSettingsPanel {
                id: aiSettingsPanel
                objectName: "settingsPanel-agent"
                visible: root.currentTab === "agent"
                Layout.fillWidth: true
                backend: root.backend
                darkMode: root.darkMode
                backdropSource: root.activeBackdrop
                hostedInSettingsHeader: true
            }

            // ─────────────────────────────────────────────────────
            // TAB 5: 系统服务 (SET.service)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                objectName: "settingsPanel-service"
                visible: root.currentTab === "service"
                Layout.fillWidth: true
                spacing: 0

                SettingsCard {
                    ColumnLayout {
                        id: svcCol
                        Layout.fillWidth: true
                        Layout.topMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 14

                        readonly property bool svcRunning: Boolean(root.backend && root.backend.serviceManaged)
                        readonly property string svcState: root.backend && root.backend.serviceInstallState
                            ? String(root.backend.serviceInstallState) : "not_installed"
                        readonly property bool svcBusy: Boolean(root.backend && root.backend.serviceActionBusy)
                        readonly property string svcMsg: root.backend && root.backend.serviceActionMessage
                            ? String(root.backend.serviceActionMessage).trim() : ""

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            Rectangle {
                                width: 48
                                height: 48
                                radius: 15
                                color: theme.field
                                border.width: 1
                                border.color: theme.hair

                                HomeIcon {
                                    anchors.centerIn: parent
                                    width: 22
                                    height: 22
                                    glyph: "shield"
                                    ink: theme.ink
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4

                                Text {
                                    text: qsTr("系统服务")
                                    color: theme.ink
                                    font.family: theme.uiFont
                                    font.pixelSize: 15
                                    font.weight: Font.DemiBold
                                }

                                Text {
                                    text: qsTr("启用后可操作管理员窗口和锁屏。")
                                    color: theme.muted
                                    font.family: theme.uiFont
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                            }

                            PfButton {
                                objectName: "uninstallServiceButton"
                                visible: (svcCol.svcRunning || svcCol.svcState === "stopped") && !svcCol.svcBusy
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                text: qsTr("卸载")
                                onClicked: if (root.backend) root.backend.uninstallSystemService()
                            }

                            PfButton {
                                objectName: "primaryServiceActionButton"
                                darkMode: root.darkMode
                                kind: svcCol.svcRunning ? "glass" : "cta"
                                size: "sm"
                                enabled: !svcCol.svcBusy
                                busy: svcCol.svcBusy
                                text: {
                                    if (svcCol.svcBusy)
                                        return qsTr("正在启用…")
                                    if (svcCol.svcRunning)
                                        return qsTr("停止")
                                    if (svcCol.svcState === "stopped")
                                        return qsTr("启动")
                                    return qsTr("启用")
                                }
                                onClicked: {
                                    if (!root.backend)
                                        return
                                    if (svcCol.svcRunning)
                                        root.backend.stopSystemService()
                                    else if (svcCol.svcState === "stopped")
                                        root.backend.startSystemService()
                                    else
                                        root.backend.installAndStartService()
                                }
                            }
                        }

                        PfBanner {
                            visible: svcCol.svcMsg.length > 0 && (svcCol.svcMsg.indexOf("失败") >= 0 || svcCol.svcMsg.indexOf("取消") >= 0 || svcCol.svcMsg.indexOf("拒绝") >= 0)
                            darkMode: root.darkMode
                            kind: "err"
                            text: svcCol.svcMsg
                            Layout.fillWidth: true
                        }

                        Text {
                            objectName: "serviceActionFeedback"
                            visible: svcCol.svcMsg.length > 0 && !(svcCol.svcMsg.indexOf("失败") >= 0 || svcCol.svcMsg.indexOf("取消") >= 0 || svcCol.svcMsg.indexOf("拒绝") >= 0)
                            text: svcCol.svcMsg
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // TAB 6: 关于 (SET.about)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                objectName: "settingsPanel-about"
                visible: root.currentTab === "about"
                Layout.fillWidth: true
                spacing: 0

                // Card 1: Brand + Version
                SettingsCard {
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 14

                        PfBrandMark {
                            darkMode: root.darkMode
                            markSize: 48
                            markRadius: 15
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3

                            Text {
                                objectName: "aboutAppName"
                                text: "Playfast"
                                color: theme.ink
                                font.family: theme.uiFont
                                font.pixelSize: 18
                                font.weight: Font.Bold
                            }

                            Text {
                                objectName: "aboutVersionBadge"
                                text: "v" + (root.backend && root.backend.coreVersion ? String(root.backend.coreVersion) : "0.1.0")
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 12
                                font.features: ({ "tnum": 1 })
                            }
                        }

                        Text {
                            objectName: "aboutQtVersion"
                            text: "Qt " + (root.backend && root.backend.qtVersion ? String(root.backend.qtVersion) : "6")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.features: ({ "tnum": 1 })
                        }
                    }
                }

                // Card 2: 更新
                SettingsGroupTitle { text: qsTr("更新") }

                SettingsCard {
                    ColumnLayout {
                        id: updCol
                        Layout.fillWidth: true
                        Layout.topMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 12

                        readonly property bool updBusy: Boolean(root.backend && root.backend.updateCheckBusy)
                        readonly property bool updDl: Boolean(root.backend && root.backend.updateDownloading)
                        readonly property bool updAvail: Boolean(root.backend && root.backend.updateAvailable)
                        readonly property bool updErr: Boolean(root.backend && root.backend.updateError)
                        readonly property real updProg: root.backend && root.backend.updateProgress !== undefined
                            ? Number(root.backend.updateProgress) : 0
                        readonly property string updVer: root.backend && root.backend.updateAvailableVersion
                            ? String(root.backend.updateAvailableVersion) : ""
                        readonly property string updRawStatus: root.backend && root.backend.updateCheckStatus
                            ? String(root.backend.updateCheckStatus) : ""

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            PfSpinner {
                                visible: updCol.updBusy && !updCol.updDl
                                size: 15
                                strokeWidth: 1.8
                                spinColor: theme.muted
                            }

                            HomeIcon {
                                visible: !updCol.updBusy && !updCol.updDl && !updCol.updErr
                                    && updCol.updRawStatus.indexOf("最新") >= 0
                                width: 15
                                height: 15
                                glyph: "check"
                                ink: theme.ok
                            }

                            HomeIcon {
                                visible: updCol.updErr && !updCol.updDl
                                width: 15
                                height: 15
                                glyph: "alert"
                                ink: theme.err
                            }

                            Text {
                                objectName: "aboutUpdateStatus"
                                text: {
                                    if (updCol.updDl) {
                                        const pct = Math.round(updCol.updProg * 100)
                                        return qsTr("正在下载 v%1 · %2%").arg(updCol.updVer || "0.2.0").arg(pct)
                                    }
                                    if (updCol.updBusy)
                                        return qsTr("正在检查更新…")
                                    if (updCol.updRawStatus.length > 0)
                                        return updCol.updRawStatus
                                    if (updCol.updAvail && updCol.updVer.length > 0)
                                        return qsTr("新版本 v") + updCol.updVer
                                    return "v" + (root.backend && root.backend.coreVersion ? String(root.backend.coreVersion) : "0.1.0")
                                }
                                color: {
                                    if (updCol.updErr) return theme.err
                                    if (updCol.updAvail && !updCol.updDl) return theme.accent
                                    if (updCol.updRawStatus.indexOf("最新") >= 0) return theme.ok
                                    return theme.ink
                                }
                                font.family: theme.uiFont
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                font.features: ({ "tnum": 1 })
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }

                            PfButton {
                                objectName: "checkUpdateButton"
                                visible: !updCol.updDl
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                enabled: !updCol.updBusy
                                text: updCol.updErr ? qsTr("重试") : qsTr("检查更新")
                                onClicked: if (root.backend) root.backend.checkForUpdates()
                            }

                            PfButton {
                                objectName: "applyUpdateButton"
                                visible: updCol.updAvail && !updCol.updDl
                                darkMode: root.darkMode
                                kind: "cta"
                                size: "sm"
                                text: qsTr("更新")
                                onClicked: if (root.backend) root.backend.startUpdate()
                            }

                            PfButton {
                                objectName: "cancelUpdateButton"
                                visible: updCol.updDl
                                darkMode: root.darkMode
                                kind: "glass"
                                size: "sm"
                                text: qsTr("取消")
                                onClicked: if (root.backend) root.backend.cancelUpdate()
                            }
                        }

                        PfProgressBar {
                            objectName: "updateProgressBar"
                            visible: updCol.updDl
                            Layout.fillWidth: true
                            darkMode: root.darkMode
                            value: updCol.updProg
                        }

                        // Update mirror source selector (when PackageManager is present)
                        ColumnLayout {
                            visible: Boolean(root.pkgs && root.pkgs.sourcePresets)
                            Layout.fillWidth: true
                            Layout.topMargin: 2
                            spacing: 8

                            Text {
                                text: qsTr("下载源")
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 12
                            }

                            PfOptionGroup {
                                Layout.fillWidth: true
                                darkMode: root.darkMode
                                currentValue: root.pkgs ? String(root.pkgs.sourceId || "github") : "github"
                                options: {
                                    if (!root.pkgs || !root.pkgs.sourcePresets)
                                        return []
                                    const list = []
                                    for (let i = 0; i < root.pkgs.sourcePresets.length; ++i) {
                                        const p = root.pkgs.sourcePresets[i]
                                        list.push({
                                            value: String(p.id),
                                            label: root.cleanSourceLabel(p),
                                            objectName: "aboutSource-" + String(p.id)
                                        })
                                    }
                                    return list
                                }
                                onActivated: val => {
                                    if (root.pkgs)
                                        root.pkgs.setDownloadSource(String(val), aboutCustomUrlField.text.trim())
                                }
                            }

                            RowLayout {
                                visible: Boolean(root.pkgs && String(root.pkgs.sourceId) === "custom")
                                Layout.fillWidth: true
                                spacing: 8

                                PfTextField {
                                    id: aboutCustomUrlField
                                    objectName: "aboutCustomSourceInput"
                                    Layout.fillWidth: true
                                    darkMode: root.darkMode
                                    iconGlyph: "globe"
                                    iconSize: 16
                                    placeholderText: "https://mirror.example.com"
                                    text: root.pkgs ? String(root.pkgs.customSourceUrl || "") : ""
                                    onAccepted: aboutSaveSrcBtn.clicked()
                                }

                                PfButton {
                                    id: aboutSaveSrcBtn
                                    objectName: "aboutSaveCustomSourceBtn"
                                    darkMode: root.darkMode
                                    kind: "glass"
                                    size: "sm"
                                    implicitHeight: 46
                                    text: qsTr("保存")
                                    onClicked: {
                                        if (root.pkgs)
                                            root.pkgs.setDownloadSource("custom", aboutCustomUrlField.text.trim())
                                    }
                                }
                            }
                        }
                    }
                }

                // Card 3: 开源许可 (Qt 6 LGPL v3 compliance)
                SettingsGroupTitle { text: qsTr("开源许可") }

                SettingsCard {
                    id: qtLicenseBox
                    objectName: "qtLicenseBox"

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        spacing: 8

                        Text {
                            text: qsTr("以动态链接方式使用 Qt 6（LGPL v3）。")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            lineHeight: 1.5
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }

                        Text {
                            objectName: "qtLicenseDetailsText"
                            visible: root.qtLicenseExpanded
                            text: qsTr("Playfast 的图形界面模块通过动态链接（DLL）方式使用 Qt Quick / Qt Quick Controls 2 库，遵循 GNU Lesser General Public License v3.0（LGPL-3.0）。用户可自行替换兼容版本的 Qt 动态链接库。")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            lineHeight: 1.55
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }

                        RowLayout {
                            spacing: 14

                            PfButton {
                                objectName: "toggleQtLicenseDetails"
                                darkMode: root.darkMode
                                kind: "link"
                                text: root.qtLicenseExpanded ? qsTr("收起详情") : qsTr("许可详情")
                                onClicked: root.qtLicenseExpanded = !root.qtLicenseExpanded
                            }

                            PfButton {
                                objectName: "openLgplLink"
                                darkMode: root.darkMode
                                kind: "link"
                                text: qsTr("LGPL-3.0 全文")
                                onClicked: if (root.backend) root.backend.openExternalUrl("https://www.gnu.org/licenses/lgpl-3.0.html")
                            }

                            PfButton {
                                objectName: "openQtLicenseLink"
                                darkMode: root.darkMode
                                kind: "link"
                                text: qsTr("Qt 源码")
                                onClicked: if (root.backend) root.backend.openExternalUrl("https://www.qt.io/licensing/")
                            }
                        }
                    }
                }
            }
        }
    }

    // Visual Theme Thumbnail Card (.th 132x78 preview + label)
    component ThemePreviewCard: Item {
        id: thCard
        required property string mode // "system" | "light" | "dark"
        required property string labelText

        readonly property string currentMode: root.backend && root.backend.themeMode
            ? String(root.backend.themeMode) : "system"
        readonly property bool selected: currentMode === mode

        objectName: "themeMode-" + mode
        implicitWidth: 126
        implicitHeight: 102
        width: 126
        height: 102

        // Preview thumbnail (.th .pv: height 78, radius 16)
        Item {
            id: pvBox
            width: parent.width
            height: 78

            // Outer accent glow when selected
            Rectangle {
                visible: thCard.selected
                anchors.fill: parent
                anchors.margins: -3
                radius: 19
                color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.20)
            }

            Rectangle {
                anchors.fill: parent
                radius: 16
                color: "transparent"

                // Left or full light pastel preview
                Rectangle {
                    visible: thCard.mode === "light" || thCard.mode === "system"
                    x: 0
                    y: 0
                    width: thCard.mode === "system" ? parent.width * 0.5 : parent.width
                    height: parent.height
                    topLeftRadius: 16
                    bottomLeftRadius: 16
                    topRightRadius: thCard.mode === "light" ? 16 : 0
                    bottomRightRadius: thCard.mode === "light" ? 16 : 0
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: theme.themeThumbLightA }
                        GradientStop { position: 0.6; color: theme.themeThumbLightB }
                        GradientStop { position: 1.0; color: theme.themeThumbLightC }
                    }
                }

                // Right or full dark midnight preview
                Rectangle {
                    visible: thCard.mode === "dark" || thCard.mode === "system"
                    x: thCard.mode === "system" ? parent.width * 0.5 : 0
                    y: 0
                    width: thCard.mode === "system" ? parent.width * 0.5 : parent.width
                    height: parent.height
                    topLeftRadius: thCard.mode === "dark" ? 16 : 0
                    bottomLeftRadius: thCard.mode === "dark" ? 16 : 0
                    topRightRadius: 16
                    bottomRightRadius: 16
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: theme.themeThumbDarkA }
                        GradientStop { position: 0.6; color: theme.themeThumbDarkB }
                        GradientStop { position: 1.0; color: theme.themeThumbDarkC }
                    }
                }

                // Mini sidebar preview card
                Rectangle {
                    x: 10
                    y: 12
                    width: 30
                    height: parent.height - 24
                    radius: 6
                    color: thCard.mode === "dark" ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(1, 1, 1, 0.58)
                    border.width: 1
                    border.color: thCard.mode === "dark" ? Qt.rgba(1, 1, 1, 0.20) : Qt.rgba(1, 1, 1, 0.68)
                }

                // Mini main card preview
                Rectangle {
                    x: 46
                    y: 12
                    width: parent.width - 56
                    height: 22
                    radius: 6
                    color: (thCard.mode === "dark" || thCard.mode === "system")
                        ? Qt.rgba(1, 1, 1, 0.12)
                        : Qt.rgba(1, 1, 1, 0.58)
                    border.width: 1
                    border.color: (thCard.mode === "dark" || thCard.mode === "system")
                        ? Qt.rgba(1, 1, 1, 0.20)
                        : Qt.rgba(1, 1, 1, 0.68)
                }

                // Mini accent CTA pill
                Rectangle {
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 12
                    width: 18
                    height: 6
                    radius: 3
                    color: theme.accent
                }
            }

            Rectangle {
                objectName: "themeModeBorder"
                anchors.fill: parent
                radius: 16
                color: "transparent"
                border.width: thCard.selected ? 2 : 1
                border.color: thCard.selected ? root.accent : theme.hair
            }
        }

        Text {
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            text: thCard.labelText
            color: thCard.selected ? theme.accent : theme.muted
            font.family: theme.uiFont
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }

        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (root.backend)
                    root.backend.themeMode = thCard.mode
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Delete Account Confirmation Dialog (D.delAccount: 420px)
    // ═════════════════════════════════════════════════════════════
    Item {
        id: deleteServerAccountDialog
        objectName: "deleteServerAccountDialog"
        property bool opened: false
        function close() {
            if (!root.serverAuthBusy)
                opened = false
        }

        anchors.fill: parent
        visible: opened
        z: 44

        readonly property string errMsg: root.deleteAccountLocalError.length > 0
            ? root.deleteAccountLocalError
            : root.serverAuthError

        PfDialog {
            anchors.fill: parent
            darkMode: root.darkMode
            open: deleteServerAccountDialog.opened
            dialogWidth: 420
            closeBlocked: root.serverAuthBusy
            backdropSource: root.activeBackdrop
            title: qsTr("注销账号")
            description: qsTr("账号和设备绑定将被永久删除。")
            onClosed: deleteServerAccountDialog.opened = false

            PfTextField {
                id: deleteAccountPasswordInput
                objectName: "deleteAccountPasswordInput"
                Layout.fillWidth: true
                Layout.topMargin: 16
                darkMode: root.darkMode
                iconGlyph: "lock"
                passwordField: true
                placeholderText: qsTr("当前密码")
                enabled: !root.serverAuthBusy
                error: deleteServerAccountDialog.errMsg.length > 0
                onTextEdited: {
                    root.deleteAccountLocalError = ""
                    if (root.backend && typeof root.backend.clearServerAuthError === "function")
                        root.backend.clearServerAuthError()
                }
                onAccepted: {
                    if (confirmDelAcctBtn.enabled)
                        confirmDelAcctBtn.clicked()
                }
            }

            Text {
                objectName: "deleteAccountErrorText"
                visible: deleteServerAccountDialog.errMsg.length > 0
                text: deleteServerAccountDialog.errMsg
                color: theme.err
                font.family: theme.uiFont
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.topMargin: 8
                Layout.leftMargin: 4
            }

            actionsData: [
                Item { Layout.fillWidth: true },
                PfButton {
                    objectName: "cancelDeleteServerAccountButton"
                    darkMode: root.darkMode
                    kind: "glass"
                    size: "sm"
                    enabled: !root.serverAuthBusy
                    text: qsTr("取消")
                    onClicked: deleteServerAccountDialog.close()
                },
                PfButton {
                    id: confirmDelAcctBtn
                    objectName: "confirmDeleteServerAccountButton"
                    darkMode: root.darkMode
                    kind: "cta"
                    danger: true
                    size: "sm"
                    busy: root.serverAuthBusy
                    enabled: deleteAccountPasswordInput.text.length > 0 && !root.serverAuthBusy
                    text: qsTr("确认注销")
                    onClicked: {
                        if (!root.backend)
                            return
                        root.pendingDeleteAccount = true
                        root.backend.deleteServerAccount(deleteAccountPasswordInput.text)
                    }
                }
            ]
        }
    }

    // ═════════════════════════════════════════════════════════════
    // AI 助手未保存修改离开确认弹窗 (`有未保存的修改`)
    // ═════════════════════════════════════════════════════════════
    PfDialog {
        id: unsavedAiDialog
        objectName: "unsavedAiChangesDialog"
        anchors.fill: parent
        darkMode: root.darkMode
        open: root.unsavedAiDialogOpened
        backdropSource: root.activeBackdrop
        dialogWidth: 380
        title: qsTr("有未保存的修改")
        description: qsTr("离开后当前修改将丢失。")
        onClosed: {
            root.unsavedAiDialogOpened = false
            root.pendingLeaveTarget = ""
        }

        actionsData: [
            Item { Layout.fillWidth: true },
            PfButton {
                objectName: "discardUnsavedAiButton"
                darkMode: root.darkMode
                kind: "glass"
                danger: true
                size: "sm"
                text: qsTr("放弃修改")
                onClicked: {
                    const target = root.pendingLeaveTarget
                    root.pendingLeaveTarget = ""
                    root.unsavedAiDialogOpened = false
                    aiSettingsPanel.discardUnsavedChanges()
                    if (target === "__back__")
                        root.backRequested()
                    else if (target.length > 0)
                        root.currentTab = target
                }
            },
            PfButton {
                objectName: "cancelUnsavedAiButton"
                darkMode: root.darkMode
                kind: "glass"
                size: "sm"
                text: qsTr("取消")
                onClicked: {
                    root.pendingLeaveTarget = ""
                    root.unsavedAiDialogOpened = false
                }
            },
            PfButton {
                objectName: "saveUnsavedAiButton"
                darkMode: root.darkMode
                kind: "cta"
                size: "sm"
                text: qsTr("保存")
                onClicked: {
                    aiSettingsPanel.submitSave()
                    if (aiSettingsPanel.localValidationNotice.length === 0) {
                        const target = root.pendingLeaveTarget
                        root.pendingLeaveTarget = ""
                        root.unsavedAiDialogOpened = false
                        if (target === "__back__")
                            root.backRequested()
                        else if (target.length > 0)
                            root.currentTab = target
                    } else {
                        root.unsavedAiDialogOpened = false
                    }
                }
            }
        ]
    }
}
