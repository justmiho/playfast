pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Effects

FocusScope {
    id: root
    objectName: "homePage"

    required property var backend
    required property bool darkMode
    property color accent: "#3B8CFF"
    property bool showWallpaper: true
    property Item externalBackdrop: null
    property real topBarOffset: 0

    signal requestServerAuth(string mode)
    signal requestNetworkSettings()
    signal requestServiceSettings()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property Item activeBackdrop: externalBackdrop ? externalBackdrop : localWallpaper

    // Selection state: "new" | "me" | ("dev:" + deviceId)
    property string selectedKey: ""
    property bool userChoseView: false
    property string connectMode: "code" // "code" | "ip"
    property bool pairingRevealed: false
    property bool editingPairing: false
    property string identityNoteText: ""
    property bool identityNoteWarn: false
    property string formErrorText: ""
    property bool formErrorBadId: false
    property bool formErrorBadPair: false
    property bool sidebarCodeCopied: false
    property bool hostCodeCopied: false

    // Context / Dialog target state
    property var contextDevice: null
    property var unlockDevice: null
    property string unlockKind: "password"
    property bool unlockAuto: true
    property string unlockError: ""
    property var deleteTargetDevice: null

    readonly property bool hasServerConfig: Boolean(backend && backend.hasServerConfig)
    readonly property bool serverLoggedIn: Boolean(backend && backend.serverLoggedIn)
    readonly property bool signalingOnline: Boolean(backend && backend.signalingOnline)
    readonly property bool relayUnavailable: Boolean(backend && backend.relayUnavailable)
    readonly property string relayStatus: backend && backend.relayStatus ? String(backend.relayStatus) : "unconfigured"
    readonly property bool hostEnabled: backend && backend.hostEnabled !== undefined ? Boolean(backend.hostEnabled) : true
    readonly property string hostState: backend && backend.hostState ? String(backend.hostState) : "ready"
    readonly property bool hasActiveSession: Boolean(backend && backend.hasActiveSession)
    readonly property bool remoteConnected: Boolean(backend && backend.remoteSessionConnected)
    readonly property bool sessionStarting: hasActiveSession && !remoteConnected
    readonly property string connectingTargetId: (hasActiveSession && backend && backend.remoteSessionDeviceId)
        ? cleanDigits(String(backend.remoteSessionDeviceId))
        : ""

    readonly property var allDevices: (backend && backend.recentDevices) ? backend.recentDevices : []
    readonly property string searchQuery: (backend && backend.deviceSearchQuery !== undefined)
        ? String(backend.deviceSearchQuery)
        : ""

    readonly property var accountDevices: {
        if (backend && backend.filteredAccountDevices !== undefined)
            return backend.filteredAccountDevices
        const out = []
        for (let i = 0; i < allDevices.length; ++i) {
            const d = allDevices[i]
            if (d && d.sameAccount && matchesSearch(d, searchQuery))
                out.push(d)
        }
        return out
    }

    readonly property var historyDevices: {
        if (backend && backend.filteredRecentDevices !== undefined)
            return backend.filteredRecentDevices
        const out = []
        for (let i = 0; i < allDevices.length; ++i) {
            const d = allDevices[i]
            if (d && !d.sameAccount && matchesSearch(d, searchQuery))
                out.push(d)
        }
        return out
    }

    readonly property var selectedDevice: {
        if (!selectedKey.startsWith("dev:"))
            return null
        const targetId = selectedKey.slice(4)
        for (let i = 0; i < allDevices.length; ++i) {
            if (String(allDevices[i].deviceId) === targetId)
                return allDevices[i]
        }
        return null
    }

    readonly property string pairExpiredId: (backend && backend.pairExpiredDeviceId)
        ? String(backend.pairExpiredDeviceId)
        : ""
    readonly property var pairExpiredDevice: {
        if (!pairExpiredId.length)
            return null
        for (let i = 0; i < allDevices.length; ++i) {
            if (String(allDevices[i].deviceId) === pairExpiredId)
                return allDevices[i]
        }
        return { deviceId: pairExpiredId, hostName: groupDigits(pairExpiredId), platform: "windows", sameAccount: false }
    }

    readonly property bool effectiveIpMode: relayUnavailable || connectMode === "ip"

    readonly property string localDirectAddress: {
        if (!backend || !backend.primaryAddress)
            return "127.0.0.1"
        const ip = String(backend.primaryAddress)
        if (!ip.length)
            return "127.0.0.1"
        const port = backend.hostPort !== undefined ? Number(backend.hostPort) : 36880
        return (port > 0 && port !== 36880) ? (ip + ":" + port) : ip
    }

    readonly property string formattedLocalCode: groupDigits(backend && backend.localDeviceId ? String(backend.localDeviceId) : "")
    readonly property string formattedLocalPair: formatPairCode(backend && backend.localAccessCode ? String(backend.localAccessCode) : "")

    // Host status tuple: { dot: "ok"|"warn"|"acc"|"neutral", spinner: bool, text: string, tone: color }
    readonly property var localHostStatus: {
        if (!hostEnabled)
            return { dot: "neutral", spinner: false, pulse: false, text: qsTr("已暂停被控"), color: theme.muted }
        if (hostState === "connected")
            return { dot: "acc", spinner: false, pulse: true, text: qsTr("正在被控"), color: theme.accent }
        if (relayUnavailable)
            return { dot: "warn", spinner: false, pulse: false, text: qsTr("中转不可用"), color: theme.warn }
        if (hasServerConfig && !signalingOnline)
            return { dot: "neutral", spinner: true, pulse: false, text: qsTr("正在连接服务器…"), color: theme.muted }
        return { dot: "ok", spinner: false, pulse: false, text: qsTr("可被远程控制"), color: theme.ok }
    }

    function cleanDigits(s) {
        return String(s || "").replace(/\D+/g, "")
    }

    function cleanAlphaNum(s) {
        return String(s || "").replace(/[^A-Za-z0-9]/g, "").toUpperCase()
    }

    function groupDigits(raw) {
        const digits = cleanDigits(raw).slice(0, 9)
        if (digits.length <= 3)
            return digits
        if (digits.length <= 6)
            return digits.slice(0, 3) + " " + digits.slice(3)
        return digits.slice(0, 3) + " " + digits.slice(3, 6) + " " + digits.slice(6)
    }

    function formatPairCode(raw) {
        const code = cleanAlphaNum(raw).slice(0, 8)
        if (code.length <= 4)
            return code
        return code.slice(0, 4) + " " + code.slice(4)
    }

    function platformGlyph(plat) {
        const p = String(plat || "").trim().toLowerCase()
        if (p === "macos" || p === "mac" || p === "osx" || p === "darwin" || p === "apple")
            return "apple"
        if (p === "android")
            return "android"
        if (p === "ios" || p === "ipados" || p === "iphoneos")
            return "ios"
        return "win"
    }

    function matchesSearch(dev, q) {
        const query = String(q || "").trim()
        if (!query.length)
            return true
        if (backend && typeof backend.deviceMatchesQuery === "function")
            return backend.deviceMatchesQuery(String(dev.deviceId || ""), String(dev.hostName || ""), query)
        const low = query.toLowerCase()
        const digits = cleanDigits(query)
        return String(dev.hostName || "").toLowerCase().indexOf(low) >= 0
            || (digits.length > 0 && String(dev.deviceId || "").indexOf(digits) >= 0)
    }

    function deviceDisplayName(dev) {
        if (!dev)
            return ""
        const name = String(dev.hostName || "").trim()
        return name.length > 0 ? name : groupDigits(dev.deviceId)
    }

    function formatLastUsed(tsValue) {
        if (!tsValue)
            return ""
        const num = Number(tsValue)
        const dt = !isNaN(num) && num > 0
            ? new Date(num < 1e12 ? num * 1000 : num)
            : new Date(String(tsValue))
        if (isNaN(dt.getTime()))
            return String(tsValue)
        const pad = n => (n < 10 ? "0" + n : String(n))
        return pad(dt.getMonth() + 1) + "-" + pad(dt.getDate()) + " " + pad(dt.getHours()) + ":" + pad(dt.getMinutes())
    }

    function syncDefaultSelection() {
        if (selectedKey.startsWith("dev:")) {
            if (selectedDevice !== null)
                return
        }
        if (userChoseView && (selectedKey === "new" || selectedKey === "me"))
            return
        if (allDevices.length > 0) {
            for (let i = 0; i < allDevices.length; ++i) {
                if (allDevices[i].sameAccount) {
                    selectedKey = "dev:" + String(allDevices[i].deviceId)
                    return
                }
            }
            selectedKey = "dev:" + String(allDevices[0].deviceId)
        } else {
            selectedKey = "new"
        }
    }

    function selectView(key) {
        userChoseView = true
        if (editingPairing && key !== "me")
            cancelInlinePairEdit(false)
        selectedKey = key
        mainPaneAnim.restart()
    }

    function connectToDeviceItem(dev) {
        if (!dev || !backend)
            return
        if (dev.sameAccount && (!dev.online || relayUnavailable))
            return
        if (typeof backend.clearLastSessionError === "function")
            backend.clearLastSessionError()
        if (typeof backend.clearLastDisconnect === "function")
            backend.clearLastDisconnect()
        backend.reconnectDevice(String(dev.deviceId))
    }

    function openUnlockDialogFor(dev) {
        if (!dev)
            return
        unlockDevice = dev
        unlockKind = dev.unlockKind && String(dev.unlockKind).length > 0 ? String(dev.unlockKind) : "password"
        unlockAuto = dev.autoUnlock !== undefined ? Boolean(dev.autoUnlock) : true
        unlockSecretInput.text = ""
        unlockSecretInput.passwordRevealed = false
        unlockError = ""
        unlockConfigDialog.open = true
        Qt.callLater(() => unlockSecretInput.forceInputFocus())
    }

    function openDeleteDialogFor(dev) {
        if (!dev)
            return
        deleteTargetDevice = dev
        deleteDeviceDialog.open = true
    }

    function openDeviceContextAt(dev, globalItem, lx, ly) {
        if (!dev)
            return
        contextDevice = dev
        const pt = globalItem ? globalItem.mapToItem(root, lx, ly) : Qt.point(320, 240)
        deviceContextMenu.popupAt(pt.x, pt.y)
    }

    function showIdentityNote(msg, isWarn) {
        identityNoteText = msg
        identityNoteWarn = Boolean(isWarn)
        identityNoteTimer.restart()
    }

    function startInlinePairEdit() {
        editingPairing = true
        pairEditInput.text = cleanAlphaNum(backend && backend.localAccessCode ? backend.localAccessCode : "")
        Qt.callLater(() => {
            pairEditInput.forceActiveFocus()
            pairEditInput.selectAll()
        })
    }

    function commitInlinePairEdit() {
        if (!editingPairing)
            return
        const cleaned = cleanAlphaNum(pairEditInput.text)
        editingPairing = false
        if (!cleaned.length || cleaned === cleanAlphaNum(backend ? backend.localAccessCode : ""))
            return
        if (cleaned.length !== 8) {
            showIdentityNote(qsTr("不足八位，已保留原配对码"), true)
            return
        }
        if (backend && backend.updatePairingCode(cleaned))
            showIdentityNote(qsTr("配对码已更新"), false)
        else
            showIdentityNote(qsTr("配对码格式无效"), true)
    }

    function cancelInlinePairEdit(notify) {
        if (!editingPairing)
            return
        editingPairing = false
        if (notify)
            showIdentityNote(qsTr("已保留原配对码"), false)
    }

    function submitNewConnection() {
        if (!backend || sessionStarting)
            return
        formErrorText = ""
        formErrorBadId = false
        formErrorBadPair = false

        const rawTarget = targetField.text.trim()
        const rawPair = cleanAlphaNum(pairField.text)

        if (effectiveIpMode) {
            if (!rawTarget.length) {
                formErrorBadId = true
                formErrorText = qsTr("请输入伙伴的 IP 地址")
                targetField.forceInputFocus()
                return
            }
            if (rawPair.length !== 8) {
                formErrorBadPair = true
                formErrorText = qsTr("请输入 8 位配对码")
                pairField.forceInputFocus()
                return
            }
            backend.connectTo(rawTarget, rawPair)
        } else {
            const digits = cleanDigits(rawTarget)
            if (digits.length !== 9) {
                formErrorBadId = true
                formErrorText = qsTr("请输入 9 位控制码")
                targetField.forceInputFocus()
                return
            }
            if (backend.localDeviceId && digits === cleanDigits(backend.localDeviceId)) {
                formErrorBadId = true
                formErrorText = qsTr("不能连接本机控制码")
                return
            }
            // Check if same-account device allows empty pairing code
            let isSameAccountTarget = false
            if (serverLoggedIn) {
                for (let i = 0; i < allDevices.length; ++i) {
                    if (allDevices[i].sameAccount && cleanDigits(allDevices[i].deviceId) === digits) {
                        isSameAccountTarget = true
                        break
                    }
                }
            }
            if (rawPair.length === 0 && !isSameAccountTarget) {
                formErrorBadPair = true
                formErrorText = qsTr("请输入 8 位配对码")
                pairField.forceInputFocus()
                return
            }
            if (rawPair.length > 0 && rawPair.length !== 8) {
                formErrorBadPair = true
                formErrorText = qsTr("请输入 8 位配对码")
                pairField.forceInputFocus()
                return
            }
            if (rawPair.length === 0 && isSameAccountTarget)
                backend.reconnectDevice(digits)
            else
                backend.connectTo(digits, rawPair)
        }
    }

    onAllDevicesChanged: syncDefaultSelection()
    Component.onCompleted: syncDefaultSelection()

    Connections {
        target: root.backend
        ignoreUnknownSignals: true
        function onSessionError(host, message) {
            if (root.selectedKey === "new") {
                root.formErrorText = String(message || "")
            }
        }
        function onIdentityError(message) {
            root.showIdentityNote(String(message || ""), true)
        }
    }

    Keys.onReturnPressed: (event) => {
        if (selectedDevice && !unlockConfigDialog.open && !deleteDeviceDialog.open && !pairExpiredDialog.open) {
            connectToDeviceItem(selectedDevice)
            event.accepted = true
        }
    }
    Keys.onDeletePressed: (event) => {
        if (selectedDevice && !unlockConfigDialog.open && !deleteDeviceDialog.open && !pairExpiredDialog.open) {
            openDeleteDialogFor(selectedDevice)
            event.accepted = true
        }
    }

    Timer {
        id: identityNoteTimer
        interval: 2600
        onTriggered: root.identityNoteText = ""
    }

    Timer {
        id: sidebarCopyTimer
        interval: 1100
        onTriggered: root.sidebarCodeCopied = false
    }

    Timer {
        id: hostCopyTimer
        interval: 1100
        onTriggered: root.hostCodeCopied = false
    }

    // Background wallpaper (when rendered standalone or when Main.qml delegates to HomePage)
    PfWallpaper {
        id: localWallpaper
        visible: root.showWallpaper
        anchors.fill: parent
        darkMode: root.darkMode
    }

    // ═════════════════════════════════════════════════════════════
    // Left Floating Glass Sidebar (.glass.side: 276px wide)
    // ═════════════════════════════════════════════════════════════
    Item {
        id: sidebarContainer
        objectName: "homeSidebar"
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
            anchors.bottomMargin: 12
            spacing: 0

            // 1) Brand (.brand)
            RowLayout {
                visible: root.topBarOffset <= 0
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.rightMargin: 8
                Layout.bottomMargin: 14
                spacing: 9

                PfBrandMark {
                    darkMode: root.darkMode
                    markSize: 22
                    markRadius: 7
                }

                Text {
                    text: "Playfast"
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 15
                    font.weight: Font.Bold
                }
            }

            // 2) Device Search (.inset.input.search)
            PfTextField {
                id: searchField
                objectName: "deviceSearchField"
                clearButtonObjectName: "clearDeviceSearchButton"
                Layout.fillWidth: true
                Layout.leftMargin: 2
                Layout.rightMargin: 2
                Layout.bottomMargin: 8
                darkMode: root.darkMode
                fieldHeight: 38
                fieldRadius: 12
                horizontalPadding: 12
                fontPixelSize: 14
                iconGlyph: "search"
                iconSize: 15
                clearable: true
                placeholderText: qsTr("搜索设备")
                text: root.searchQuery
                onTextEdited: {
                    if (root.backend && root.backend.deviceSearchQuery !== undefined)
                        root.backend.deviceSearchQuery = text
                }
                onCleared: {
                    if (root.backend && root.backend.deviceSearchQuery !== undefined)
                        root.backend.deviceSearchQuery = ""
                }
            }

            // 3) "新建连接" Row (.item + .gly.add)
            Item {
                id: newConnItem
                objectName: "sidebarNewConnectionItem"
                Layout.fillWidth: true
                implicitHeight: 48
                Layout.bottomMargin: 2

                readonly property bool isSelected: root.selectedKey === "new"

                PfGlass {
                    visible: newConnItem.isSelected
                    anchors.fill: parent
                    darkMode: root.darkMode
                    mode: "overlay"
                    strong: true
                    glassRadius: 15
                    shadowStrength: 0.35
                }

                Rectangle {
                    visible: !newConnItem.isSelected && newConnHover.hovered
                    anchors.fill: parent
                    radius: 15
                    color: theme.g2
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 11

                    Rectangle {
                        width: 34
                        height: 34
                        radius: 11
                        color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.20)
                        border.width: 1
                        border.color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.35)

                        HomeIcon {
                            anchors.centerIn: parent
                            width: 17
                            height: 17
                            glyph: "plus"
                            ink: theme.accent
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 1

                        Text {
                            text: qsTr("新建连接")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }

                        Text {
                            visible: root.relayUnavailable
                            text: qsTr("仅 IP 直连")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }
                }

                HoverHandler {
                    id: newConnHover
                    cursorShape: Qt.PointingHandCursor
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.selectView("new")
                }
            }

            // 4) Scrollable Device List (.scroll)
            Flickable {
                id: deviceFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: deviceListCol.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                ColumnLayout {
                    id: deviceListCol
                    width: deviceFlick.width
                    spacing: 0

                    // 4a) Search empty state
                    ColumnLayout {
                        visible: root.searchQuery.trim().length > 0
                            && root.accountDevices.length === 0
                            && root.historyDevices.length === 0
                        Layout.fillWidth: true
                        Layout.topMargin: 28
                        Layout.bottomMargin: 16
                        spacing: 8

                        Text {
                            text: qsTr("无匹配设备")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            Layout.alignment: Qt.AlignHCenter
                        }

                        PfButton {
                            objectName: "emptySearchClearButton"
                            darkMode: root.darkMode
                            kind: "link"
                            text: qsTr("清除搜索")
                            Layout.alignment: Qt.AlignHCenter
                            onClicked: {
                                searchField.text = ""
                                if (root.backend && root.backend.deviceSearchQuery !== undefined)
                                    root.backend.deviceSearchQuery = ""
                            }
                        }
                    }

                    // 4b) Completely empty device list state
                    ColumnLayout {
                        visible: root.searchQuery.trim().length === 0 && root.allDevices.length === 0
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            text: qsTr("我的设备")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            font.letterSpacing: 0.8
                            Layout.leftMargin: 10
                            Layout.topMargin: 12
                            Layout.bottomMargin: 4
                        }

                        Text {
                            text: qsTr("暂无设备")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            Layout.leftMargin: 10
                        }

                        PfButton {
                            objectName: "sidebarEmptyLoginLink"
                            visible: !root.serverLoggedIn
                            darkMode: root.darkMode
                            kind: "link"
                            text: qsTr("登录")
                            Layout.leftMargin: 10
                            onClicked: {
                                if (root.hasServerConfig)
                                    root.requestServerAuth("login")
                                else
                                    root.requestNetworkSettings()
                            }
                        }
                    }

                    // 4c) "我的账号" Section
                    RowLayout {
                        visible: root.accountDevices.length > 0
                        Layout.fillWidth: true
                        Layout.leftMargin: 10
                        Layout.rightMargin: 10
                        Layout.topMargin: 12
                        Layout.bottomMargin: 5

                        Text {
                            text: qsTr("我的账号")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            font.letterSpacing: 0.8
                        }

                        Item { Layout.fillWidth: true }

                        Rectangle {
                            implicitWidth: Math.max(20, acctCountText.implicitWidth + 12)
                            implicitHeight: 18
                            radius: 9
                            color: theme.g1

                            Text {
                                id: acctCountText
                                anchors.centerIn: parent
                                text: String(root.accountDevices.length)
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                                font.features: ({ "tnum": 1 })
                            }
                        }
                    }

                    Repeater {
                        model: root.accountDevices
                        delegate: SidebarDeviceRow {
                            required property var modelData
                            required property int index
                            objectName: "accountDeviceRow_" + index
                            deviceData: modelData
                            sameAccountSection: true
                        }
                    }

                    // 4d) "最近连接" Section
                    RowLayout {
                        visible: root.historyDevices.length > 0
                        Layout.fillWidth: true
                        Layout.leftMargin: 10
                        Layout.rightMargin: 10
                        Layout.topMargin: 12
                        Layout.bottomMargin: 5

                        Text {
                            text: qsTr("最近连接")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            font.letterSpacing: 0.8
                        }

                        Item { Layout.fillWidth: true }

                        Rectangle {
                            implicitWidth: Math.max(20, histCountText.implicitWidth + 12)
                            implicitHeight: 18
                            radius: 9
                            color: theme.g1

                            Text {
                                id: histCountText
                                anchors.centerIn: parent
                                text: String(root.historyDevices.length)
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                                font.features: ({ "tnum": 1 })
                            }
                        }
                    }

                    Repeater {
                        model: root.historyDevices
                        delegate: SidebarDeviceRow {
                            required property var modelData
                            required property int index
                            objectName: "recentDeviceRow_" + index
                            deviceData: modelData
                            sameAccountSection: false
                        }
                    }
                }
            }

            // 5) Bottom "本机" Card (.inset.me)
            Item {
                id: meCard
                objectName: "sidebarLocalHostCard"
                Layout.fillWidth: true
                Layout.topMargin: 8
                implicitHeight: meCol.implicitHeight + 24

                readonly property bool isSelected: root.selectedKey === "me"

                Rectangle {
                    anchors.fill: parent
                    radius: theme.rMe
                    color: meHover.hovered ? theme.fieldFocus : theme.field
                    border.width: meCard.isSelected ? 1.5 : 1.0
                    border.color: meCard.isSelected
                        ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.62)
                        : theme.hair

                    Behavior on color { ColorAnimation { duration: 150 } }
                }

                HoverHandler {
                    id: meHover
                    cursorShape: Qt.PointingHandCursor
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.selectView("me")
                }

                ColumnLayout {
                    id: meCol
                    anchors.fill: parent
                    anchors.topMargin: 12
                    anchors.bottomMargin: 12
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    spacing: 3

                    // Header: 本机 · Name + Status
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Text {
                            text: qsTr("本机 · ") + (root.backend && root.backend.localDeviceName ? String(root.backend.localDeviceName) : "PC")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }

                        PfSpinner {
                            visible: root.localHostStatus.spinner
                            size: 12
                            strokeWidth: 1.7
                            spinColor: theme.muted
                        }

                        PfDot {
                            visible: !root.localHostStatus.spinner
                            darkMode: root.darkMode
                            status: root.localHostStatus.dot
                            dotSize: 7
                            pulse: root.localHostStatus.pulse
                        }

                        Text {
                            objectName: "sidebarHostStatusText"
                            text: root.localHostStatus.text
                            color: root.localHostStatus.color
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                    }

                    // Control Code / IP row (.me-code)
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Text {
                            objectName: "sidebarLocalCodeText"
                            text: root.relayUnavailable ? root.localDirectAddress : root.formattedLocalCode
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: root.relayUnavailable ? 18 : 21
                            font.weight: Font.DemiBold
                            font.features: ({ "tnum": 1 })
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }

                        PfIconButton {
                            objectName: "sidebarCopyCodeButton"
                            darkMode: root.darkMode
                            size: "sm"
                            iconSize: 16
                            glyph: root.sidebarCodeCopied ? "check" : "copy"
                            hasCustomInk: root.sidebarCodeCopied
                            customInk: theme.ok
                            tooltipText: root.relayUnavailable ? qsTr("复制本机 IP") : qsTr("复制控制码")
                            onClicked: {
                                if (root.backend) {
                                    root.backend.copyText(root.relayUnavailable
                                        ? root.localDirectAddress
                                        : String(root.backend.localDeviceId || ""))
                                }
                                root.sidebarCodeCopied = true
                                sidebarCopyTimer.restart()
                            }
                        }
                    }

                    // Pairing Code row (.me-pair)
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            text: qsTr("配对码")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                        }

                        Text {
                            objectName: "sidebarLocalPairText"
                            text: root.pairingRevealed ? root.formattedLocalPair : "●●●● ●●●●"
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.Bold
                            font.letterSpacing: 2.0
                            font.features: ({ "tnum": 1 })
                            Layout.leftMargin: 4
                            Layout.fillWidth: true
                        }

                        PfIconButton {
                            objectName: "togglePairingVisibilityButton"
                            darkMode: root.darkMode
                            size: "sm"
                            iconSize: 15
                            glyph: root.pairingRevealed ? "eye" : "eyeoff"
                            tooltipText: root.pairingRevealed ? qsTr("隐藏配对码") : qsTr("显示配对码")
                            onClicked: root.pairingRevealed = !root.pairingRevealed
                        }

                        PfIconButton {
                            objectName: "rotatePairingButton"
                            darkMode: root.darkMode
                            size: "sm"
                            iconSize: 15
                            glyph: "refresh"
                            tooltipText: qsTr("随机生成新配对码")
                            onClicked: {
                                if (root.backend && root.backend.rotatePairingCode())
                                    root.showIdentityNote(qsTr("已生成新配对码"), false)
                            }
                        }
                    }
                }
            }
        }
    }

    // Reusable Sidebar Device Row component (.item)
    component SidebarDeviceRow: Item {
        id: devRow
        required property var deviceData
        property bool sameAccountSection: false

        readonly property string devId: String(deviceData.deviceId || "")
        readonly property bool isSelected: root.selectedKey === ("dev:" + devId)
        readonly property bool isConnecting: root.sessionStarting && root.connectingTargetId === root.cleanDigits(devId)
        readonly property bool isDimmed: root.sessionStarting || (sameAccountSection && root.relayUnavailable)

        Layout.fillWidth: true
        implicitHeight: 48
        Layout.bottomMargin: 2
        opacity: isDimmed ? 0.5 : 1.0

        PfGlass {
            visible: devRow.isSelected
            anchors.fill: parent
            darkMode: root.darkMode
            mode: "overlay"
            strong: true
            glassRadius: 15
            shadowStrength: 0.35
        }

        Rectangle {
            visible: !devRow.isSelected && rowHover.hovered
            anchors.fill: parent
            radius: 15
            color: theme.g2
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 11

            // .gly platform icon + online status dot
            Item {
                width: 34
                height: 34

                Rectangle {
                    anchors.fill: parent
                    radius: 11
                    color: theme.field
                    border.width: 1
                    border.color: theme.hair

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 16
                        height: 16
                        glyph: root.platformGlyph(devRow.deviceData.platform)
                        ink: theme.ink
                    }
                }

                PfDot {
                    visible: Boolean(devRow.deviceData.sameAccount)
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.rightMargin: -2
                    anchors.bottomMargin: -2
                    darkMode: root.darkMode
                    status: devRow.deviceData.online ? "ok" : "neutral"
                    dotSize: 7
                    halo: false
                    outlineWidth: 2
                    outlineColor: theme.wall
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1

                Text {
                    text: root.deviceDisplayName(devRow.deviceData)
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Text {
                    text: root.groupDigits(devRow.devId)
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.features: ({ "tnum": 1 })
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }

            RowLayout {
                spacing: 6

                HomeIcon {
                    visible: Boolean(devRow.deviceData.hasUnlockSecret)
                    width: 13
                    height: 13
                    glyph: "key"
                    ink: theme.faint
                }

                PfSpinner {
                    visible: devRow.isConnecting
                    size: 14
                    strokeWidth: 1.8
                    spinColor: theme.accent
                }
            }
        }

        HoverHandler {
            id: rowHover
            cursorShape: Qt.PointingHandCursor
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.PointingHandCursor
            onClicked: (mouse) => {
                root.selectView("dev:" + devRow.devId)
                if (mouse.button === Qt.RightButton)
                    root.openDeviceContextAt(devRow.deviceData, devRow, mouse.x, mouse.y)
            }
            onDoubleClicked: (mouse) => {
                if (mouse.button === Qt.LeftButton)
                    root.connectToDeviceItem(devRow.deviceData)
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Right Main Pane (.main: left 288 .. right 0)
    // ═════════════════════════════════════════════════════════════
    Item {
        id: mainPane
        objectName: "homeMainPane"
        anchors.left: sidebarContainer.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: root.topBarOffset
        anchors.bottom: parent.bottom

        property real riseOffset: 0
        ParallelAnimation {
            id: mainPaneAnim
            NumberAnimation { target: mainPaneContent; property: "opacity"; from: 0.35; to: 1.0; duration: 220; easing.type: Easing.OutCubic }
            NumberAnimation { target: mainPane; property: "riseOffset"; from: 6; to: 0; duration: 240; easing.type: Easing.OutCubic }
        }

        Item {
            id: mainPaneContent
            anchors.fill: parent
            anchors.topMargin: mainPane.riseOffset

            // ─────────────────────────────────────────────────────
            // View A: Selected Device Detail (devDetail)
            // ─────────────────────────────────────────────────────
            ColumnLayout {
                id: devDetailView
                objectName: "deviceDetailView"
                visible: root.selectedDevice !== null
                anchors.centerIn: parent
                width: Math.min(520, parent.width - 64)
                spacing: 0

                readonly property var dev: root.selectedDevice
                readonly property bool isOfflineAccount: Boolean(dev && dev.sameAccount && !dev.online)
                readonly property bool isConnectingThis: Boolean(dev && root.sessionStarting
                    && root.connectingTargetId === root.cleanDigits(dev.deviceId))
                readonly property string devErrMsg: (dev && root.backend
                    && String(root.backend.lastSessionErrorDeviceId || "") === String(dev.deviceId))
                    ? String(root.backend.lastSessionErrorMessage || "")
                    : ""
                readonly property string devDiscMsg: (dev && root.backend
                    && String(root.backend.lastDisconnectDeviceId || "") === String(dev.deviceId))
                    ? String(root.backend.lastDisconnectReason || "")
                    : ""

                // 108x108 Hero Glass Platform Icon (.glass.big)
                Item {
                    width: 108
                    height: 108
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: 20
                    opacity: devDetailView.isOfflineAccount ? 0.7 : 1.0

                    // Accent ambient glow under hero icon
                    Loader {
                        active: !devDetailView.isOfflineAccount
                            && GraphicsInfo.api !== GraphicsInfo.Software
                            && Qt.platform.pluginName !== "offscreen"
                        x: -28
                        y: -20
                        width: parent.width + 56
                        height: parent.height + 56
                        sourceComponent: Item {
                            anchors.fill: parent
                            Item {
                                id: heroGlowItem
                                anchors.fill: parent
                                Rectangle {
                                    x: 38
                                    y: 34
                                    width: 88
                                    height: 88
                                    radius: 30
                                    color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, root.darkMode ? 0.28 : 0.20)
                                }
                            }
                            ShaderEffectSource {
                                id: heroGlowSrc
                                anchors.fill: parent
                                sourceItem: heroGlowItem
                                hideSource: true
                                visible: false
                                live: true
                            }
                            Item {
                                id: heroHoleItem
                                anchors.fill: parent
                                Rectangle {
                                    x: 28
                                    y: 20
                                    width: 108
                                    height: 108
                                    radius: theme.rBig
                                    color: "white"
                                }
                            }
                            ShaderEffectSource {
                                id: heroHoleSrc
                                anchors.fill: parent
                                sourceItem: heroHoleItem
                                hideSource: true
                                visible: false
                                live: true
                            }
                            MultiEffect {
                                anchors.fill: parent
                                source: heroGlowSrc
                                autoPaddingEnabled: false
                                blurEnabled: true
                                blurMax: 36
                                blur: 0.9
                                maskEnabled: true
                                maskInverted: true
                                maskSource: heroHoleSrc
                                maskThresholdMin: 0.5
                                maskSpreadAtMin: 1.0
                            }
                        }
                    }

                    PfGlass {
                        anchors.fill: parent
                        darkMode: root.darkMode
                        mode: "backdrop"
                        backdropSource: root.activeBackdrop
                        glassRadius: theme.rBig
                        shadowStrength: 0.55
                    }

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 46
                        height: 46
                        glyph: root.platformGlyph(devDetailView.dev ? devDetailView.dev.platform : "")
                        ink: theme.ink
                    }

                    // Rotating .conn-ring when connecting
                    PfSpinner {
                        visible: devDetailView.isConnectingThis
                        anchors.centerIn: parent
                        size: 128
                        strokeWidth: 2.2
                        spinColor: theme.accent
                    }
                }

                Text {
                    objectName: "selectedDeviceTitle"
                    text: root.deviceDisplayName(devDetailView.dev)
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: theme.sizeHeroTitle
                    font.weight: Font.Bold
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Text {
                    objectName: "selectedDeviceCode"
                    text: devDetailView.dev ? root.groupDigits(devDetailView.dev.deviceId) : ""
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 16
                    font.features: ({ "tnum": 1 })
                    horizontalAlignment: Text.AlignHCenter
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    Layout.bottomMargin: 16
                }

                PfChip {
                    objectName: "selectedDeviceStatusChip"
                    darkMode: root.darkMode
                    variant: (devDetailView.dev && devDetailView.dev.sameAccount)
                        ? (devDetailView.dev.online ? "ok" : "neutral")
                        : "neutral"
                    showDot: Boolean(devDetailView.dev && devDetailView.dev.sameAccount)
                    text: {
                        if (!devDetailView.dev)
                            return ""
                        if (devDetailView.dev.sameAccount)
                            return devDetailView.dev.online ? qsTr("在线") : qsTr("离线")
                        const ts = root.formatLastUsed(devDetailView.dev.lastUsedAt)
                        return ts.length > 0 ? (qsTr("上次连接 ") + ts) : qsTr("最近连接")
                    }
                    Layout.alignment: Qt.AlignHCenter
                }

                PfBanner {
                    objectName: "selectedDeviceErrorBanner"
                    visible: devDetailView.devErrMsg.length > 0
                    darkMode: root.darkMode
                    kind: "err"
                    text: devDetailView.devErrMsg
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: Math.min(400, devDetailView.width)
                    Layout.topMargin: 18
                }

                PfBanner {
                    objectName: "selectedDeviceDisconnectBanner"
                    visible: devDetailView.devErrMsg.length === 0 && devDetailView.devDiscMsg.length > 0
                    darkMode: root.darkMode
                    kind: "info"
                    text: devDetailView.devDiscMsg
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: Math.min(400, devDetailView.width)
                    Layout.topMargin: 18
                }

                Text {
                    visible: devDetailView.isConnectingThis
                    text: qsTr("正在连接…")
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 20
                }

                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: devDetailView.isConnectingThis ? 16 : 28
                    spacing: 12

                    PfButton {
                        objectName: "cancelDeviceConnectButton"
                        visible: devDetailView.isConnectingThis
                        darkMode: root.darkMode
                        kind: "glass"
                        text: qsTr("取消")
                        onClicked: if (root.backend) root.backend.closeRemoteSession()
                    }

                    PfButton {
                        objectName: "connectSelectedDeviceButton"
                        visible: !devDetailView.isConnectingThis
                        darkMode: root.darkMode
                        kind: "cta"
                        iconGlyph: "play"
                        iconSize: 16
                        enabled: !devDetailView.isOfflineAccount
                            && !(devDetailView.dev && devDetailView.dev.sameAccount && root.relayUnavailable)
                        text: qsTr("连接")
                        onClicked: root.connectToDeviceItem(devDetailView.dev)
                    }

                    PfButton {
                        objectName: "openUnlockSettingsButton"
                        visible: !devDetailView.isConnectingThis
                        darkMode: root.darkMode
                        kind: "glass"
                        iconGlyph: "key"
                        iconSize: 17
                        text: qsTr("解锁设置")
                        onClicked: root.openUnlockDialogFor(devDetailView.dev)
                    }

                    PfIconButton {
                        id: moreActionsBtn
                        objectName: "selectedDeviceMoreButton"
                        visible: !devDetailView.isConnectingThis
                        darkMode: root.darkMode
                        size: "big"
                        glassy: true
                        glyph: "more"
                        tooltipText: qsTr("更多")
                        onClicked: root.openDeviceContextAt(
                            devDetailView.dev,
                            moreActionsBtn,
                            moreActionsBtn.width - 220,
                            moreActionsBtn.height + 8)
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // View B: New Connection Form (newForm: 460px .glass.form)
            // ─────────────────────────────────────────────────────
            Item {
                id: newFormView
                objectName: "newConnectionFormView"
                visible: root.selectedDevice === null && root.selectedKey !== "me"
                anchors.centerIn: parent
                width: Math.min(460, parent.width - 48)
                height: formCol.implicitHeight + 56

                PfGlass {
                    anchors.fill: parent
                    darkMode: root.darkMode
                    mode: "backdrop"
                    backdropSource: root.activeBackdrop
                    glassRadius: theme.rForm
                    shadowStrength: 0.52
                }

                ColumnLayout {
                    id: formCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 28
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.bottomMargin: 20
                        spacing: 12

                        Text {
                            text: qsTr("远控伙伴设备")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: theme.sizeCardTitle
                            font.weight: Font.DemiBold
                        }

                        Item { Layout.fillWidth: true }

                        PfChip {
                            visible: root.relayUnavailable
                            darkMode: root.darkMode
                            variant: "warn"
                            showDot: true
                            text: qsTr("仅 IP 直连")
                        }

                        PfSegmented {
                            id: modeSeg
                            objectName: "connectModeSegmented"
                            visible: !root.relayUnavailable
                            darkMode: root.darkMode
                            currentValue: root.connectMode
                            options: [
                                { value: "code", label: qsTr("控制码"), objectName: "modeControlCodeTab" },
                                { value: "ip",   label: qsTr("IP 直连"), objectName: "modeDirectIpTab" }
                            ]
                            onActivated: (val) => {
                                root.connectMode = String(val)
                                root.formErrorText = ""
                                root.formErrorBadId = false
                                root.formErrorBadPair = false
                                targetField.text = ""
                            }
                        }
                    }

                    PfBanner {
                        visible: root.relayUnavailable
                        darkMode: root.darkMode
                        kind: "warn"
                        text: qsTr("中转服务器不可用，仅支持 IP 直连")
                        Layout.fillWidth: true
                        Layout.bottomMargin: 14
                    }

                    // Target ID or IP
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.bottomMargin: 14
                        spacing: 7

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 4
                            Layout.rightMargin: 2

                            Text {
                                text: root.effectiveIpMode ? qsTr("伙伴的 IP 地址") : qsTr("伙伴的控制码")
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 12
                                font.weight: Font.Medium
                            }

                            Item { Layout.fillWidth: true }

                            PfButton {
                                objectName: "formAuthQuickLink"
                                visible: !root.effectiveIpMode && !root.serverLoggedIn
                                darkMode: root.darkMode
                                kind: "link"
                                text: root.hasServerConfig ? qsTr("登录") : qsTr("去设置")
                                onClicked: {
                                    if (root.hasServerConfig)
                                        root.requestServerAuth("login")
                                    else
                                        root.requestNetworkSettings()
                                }
                            }
                        }

                        PfTextField {
                            id: targetField
                            objectName: "remoteTargetInput"
                            Layout.fillWidth: true
                            darkMode: root.darkMode
                            iconGlyph: "monitor"
                            tabularNums: true
                            error: root.formErrorBadId
                            enabled: !root.sessionStarting
                            placeholderText: root.effectiveIpMode ? "192.168.1.10" : qsTr("输入 9 位控制码")
                            maximumLength: root.effectiveIpMode ? 64 : 11
                            onTextEdited: {
                                root.formErrorText = ""
                                root.formErrorBadId = false
                                if (!root.effectiveIpMode) {
                                    const formatted = root.groupDigits(text)
                                    if (formatted !== text)
                                        text = formatted
                                }
                            }
                            onAccepted: pairField.forceInputFocus()
                        }
                    }

                    // Pairing code
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.bottomMargin: 14
                        spacing: 7

                        Text {
                            text: qsTr("伙伴的配对码")
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.Medium
                            Layout.leftMargin: 4
                        }

                        PfTextField {
                            id: pairField
                            objectName: "remotePairingInput"
                            passwordToggleObjectName: "toggleRemotePairingEyeButton"
                            Layout.fillWidth: true
                            darkMode: root.darkMode
                            iconGlyph: "key"
                            passwordField: true
                            tabularNums: true
                            maximumLength: 9
                            error: root.formErrorBadPair
                            enabled: !root.sessionStarting
                            placeholderText: qsTr("8 位配对码")
                            onTextEdited: {
                                root.formErrorText = ""
                                root.formErrorBadPair = false
                            }
                            onAccepted: root.submitNewConnection()
                        }

                        Text {
                            visible: !root.effectiveIpMode && root.serverLoggedIn
                            text: qsTr("同账号设备可留空")
                            color: theme.faint
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            Layout.leftMargin: 4
                        }
                    }

                    PfBanner {
                        objectName: "connectFormBanner"
                        visible: root.formErrorText.length > 0
                        darkMode: root.darkMode
                        kind: "err"
                        text: root.formErrorText
                        Layout.fillWidth: true
                        Layout.bottomMargin: 12
                    }

                    PfButton {
                        objectName: "connectButton"
                        darkMode: root.darkMode
                        kind: "cta"
                        wide: true
                        Layout.topMargin: 6
                        busy: root.sessionStarting
                        enabled: !root.sessionStarting
                            && (root.effectiveIpMode
                                ? targetField.text.trim().length > 0
                                : root.cleanDigits(targetField.text).length === 9)
                        trailingGlyph: root.sessionStarting ? "" : "arrow"
                        text: root.sessionStarting ? qsTr("正在连接…") : qsTr("连接")
                        onClicked: root.submitNewConnection()
                    }
                }
            }

            // ─────────────────────────────────────────────────────
            // View C: Local Host Detail (hostDetail: 620px .host)
            // ─────────────────────────────────────────────────────
            Flickable {
                id: hostDetailFlick
                objectName: "localHostDetailView"
                visible: root.selectedDevice === null && root.selectedKey === "me"
                anchors.fill: parent
                contentWidth: width
                contentHeight: Math.max(height, hostCenterWrap.implicitHeight + 56)
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                Item {
                    id: hostCenterWrap
                    width: hostDetailFlick.width
                    height: Math.max(hostDetailFlick.height, hostCol.implicitHeight + 56)
                    implicitHeight: hostCol.implicitHeight

                    ColumnLayout {
                        id: hostCol
                        anchors.centerIn: parent
                        width: Math.min(620, parent.width - 56)
                        spacing: 0

                        // .host-top
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.bottomMargin: 18
                            spacing: 16

                            Rectangle {
                                width: 56
                                height: 56
                                radius: 18
                                color: theme.field
                                border.width: 1
                                border.color: theme.hair

                                HomeIcon {
                                    anchors.centerIn: parent
                                    width: 26
                                    height: 26
                                    glyph: "monitor"
                                    ink: theme.ink
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: qsTr("本机")
                                    color: theme.muted
                                    font.family: theme.uiFont
                                    font.pixelSize: 12
                                }

                                Text {
                                    objectName: "hostDetailDeviceName"
                                    text: root.backend && root.backend.localDeviceName
                                        ? String(root.backend.localDeviceName)
                                        : "Playfast PC"
                                    color: theme.ink
                                    font.family: theme.uiFont
                                    font.pixelSize: theme.sizePageTitle
                                    font.weight: Font.Bold
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                            }

                            PfChip {
                                objectName: "hostDetailStatusChip"
                                darkMode: root.darkMode
                                variant: root.localHostStatus.dot
                                showDot: true
                                dotPulse: root.localHostStatus.pulse
                                text: root.localHostStatus.text
                            }
                        }

                        // .glass.codebox
                        Item {
                            Layout.fillWidth: true
                            implicitHeight: codeboxCol.implicitHeight + 44

                            PfGlass {
                                anchors.fill: parent
                                darkMode: root.darkMode
                                mode: "backdrop"
                                backdropSource: root.activeBackdrop
                                glassRadius: theme.rGlass
                            }

                            ColumnLayout {
                                id: codeboxCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.topMargin: 22
                                anchors.bottomMargin: 22
                                anchors.leftMargin: 24
                                anchors.rightMargin: 24
                                spacing: 0

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.bottomMargin: 6
                                    spacing: 6

                                    Text {
                                        text: qsTr("我的控制码")
                                        color: theme.muted
                                        font.family: theme.uiFont
                                        font.pixelSize: 12
                                    }

                                    PfIconButton {
                                        objectName: "copyControlCodeButton"
                                        darkMode: root.darkMode
                                        size: "sm"
                                        iconSize: 15
                                        glyph: root.hostCodeCopied ? "check" : "copy"
                                        hasCustomInk: root.hostCodeCopied
                                        customInk: theme.ok
                                        tooltipText: qsTr("复制控制码")
                                        onClicked: {
                                            if (root.backend)
                                                root.backend.copyText(String(root.backend.localDeviceId || ""))
                                            root.hostCodeCopied = true
                                            hostCopyTimer.restart()
                                            root.showIdentityNote(qsTr("控制码已复制"), false)
                                        }
                                    }

                                    Item { Layout.fillWidth: true }

                                    Text {
                                        objectName: "hostDirectIpLabel"
                                        text: qsTr("IP 直连 · ") + root.localDirectAddress
                                        color: theme.faint
                                        font.family: theme.uiFont
                                        font.pixelSize: 12
                                        font.features: ({ "tnum": 1 })

                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                if (root.backend)
                                                    root.backend.copyText(root.localDirectAddress)
                                                root.showIdentityNote(qsTr("本机 IP 已复制"), false)
                                            }
                                        }
                                    }
                                }

                                Text {
                                    objectName: "localControlCodeText"
                                    text: root.formattedLocalCode
                                    color: theme.ink
                                    font.family: theme.uiFont
                                    font.pixelSize: theme.sizeHeroCode
                                    font.weight: Font.DemiBold
                                    font.features: ({ "tnum": 1 })
                                }

                                // .inset.pairrow
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.topMargin: 16
                                    implicitHeight: pairRowInner.implicitHeight + 28
                                    radius: theme.rMe
                                    color: root.editingPairing ? theme.fieldFocus : theme.field
                                    border.width: root.editingPairing ? 1.5 : 1.0
                                    border.color: root.editingPairing ? theme.accent : theme.hair

                                    RowLayout {
                                        id: pairRowInner
                                        anchors.fill: parent
                                        anchors.leftMargin: 18
                                        anchors.rightMargin: 12
                                        anchors.topMargin: 14
                                        anchors.bottomMargin: 14
                                        spacing: 10

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 4

                                            Text {
                                                text: qsTr("配对码")
                                                color: theme.muted
                                                font.family: theme.uiFont
                                                font.pixelSize: 12
                                            }

                                            Text {
                                                objectName: "localPairingCodeText"
                                                visible: !root.editingPairing
                                                text: root.pairingRevealed ? root.formattedLocalPair : "●●●● ●●●●"
                                                color: theme.ink
                                                font.family: theme.uiFont
                                                font.pixelSize: 20
                                                font.weight: Font.DemiBold
                                                font.letterSpacing: 3.0
                                                font.features: ({ "tnum": 1 })
                                            }

                                            TextInput {
                                                id: pairEditInput
                                                objectName: "pairingInlineInput"
                                                visible: root.editingPairing
                                                Layout.fillWidth: true
                                                color: theme.ink
                                                selectionColor: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.35)
                                                selectedTextColor: theme.ink
                                                selectByMouse: true
                                                maximumLength: 8
                                                font.family: theme.monoFont
                                                font.pixelSize: 20
                                                font.weight: Font.DemiBold
                                                font.letterSpacing: 4.0
                                                font.capitalization: Font.AllUppercase
                                                onAccepted: root.commitInlinePairEdit()
                                                Keys.onEscapePressed: (event) => {
                                                    event.accepted = true
                                                    root.cancelInlinePairEdit(true)
                                                }
                                            }
                                        }

                                        PfButton {
                                            objectName: "savePairingInlineButton"
                                            visible: root.editingPairing
                                            darkMode: root.darkMode
                                            kind: "cta"
                                            size: "mini"
                                            text: qsTr("保存")
                                            onClicked: root.commitInlinePairEdit()
                                        }

                                        RowLayout {
                                            visible: !root.editingPairing
                                            spacing: 4

                                            PfIconButton {
                                                objectName: "hostTogglePairingButton"
                                                darkMode: root.darkMode
                                                glyph: root.pairingRevealed ? "eye" : "eyeoff"
                                                tooltipText: root.pairingRevealed ? qsTr("隐藏配对码") : qsTr("显示配对码")
                                                onClicked: root.pairingRevealed = !root.pairingRevealed
                                            }

                                            PfIconButton {
                                                objectName: "copyPairingCodeButton"
                                                darkMode: root.darkMode
                                                glyph: "copy"
                                                tooltipText: qsTr("复制配对码")
                                                onClicked: {
                                                    if (root.backend)
                                                        root.backend.copyText(String(root.backend.localAccessCode || ""))
                                                    root.showIdentityNote(qsTr("配对码已复制"), false)
                                                }
                                            }

                                            PfIconButton {
                                                objectName: "hostRotatePairingButton"
                                                darkMode: root.darkMode
                                                glyph: "refresh"
                                                tooltipText: qsTr("随机生成新配对码")
                                                onClicked: {
                                                    if (root.backend && root.backend.rotatePairingCode())
                                                        root.showIdentityNote(qsTr("已生成新配对码"), false)
                                                }
                                            }

                                            PfIconButton {
                                                objectName: "editPairingButton"
                                                darkMode: root.darkMode
                                                glyph: "edit"
                                                tooltipText: qsTr("编辑配对码")
                                                onClicked: root.startInlinePairEdit()
                                            }
                                        }
                                    }
                                }

                                Text {
                                    objectName: "localIdentityNote"
                                    visible: root.identityNoteText.length > 0
                                    text: root.identityNoteText
                                    color: root.identityNoteWarn ? theme.warn : theme.ok
                                    font.family: theme.uiFont
                                    font.pixelSize: 12
                                    Layout.topMargin: 10
                                    Layout.leftMargin: 4
                                }
                            }
                        }

                        // 2-column .hgrid: 被控权限 & 系统服务
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 14
                            spacing: 14

                            // Left card: 被控权限
                            Item {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.preferredWidth: 1
                                implicitHeight: permCol.implicitHeight + 32

                                PfGlass {
                                    anchors.fill: parent
                                    darkMode: root.darkMode
                                    mode: "backdrop"
                                    backdropSource: root.activeBackdrop
                                    glassRadius: theme.rHcard
                                }

                                ColumnLayout {
                                    id: permCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.topMargin: 16
                                    anchors.bottomMargin: 16
                                    anchors.leftMargin: 18
                                    anchors.rightMargin: 18
                                    spacing: 8

                                    RowLayout {
                                        spacing: 8
                                        Layout.bottomMargin: 4

                                        HomeIcon {
                                            width: 16
                                            height: 16
                                            glyph: "shield"
                                            ink: theme.ink
                                        }

                                        Text {
                                            text: qsTr("被控权限")
                                            color: theme.ink
                                            font.family: theme.uiFont
                                            font.pixelSize: 14
                                            font.weight: Font.DemiBold
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text {
                                            text: qsTr("允许远程连接")
                                            color: theme.muted
                                            font.family: theme.uiFont
                                            font.pixelSize: 12
                                            Layout.fillWidth: true
                                        }
                                        PfSwitch {
                                            objectName: "hostEnabledSwitch"
                                            darkMode: root.darkMode
                                            checked: root.hostEnabled
                                            accessibleLabel: qsTr("允许远程连接")
                                            onToggled: val => { if (root.backend) root.backend.hostEnabled = val }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        opacity: root.hostEnabled ? 1.0 : 0.45
                                        Text {
                                            text: qsTr("允许控制键盘鼠标")
                                            color: theme.muted
                                            font.family: theme.uiFont
                                            font.pixelSize: 12
                                            Layout.fillWidth: true
                                        }
                                        PfSwitch {
                                            objectName: "allowRemoteInputSwitch"
                                            darkMode: root.darkMode
                                            enabled: root.hostEnabled
                                            checked: Boolean(root.backend && root.backend.allowRemoteInput)
                                            accessibleLabel: qsTr("允许控制键盘鼠标")
                                            onToggled: val => { if (root.backend) root.backend.allowRemoteInput = val }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        opacity: root.hostEnabled ? 1.0 : 0.45
                                        Text {
                                            text: qsTr("共享系统声音")
                                            color: theme.muted
                                            font.family: theme.uiFont
                                            font.pixelSize: 12
                                            Layout.fillWidth: true
                                        }
                                        PfSwitch {
                                            objectName: "shareAudioSwitch"
                                            darkMode: root.darkMode
                                            enabled: root.hostEnabled
                                            checked: Boolean(root.backend && root.backend.shareAudio)
                                            accessibleLabel: qsTr("共享系统声音")
                                            onToggled: val => { if (root.backend) root.backend.shareAudio = val }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        opacity: root.hostEnabled ? 1.0 : 0.45
                                        Text {
                                            text: qsTr("同步剪贴板")
                                            color: theme.muted
                                            font.family: theme.uiFont
                                            font.pixelSize: 12
                                            Layout.fillWidth: true
                                        }
                                        PfSwitch {
                                            objectName: "shareClipboardSwitch"
                                            darkMode: root.darkMode
                                            enabled: root.hostEnabled
                                            checked: Boolean(root.backend && root.backend.shareClipboard)
                                            accessibleLabel: qsTr("同步剪贴板")
                                            onToggled: val => { if (root.backend) root.backend.shareClipboard = val }
                                        }
                                    }
                                }
                            }

                            // Right card: 系统服务
                            Item {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.preferredWidth: 1
                                implicitHeight: svcCol.implicitHeight + 32

                                PfGlass {
                                    anchors.fill: parent
                                    darkMode: root.darkMode
                                    mode: "backdrop"
                                    backdropSource: root.activeBackdrop
                                    glassRadius: theme.rHcard
                                }

                                ColumnLayout {
                                    id: svcCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.topMargin: 16
                                    anchors.bottomMargin: 16
                                    anchors.leftMargin: 18
                                    anchors.rightMargin: 18
                                    spacing: 10

                                    RowLayout {
                                        spacing: 8
                                        HomeIcon {
                                            width: 16
                                            height: 16
                                            glyph: "lock"
                                            ink: theme.ink
                                        }
                                        Text {
                                            text: qsTr("系统服务")
                                            color: theme.ink
                                            font.family: theme.uiFont
                                            font.pixelSize: 14
                                            font.weight: Font.DemiBold
                                        }
                                    }

                                    PfChip {
                                        darkMode: root.darkMode
                                        variant: Boolean(root.backend && root.backend.serviceManaged) ? "ok" : "neutral"
                                        showDot: true
                                        text: Boolean(root.backend && root.backend.serviceManaged) ? qsTr("运行中") : qsTr("未启用")
                                    }

                                    Text {
                                        text: qsTr("支持管理员窗口与锁屏")
                                        color: theme.muted
                                        font.family: theme.uiFont
                                        font.pixelSize: 12
                                        lineHeight: 1.5
                                        wrapMode: Text.Wrap
                                        Layout.fillWidth: true
                                    }

                                    PfButton {
                                        objectName: "hostServiceActionButton"
                                        darkMode: root.darkMode
                                        kind: Boolean(root.backend && root.backend.serviceManaged) ? "glass" : "cta"
                                        size: "sm"
                                        busy: Boolean(root.backend && root.backend.serviceActionBusy)
                                        text: Boolean(root.backend && root.backend.serviceManaged) ? qsTr("管理") : qsTr("启用")
                                        onClicked: {
                                            if (!root.backend)
                                                return
                                            if (root.backend.serviceManaged) {
                                                root.requestServiceSettings()
                                            } else if (root.backend.serviceInstallState === "stopped") {
                                                root.backend.startSystemService()
                                            } else {
                                                root.backend.installAndStartService()
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Device Context Menu (D.ctx)
    // ═════════════════════════════════════════════════════════════
    PfMenu {
        id: deviceContextMenu
        objectName: "deviceContextMenu"
        darkMode: root.darkMode
        menuWidth: 220

        PfMenuItem {
            objectName: "ctxUnlockItem"
            darkMode: root.darkMode
            iconGlyph: "key"
            text: qsTr("解锁密码")
            onTriggered: {
                const target = root.contextDevice
                deviceContextMenu.close()
                root.openUnlockDialogFor(target)
            }
        }

        PfMenuItem {
            objectName: "ctxConnectItem"
            darkMode: root.darkMode
            iconGlyph: "play"
            text: qsTr("连接")
            shortcutText: "Enter"
            enabled: Boolean(root.contextDevice
                && !(root.contextDevice.sameAccount && (!root.contextDevice.online || root.relayUnavailable)))
            onTriggered: {
                const target = root.contextDevice
                deviceContextMenu.close()
                root.connectToDeviceItem(target)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.topMargin: 4
            Layout.bottomMargin: 4
            height: 1
            color: theme.hair
        }

        PfMenuItem {
            objectName: "ctxDeleteItem"
            darkMode: root.darkMode
            iconGlyph: "trash"
            danger: true
            text: qsTr("删除设备")
            shortcutText: "Del"
            onTriggered: {
                const target = root.contextDevice
                deviceContextMenu.close()
                root.openDeleteDialogFor(target)
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // Unlock Password Dialog (D.unlock: 460px)
    // ═════════════════════════════════════════════════════════════
    PfDialog {
        id: unlockConfigDialog
        objectName: "unlockConfigDialog"
        darkMode: root.darkMode
        dialogWidth: 460
        backdropSource: root.activeBackdrop
        title: qsTr("解锁密码 · ") + root.deviceDisplayName(root.unlockDevice)
        description: qsTr("密码仅加密保存在本机。")

        PfSegmented {
            objectName: "unlockKindSegmented"
            Layout.topMargin: 18
            Layout.bottomMargin: 14
            darkMode: root.darkMode
            currentValue: root.unlockKind
            options: [
                { value: "password", label: qsTr("密码") },
                { value: "pin",      label: "PIN" }
            ]
            onActivated: val => { root.unlockKind = String(val) }
        }

        PfTextField {
            id: unlockSecretInput
            objectName: "unlockSecretInput"
            Layout.fillWidth: true
            darkMode: root.darkMode
            iconGlyph: "lock"
            passwordField: true
            error: root.unlockError.length > 0
            placeholderText: Boolean(root.unlockDevice && root.unlockDevice.hasUnlockSecret)
                ? qsTr("已保存，留空不修改")
                : (root.unlockKind === "pin" ? qsTr("远端电脑的 PIN") : qsTr("远端电脑的登录密码"))
            onTextEdited: root.unlockError = ""
            onAccepted: saveUnlockBtn.clicked()
        }

        Text {
            objectName: "unlockDialogErrorText"
            visible: root.unlockError.length > 0
            text: root.unlockError
            color: theme.err
            font.family: theme.uiFont
            font.pixelSize: 12
            Layout.topMargin: 6
            Layout.leftMargin: 4
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 16
            Layout.leftMargin: 2
            Layout.rightMargin: 2

            Text {
                text: qsTr("锁屏时自动解锁")
                color: theme.ink
                font.family: theme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSwitch {
                objectName: "unlockAutoSwitch"
                darkMode: root.darkMode
                checked: root.unlockAuto
                accessibleLabel: qsTr("锁屏时自动解锁")
                onToggled: val => { root.unlockAuto = val }
            }
        }

        actionsData: [
            PfButton {
                objectName: "clearUnlockSecretButton"
                visible: Boolean(root.unlockDevice && root.unlockDevice.hasUnlockSecret)
                darkMode: root.darkMode
                kind: "glass"
                danger: true
                size: "sm"
                text: qsTr("清除")
                onClicked: {
                    if (root.backend && root.unlockDevice)
                        root.backend.clearDeviceUnlockCredential(String(root.unlockDevice.deviceId))
                    unlockConfigDialog.open = false
                }
            },
            Item { Layout.fillWidth: true },
            PfButton {
                objectName: "cancelUnlockButton"
                darkMode: root.darkMode
                kind: "glass"
                size: "sm"
                text: qsTr("取消")
                onClicked: unlockConfigDialog.open = false
            },
            PfButton {
                id: saveUnlockBtn
                objectName: "saveUnlockButton"
                darkMode: root.darkMode
                kind: "cta"
                size: "sm"
                text: qsTr("保存")
                onClicked: {
                    if (!root.unlockDevice || !root.backend)
                        return
                    const secret = unlockSecretInput.text
                    const hasSaved = Boolean(root.unlockDevice.hasUnlockSecret)
                    if (!secret.length && !hasSaved) {
                        root.unlockError = qsTr("请输入密码")
                        return
                    }
                    root.backend.saveDeviceUnlockCredential(
                        String(root.unlockDevice.deviceId),
                        secret,
                        root.unlockKind,
                        root.unlockAuto)
                    unlockConfigDialog.open = false
                }
            }
        ]
    }

    // ═════════════════════════════════════════════════════════════
    // Delete Device Dialog (D.del: 420px)
    // ═════════════════════════════════════════════════════════════
    PfDialog {
        id: deleteDeviceDialog
        objectName: "deleteDeviceDialog"
        darkMode: root.darkMode
        dialogWidth: 420
        backdropSource: root.activeBackdrop
        title: qsTr("删除设备")
        description: qsTr("将清除该设备的连接记录和配对码。")

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 16
            implicitHeight: delSummaryRow.implicitHeight + 24
            radius: 16
            color: theme.field
            border.width: 1
            border.color: theme.hair

            RowLayout {
                id: delSummaryRow
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 12

                Rectangle {
                    width: 40
                    height: 40
                    radius: theme.rGly
                    color: theme.field
                    border.width: 1
                    border.color: theme.hair

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 18
                        height: 18
                        glyph: root.platformGlyph(root.deleteTargetDevice ? root.deleteTargetDevice.platform : "")
                        ink: theme.ink
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        text: root.deviceDisplayName(root.deleteTargetDevice)
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }

                    Text {
                        text: root.deleteTargetDevice ? root.groupDigits(root.deleteTargetDevice.deviceId) : ""
                        color: theme.muted
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.features: ({ "tnum": 1 })
                    }
                }
            }
        }

        actionsData: [
            Item { Layout.fillWidth: true },
            PfButton {
                objectName: "cancelDeleteDeviceButton"
                darkMode: root.darkMode
                kind: "glass"
                size: "sm"
                text: qsTr("取消")
                onClicked: deleteDeviceDialog.open = false
            },
            PfButton {
                objectName: "confirmDeleteDeviceButton"
                darkMode: root.darkMode
                kind: "cta"
                danger: true
                size: "sm"
                text: qsTr("删除")
                onClicked: {
                    if (root.backend && root.deleteTargetDevice) {
                        const delId = String(root.deleteTargetDevice.deviceId)
                        root.backend.removeDevice(delId)
                        if (root.selectedKey === "dev:" + delId)
                            root.userChoseView = false
                    }
                    deleteDeviceDialog.open = false
                    root.syncDefaultSelection()
                }
            }
        ]
    }

    // ═════════════════════════════════════════════════════════════
    // Pairing Code Expired Dialog (D.pairExpired: 440px)
    // ═════════════════════════════════════════════════════════════
    PfDialog {
        id: pairExpiredDialog
        objectName: "pairExpiredDialog"
        darkMode: root.darkMode
        dialogWidth: 440
        backdropSource: root.activeBackdrop
        open: root.pairExpiredId.length > 0
        title: qsTr("配对码已失效")
        description: qsTr("请重新输入。")
        onOpenChanged: {
            if (open) {
                expiredPairInput.text = ""
                Qt.callLater(() => expiredPairInput.forceInputFocus())
            }
        }
        onClosed: {
            if (root.backend && typeof root.backend.dismissPairExpired === "function")
                root.backend.dismissPairExpired()
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 16
            Layout.bottomMargin: 14
            implicitHeight: expSummaryRow.implicitHeight + 24
            radius: 16
            color: theme.field
            border.width: 1
            border.color: theme.hair

            RowLayout {
                id: expSummaryRow
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 12

                Rectangle {
                    width: 40
                    height: 40
                    radius: theme.rGly
                    color: theme.field
                    border.width: 1
                    border.color: theme.hair

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 18
                        height: 18
                        glyph: root.platformGlyph(root.pairExpiredDevice ? root.pairExpiredDevice.platform : "")
                        ink: theme.ink
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        text: root.deviceDisplayName(root.pairExpiredDevice)
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }

                    Text {
                        text: root.groupDigits(root.pairExpiredId)
                        color: theme.muted
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.features: ({ "tnum": 1 })
                    }
                }
            }
        }

        PfTextField {
            id: expiredPairInput
            objectName: "pairExpiredInput"
            Layout.fillWidth: true
            darkMode: root.darkMode
            iconGlyph: "key"
            tabularNums: true
            maximumLength: 9
            placeholderText: qsTr("8 位配对码")
            onAccepted: reconnectExpiredBtn.clicked()
        }

        actionsData: [
            Item { Layout.fillWidth: true },
            PfButton {
                objectName: "cancelPairExpiredButton"
                darkMode: root.darkMode
                kind: "glass"
                size: "sm"
                text: qsTr("取消")
                onClicked: {
                    if (root.backend && typeof root.backend.dismissPairExpired === "function")
                        root.backend.dismissPairExpired()
                }
            },
            PfButton {
                id: reconnectExpiredBtn
                objectName: "confirmPairExpiredButton"
                darkMode: root.darkMode
                kind: "cta"
                size: "sm"
                enabled: root.cleanAlphaNum(expiredPairInput.text).length === 8
                text: qsTr("连接")
                onClicked: {
                    const cleanCode = root.cleanAlphaNum(expiredPairInput.text)
                    if (cleanCode.length === 8 && root.backend)
                        root.backend.updateDevicePairingCodeAndReconnect(root.pairExpiredId, cleanCode)
                }
            }
        ]
    }
}
