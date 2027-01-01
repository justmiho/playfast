pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

FocusScope {
    id: page
    required property var backend
    required property bool darkMode
    required property color accent

    readonly property color panel: darkMode ? "#19191c" : "#ffffff"
    readonly property color inset: darkMode ? "#202024" : "#f6f7fa"
    readonly property color well: darkMode ? "#131315" : "#f1f3f7"
    readonly property color line: darkMode ? "#303036" : "#dce0e6"
    readonly property color ink: darkMode ? "#f2f3f6" : "#20252d"
    readonly property color muted: darkMode ? "#a7a9b4" : "#5d6572"
    readonly property color localFocusColor: darkMode ? "#79aaff" : "#3168bb"
    readonly property color localButtonHover: darkMode ? "#2a2a30" : "#e7ebf1"
    readonly property color accentInk: contrastingInk(accent)
    readonly property color success: darkMode ? "#67da96" : "#167642"
    readonly property color caution: darkMode ? "#f5c542" : "#9a6700"
    readonly property color cautionFill: darkMode ? "#f5c542" : "#eab308"
    readonly property color warning: darkMode ? "#ffab9b" : "#ac392d"
    readonly property color popupBg: darkMode ? "#1b1b20" : "#ffffff"
    readonly property color popupBorder: darkMode ? "#32323b" : "#d5dae3"
    readonly property color dangerInk: darkMode ? "#ff7b72" : "#c6372c"
    readonly property color dangerFill: darkMode ? "#cf3d32" : "#c9372c"
    readonly property color dangerHover: darkMode ? "#dc4b40" : "#d84439"
    readonly property color dangerDown: darkMode ? "#b53228" : "#b02d23"
    readonly property var history: backend.recentDevices
    readonly property bool ready: backend.hostState === "ready" || backend.hostState === "connected"
    readonly property bool hostActive: backend.hostState === "starting" || ready
    readonly property bool relayOnline: Boolean(backend.signalingOnline)
    readonly property string configuredServer: backend.serverAddress ? backend.serverAddress : ""
    readonly property bool hasConfiguredServer: backend
        ? (backend.hasServerConfig !== undefined ? Boolean(backend.hasServerConfig) : configuredServer.length > 0)
        : false
    property int relayTimeoutMs: 5000
    property bool relayTimedOut: false
    readonly property bool relayConnecting: hostActive && !relayOnline && !relayTimedOut
    readonly property bool relayUnavailable: hostActive && !relayOnline && relayTimedOut
    onConfiguredServerChanged: relayTimedOut = false
    onHasConfiguredServerChanged: relayTimedOut = false
    readonly property string localDirectAddress: {
        const addr = backend.primaryAddress ? backend.primaryAddress : ""
        if (!addr.length)
            return ""
        const port = backend.hostPort || 36880
        return port === 36880 ? addr : (addr + ":" + port)
    }
    property bool editingPairing: false
    property bool pairingVisible: false
    property bool remotePairingVisible: false
    property bool directIpMode: false
    property string pendingDevice: ""
    property string contextDeviceId: ""
    property string contextDeviceName: ""
    property string contextDevicePlatform: ""
    property string pendingDeleteDeviceId: ""
    property string pendingDeleteHostName: ""
    property string pendingDeletePlatform: ""
    property string unlockEditDeviceId: ""
    property string unlockEditHostName: ""
    property bool unlockEditHasSecret: false
    property string unlockEditKind: "password"
    property bool unlockEditAutoUnlock: true
    property bool unlockEditShowSecret: false
    property string unlockEditFeedback: ""

    onVisibleChanged: {
        if (!visible)
            closeDevicePopups()
    }
    onHistoryChanged: {
        if (deviceContextMenu.visible && !hasHistoryDevice(contextDeviceId))
            deviceContextMenu.close()
        if (deleteConfirmDialog.visible && !hasHistoryDevice(pendingDeleteDeviceId))
            deleteConfirmDialog.close()
        if (unlockConfigDialog.visible && !hasHistoryDevice(unlockEditDeviceId))
            unlockConfigDialog.close()
    }

    onRelayOnlineChanged: {
        if (relayOnline)
            relayTimedOut = false
    }
    onHostActiveChanged: {
        if (!hostActive)
            relayTimedOut = false
    }
    onDirectIpModeChanged: {
        if (directIpMode && typeof backend.refreshLocalAddresses === "function")
            backend.refreshLocalAddresses()
    }

    function contrastingInk(fill: color): color {
        const linear = value => value <= 0.04045 ? value / 12.92 : Math.pow((value + 0.055) / 1.055, 2.4)
        const luminance = 0.2126 * linear(fill.r) + 0.7152 * linear(fill.g) + 0.0722 * linear(fill.b)
        return luminance > 0.179 ? "black" : "white"
    }

    function secondaryTint(button) {
        return Qt.alpha(accent, !button.enabled ? 0 : button.down ? 0.30 : button.hovered ? 0.20 : 0)
    }

    function grouped(value) { return value.replace(/(\d{3})(?=\d)/g, "$1 ") }

    function normalizedControlCode(value) { return value.replace(/\s+/g, "") }

    function validControlCode(value) {
        const digits = normalizedControlCode(value)
        return /^[0-9]{9,32}$/.test(digits) && !/^0+$/.test(digits)
    }

    function formatTarget(value) { return /^[0-9]+$/.test(value) ? grouped(value) : value }

    function validDirectIp(value) {
        const trimmed = value.trim()
        const parts = trimmed.split(":")
        if (parts.length > 2)
            return false
        if (!/^(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(?:\.(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)){3}$/.test(parts[0])
                || parts[0] === "0.0.0.0")
            return false
        if (parts.length === 2) {
            if (!/^[1-9]\d{0,4}$/.test(parts[1]))
                return false
            const port = Number(parts[1])
            if (port < 1 || port > 65535)
                return false
        }
        return true
    }

    function setDirectIpMode(enabled) {
        if (relayUnavailable && !enabled)
            return
        if (directIpMode === enabled)
            return
        directIpMode = enabled
        if (!pendingDevice.length)
            connectionNote.text = ""
        if (enabled)
            remoteIp.forceActiveFocus()
        else
            remoteId.forceActiveFocus()
    }

    function localMessage(message, tone) {
        notice.text = message
        notice.color = tone
        clearNotice.restart()
    }

    function beginEdit() {
        clearNotice.stop()
        notice.text = ""
        editor.text = backend.localAccessCode.toUpperCase()
        editingPairing = true
        editor.forceActiveFocus()
        editor.selectAll()
    }

    function finishEdit(commit) {
        if (!editingPairing)
            return
        const draft = editor.text.toUpperCase()
        editingPairing = false
        if (!commit || draft === backend.localAccessCode.toUpperCase())
            return
        if (!/^[A-Z0-9]{8}$/.test(draft)) {
            localMessage(qsTr("不足八位，已保留原配对码"), muted)
        } else if (backend.updatePairingCode(draft)) {
            localMessage(qsTr("配对码已更新"), success)
        }
    }

    function requestConnection(savedId) {
        if (pendingDevice.length || (savedId && relayUnavailable) || (!savedId && !connectButton.enabled))
            return
        if (savedId) {
            directIpMode = false
            remoteId.text = savedId
            remoteCode.clear()
        }
        const target = savedId || (directIpMode ? remoteIp.text.trim() : remoteId.rawCode)
        pendingDevice = target
        connectionNote.text = ""
        if (savedId)
            backend.reconnectDevice(savedId)
        else
            backend.connectTo(target, remoteCode.text.toUpperCase())
    }

    function hasHistoryDevice(deviceId) {
        if (!deviceId || !history || !history.length)
            return false
        for (let i = 0; i < history.length; ++i) {
            if (history[i].deviceId === deviceId)
                return true
        }
        return false
    }

    function platformGlyph(platform) {
        const value = platform ? String(platform).trim().toLowerCase() : ""
        if (value === "windows" || value === "win" || value === "win32")
            return "windows"
        if (value === "macos" || value === "mac" || value === "osx" || value === "darwin")
            return "macos"
        if (value === "android")
            return "android"
        if (value === "ios" || value === "ipados" || value === "iphoneos")
            return "ios"
        return "device"
    }

    function closeDevicePopups() {
        deviceContextMenu.close()
        deleteConfirmDialog.close()
        unlockConfigDialog.close()
        if (editorContextMenu.visible)
            editorContextMenu.close()
    }

    function openUnlockConfigDialog(deviceId, hostName, hasSecret, unlockKind, autoUnlock) {
        if (!deviceId || !deviceId.length)
            return
        deviceContextMenu.close()
        deleteConfirmDialog.close()
        unlockEditDeviceId = deviceId
        unlockEditHostName = hostName && hostName.length ? hostName : qsTr("远程设备")
        unlockEditHasSecret = Boolean(hasSecret)
        unlockEditKind = (unlockKind === "pin") ? "pin" : "password"
        unlockEditAutoUnlock = (autoUnlock !== undefined) ? Boolean(autoUnlock) : true
        unlockEditShowSecret = false
        unlockEditFeedback = ""
        unlockSecretInput.text = ""
        unlockConfigDialog.open()
        Qt.callLater(() => unlockSecretInput.forceActiveFocus())
    }

    function openDeviceContextMenu(deviceId, hostName, platform, sourceItem, localPos) {
        if (!deviceId || !deviceId.length)
            return
        finishEdit(true)
        deleteConfirmDialog.close()
        contextDeviceId = deviceId
        contextDeviceName = hostName && hostName.length ? hostName : qsTr("远程设备")
        contextDevicePlatform = platform ? String(platform) : ""
        const mapped = sourceItem.mapToItem(page, localPos.x, localPos.y)
        const menuW = Math.max(deviceContextMenu.implicitWidth, 132)
        const menuH = Math.max(deviceContextMenu.implicitHeight, 42)
        const clampedX = mapped.x + menuW > page.width - 8
            ? Math.max(8, Math.min(mapped.x - menuW, page.width - menuW - 8))
            : Math.max(8, Math.min(mapped.x, page.width - menuW - 8))
        const clampedY = mapped.y + menuH > page.height - 8
            ? Math.max(8, Math.min(mapped.y - menuH, page.height - menuH - 8))
            : Math.max(8, Math.min(mapped.y, page.height - menuH - 8))
        deviceContextMenu.x = Math.round(clampedX)
        deviceContextMenu.y = Math.round(clampedY)
        deviceContextMenu.open()
    }

    function requestDeleteDevice(deviceId, hostName, platform) {
        if (!deviceId || !deviceId.length)
            return
        deviceContextMenu.close()
        pendingDeleteDeviceId = deviceId
        pendingDeleteHostName = hostName && hostName.length ? hostName : qsTr("远程设备")
        pendingDeletePlatform = platform ? String(platform) : ""
        deleteConfirmDialog.open()
    }

    function confirmDeviceDeletion() {
        const deviceId = pendingDeleteDeviceId
        deleteConfirmDialog.close()
        if (deviceId.length && typeof backend.removeDevice === "function")
            backend.removeDevice(deviceId)
    }

    Connections {
        target: page.backend
        function onSessionError(host, message) {
            if (page.pendingDevice.length && host !== page.pendingDevice)
                return
            page.pendingDevice = ""
            connectionNote.color = page.warning
            connectionNote.text = message
            if (scroll.contentY > 0)
                scroll.contentY = 0
        }
        function onSessionAuthenticated(deviceId) {
            if (page.pendingDevice.length && deviceId !== page.pendingDevice)
                return
            page.pendingDevice = ""
            connectionNote.color = page.success
            connectionNote.text = qsTr("已连接到 %1").arg(page.formatTarget(deviceId))
        }
        function onRemoteSessionClosed() {
            page.pendingDevice = ""
        }
        function onIdentityError(message) { page.localMessage(message, page.warning) }
    }
    Timer { id: clearNotice; interval: 3000; onTriggered: notice.text = "" }
    Timer {
        id: relayConnectTimer
        objectName: "relayConnectTimer"
        interval: page.relayTimeoutMs
        running: page.hostActive && !page.relayOnline && !page.relayTimedOut
        onTriggered: {
            if (page.hostActive && !page.relayOnline) {
                page.relayTimedOut = true
                page.directIpMode = true
                if (!page.pendingDevice.length)
                    connectionNote.text = ""
            }
        }
    }

    component Caption: Text {
        color: page.muted
        font.pixelSize: 13
        verticalAlignment: Text.AlignVCenter
    }
    component Heading: Text {
        color: page.ink
        font.pixelSize: 21
        font.weight: Font.DemiBold
        elide: Text.ElideRight
    }
    component RemoteTextField: TextField {
        id: remoteInput
        Layout.fillWidth: true
        selectByMouse: true
        font.pixelSize: 17
        color: page.ink
        selectionColor: page.accent
        selectedTextColor: page.accentInk
        placeholderTextColor: Qt.alpha(page.muted, 0.72)
        leftPadding: 14
        rightPadding: 14
        cursorDelegate: Rectangle { width: 1; color: page.accent }
        ContextMenu.menu: AppTextContextMenu {
            targetField: remoteInput
            darkMode: page.darkMode
        }
        background: Rectangle {
            radius: 10
            color: page.darkMode ? page.well : page.panel
            border.width: 1
            border.color: remoteInput.activeFocus ? page.accent : page.line
            Rectangle {
                objectName: "focusRing"
                visible: remoteInput.activeFocus
                anchors.fill: parent
                anchors.margins: -3
                radius: 13
                color: "transparent"
                border.width: 2
                border.color: Qt.alpha(page.accent, page.darkMode ? 0.45 : 0.35)
            }
        }
    }
    component Card: Rectangle {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.preferredHeight: 352
        radius: 18
        color: page.panel
        border.color: page.line
    }
    component LocalIconButton: ToolButton {
        id: action
        required property string glyph
        required property string description
        implicitWidth: 30
        implicitHeight: 30
        focusPolicy: Qt.TabFocus
        Accessible.name: description
        ToolTip.visible: hovered
        ToolTip.delay: 450
        ToolTip.text: description
        contentItem: Item {
            HomeIcon { anchors.centerIn: parent; glyph: action.glyph; ink: action.enabled ? page.muted : page.line }
        }
        background: Rectangle {
            radius: 6
            color: action.down || action.hovered ? page.localButtonHover : "transparent"
            border.color: action.visualFocus ? page.localFocusColor : "transparent"
        }
    }

    TapHandler {
        onTapped: (eventPoint) => {
            if (!page.editingPairing) return
            for (const item of [editor, pencil, refresh]) {
                const point = item.mapFromItem(page, eventPoint.position.x, eventPoint.position.y)
                if (item.contains(point)) return
            }
            page.finishEdit(true)
        }
    }

    AppToolTipStyle { darkMode: page.darkMode }

    Flickable {
        id: scroll
        anchors.fill: parent
        clip: true
        contentHeight: body.y + body.implicitHeight + 30
        flickableDirection: Flickable.VerticalFlick
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        onContentYChanged: {
            if (deviceContextMenu.visible)
                deviceContextMenu.close()
        }

        ColumnLayout {
            id: body
            width: Math.min(1120, scroll.width - (scroll.width < 780 ? 36 : 80))
            x: (scroll.width - width) / 2
            y: 18
            spacing: 0

            GridLayout {
                Layout.fillWidth: true
                columns: scroll.width >= 820 ? 2 : 1
                columnSpacing: 16
                rowSpacing: 14

                Card {
                    Layout.minimumHeight: 352
                    Layout.preferredHeight: remoteCard.Layout.preferredHeight
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 22
                        spacing: 0
                        RowLayout {
                            id: localHeader
                            Layout.fillWidth: true
                            spacing: 10
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 64
                                spacing: 2
                                Caption { text: qsTr("本机") }
                                Heading { Layout.fillWidth: true; text: page.backend.localDeviceName || qsTr("本机设备") }
                            }
                            Rectangle {
                                id: statusBadge
                                objectName: "localStatusBadge"
                                readonly property color tone: {
                                    if (page.backend.hostState === "connected")
                                        return page.success
                                    if (page.backend.hostState === "error")
                                        return page.warning
                                    if (page.relayUnavailable)
                                        return page.caution
                                    if (page.backend.hostState === "ready" && page.relayOnline)
                                        return page.success
                                    return page.muted
                                }
                                readonly property color pillFill: page.relayUnavailable
                                    ? Qt.alpha(page.cautionFill, page.darkMode ? 0.16 : 0.20)
                                    : Qt.alpha(tone, 0.12)
                                Layout.maximumWidth: Math.max(120, localHeader.width - 74)
                                implicitWidth: Math.min(Layout.maximumWidth, statusText.implicitWidth + 32)
                                implicitHeight: 27
                                radius: 14
                                color: pillFill
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    spacing: 6
                                    Rectangle {
                                        Layout.alignment: Qt.AlignVCenter
                                        implicitWidth: 6; implicitHeight: 6; radius: 3
                                        color: statusBadge.tone
                                    }
                                    Text {
                                        id: statusText
                                        objectName: "localStatusText"
                                        Layout.fillWidth: true
                                        Layout.alignment: Qt.AlignVCenter
                                        font.pixelSize: 12
                                        elide: Text.ElideRight
                                        color: statusBadge.tone
                                        text: {
                                            switch (page.backend.hostState) {
                                            case "connected": return qsTr("正在被控")
                                            case "error": return page.backend.hostError || qsTr("暂不可用")
                                            case "stopped": return qsTr("已暂停被控")
                                            default:
                                                if (page.relayUnavailable)
                                                    return qsTr("中转服务器不可用，仅限IP直连模式")
                                                if (page.relayConnecting)
                                                    return qsTr("正在连接服务器…")
                                                return qsTr("可被远程控制")
                                            }
                                        }
                                    }
                                }
                                ToolTip.visible: statusHover.hovered && (statusText.truncated || page.relayUnavailable)
                                ToolTip.delay: 300
                                ToolTip.text: page.relayUnavailable && page.hasConfiguredServer
                                    ? qsTr("中转服务器未响应，正在重试。请检查地址、密钥和网络。") : statusText.text
                                HoverHandler { id: statusHover }
                            }
                        }
                        Rectangle {
                            objectName: "localControlCodeBox"
                            Layout.topMargin: 14
                            Layout.fillWidth: true
                            Layout.preferredHeight: 102
                            radius: 13
                            color: page.inset
                            border.color: page.line
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 15
                                anchors.rightMargin: 15
                                anchors.topMargin: 11
                                anchors.bottomMargin: 11
                                spacing: 0
                                RowLayout {
                                    Layout.fillWidth: true
                                    Caption {
                                        objectName: "localControlCaption"
                                        Layout.fillWidth: true
                                        text: page.directIpMode ? qsTr("本机 IP") : qsTr("控制码")
                                    }
                                    LocalIconButton {
                                        objectName: "copyControlCode"
                                        glyph: "copy"
                                        description: page.directIpMode ? qsTr("复制本机 IP") : qsTr("复制控制码")
                                        enabled: page.directIpMode ? page.localDirectAddress.length > 0 : page.backend.localDeviceId.length > 0
                                        onClicked: {
                                            if (page.directIpMode) {
                                                page.backend.copyText(page.localDirectAddress)
                                                page.localMessage(qsTr("本机 IP 已复制"), page.success)
                                            } else {
                                                page.backend.copyText(page.backend.localDeviceId)
                                                page.localMessage(qsTr("控制码已复制"), page.success)
                                            }
                                        }
                                    }
                                }
                                Text {
                                    objectName: "localControlDisplay"
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    text: page.directIpMode
                                          ? (page.localDirectAddress || qsTr("未检测到局域网 IP"))
                                          : (page.grouped(page.backend.localDeviceId) || "—")
                                    color: page.directIpMode && !page.localDirectAddress.length ? page.muted : page.ink
                                    font.pixelSize: page.directIpMode ? (page.localDirectAddress.length ? 33 : 20) : 38
                                    minimumPixelSize: 12
                                    fontSizeMode: Text.HorizontalFit
                                    font.weight: Font.Bold
                                    font.letterSpacing: page.directIpMode ? 0.6 : 1.2
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                        Rectangle {
                            objectName: "localPairingCodeBox"
                            Layout.topMargin: 10
                            Layout.fillWidth: true
                            Layout.preferredHeight: 102
                            radius: 13
                            color: page.inset
                            border.color: page.line
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 15
                                anchors.rightMargin: 15
                                anchors.topMargin: 11
                                anchors.bottomMargin: 11
                                spacing: 0
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Caption { Layout.fillWidth: true; text: qsTr("配对码") }
                                    LocalIconButton {
                                        id: toggleVisibility
                                        objectName: "togglePairingVisibility"
                                        glyph: page.pairingVisible ? "eye" : "eye-off"
                                        description: page.pairingVisible ? qsTr("隐藏配对码") : qsTr("显示配对码")
                                        enabled: page.backend.localAccessCode.length === 8
                                        onClicked: page.pairingVisible = !page.pairingVisible
                                    }
                                    LocalIconButton {
                                        id: copyPair
                                        objectName: "copyPairingCode"
                                        glyph: "copy"
                                        description: qsTr("复制配对码")
                                        enabled: page.backend.localAccessCode.length === 8
                                        onClicked: {
                                            page.backend.copyText(page.backend.localAccessCode.toUpperCase())
                                            page.localMessage(qsTr("配对码已复制"), page.success)
                                        }
                                    }
                                    LocalIconButton {
                                        id: refresh
                                        objectName: "refreshPairingCode"
                                        glyph: "refresh"; description: qsTr("随机生成新配对码")
                                        enabled: page.backend.localAccessCode.length === 8
                                        onClicked: {
                                            page.finishEdit(false)
                                            if (page.backend.rotatePairingCode()) page.localMessage(qsTr("已生成新配对码"), page.success)
                                        }
                                    }
                                    LocalIconButton {
                                        id: pencil
                                        objectName: "editPairingCode"
                                        glyph: "edit"; description: qsTr("编辑配对码")
                                        enabled: refresh.enabled
                                        onClicked: page.editingPairing ? page.finishEdit(true) : page.beginEdit()
                                    }
                                }
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Text {
                                        id: pairingDisplay
                                        objectName: "localPairingDisplay"
                                        anchors.fill: parent
                                        visible: !page.editingPairing
                                        text: page.backend.localAccessCode.length === 8
                                              ? (page.pairingVisible
                                                 ? page.backend.localAccessCode.toUpperCase().replace(/^(.{4})(.{4})$/, "$1 $2")
                                                 : "\u2022\u2022\u2022\u2022 \u2022\u2022\u2022\u2022")
                                              : "—"
                                        color: page.ink
                                        font.pixelSize: page.pairingVisible ? 34 : 30
                                        minimumPixelSize: 12
                                        fontSizeMode: Text.HorizontalFit
                                        font.weight: Font.Bold
                                        font.letterSpacing: page.pairingVisible ? 1.2 : 2.0
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    TextField {
                                        id: editor
                                        objectName: "localPairEditor"
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        height: 42
                                        visible: page.editingPairing
                                        color: page.ink
                                        selectionColor: page.localFocusColor
                                        selectedTextColor: page.contrastingInk(page.localFocusColor)
                                        horizontalAlignment: TextInput.AlignLeft
                                        leftPadding: 10
                                        rightPadding: 10
                                        font.pixelSize: 24
                                        font.weight: Font.DemiBold
                                        font.letterSpacing: 1.2
                                        maximumLength: 8
                                        validator: RegularExpressionValidator { regularExpression: /[A-Za-z0-9]{0,8}/ }
                                        inputMethodHints: Qt.ImhLatinOnly | Qt.ImhNoPredictiveText
                                        Accessible.name: qsTr("编辑本机配对码")
                                        ContextMenu.menu: AppTextContextMenu {
                                            id: editorContextMenu
                                            targetField: editor
                                            darkMode: page.darkMode
                                            onClosed: if (page.editingPairing && editor.visible) editor.forceActiveFocus()
                                        }
                                        background: Rectangle { radius: 8; color: page.well; border.color: page.localFocusColor }
                                        onTextChanged: {
                                            const upper = text.toUpperCase()
                                            if (text !== upper) {
                                                const pos = cursorPosition
                                                text = upper
                                                cursorPosition = pos
                                            }
                                        }
                                        onAccepted: page.finishEdit(true)
                                        onActiveFocusChanged: if (!activeFocus && page.editingPairing && !editorContextMenu.visible) page.finishEdit(true)
                                        Keys.onEscapePressed: page.finishEdit(false)
                                    }
                                }
                            }
                        }
                        Caption {
                            id: notice
                            objectName: "localFeedback"
                            Layout.topMargin: 8
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                        }
                        Item { Layout.fillHeight: true }
                    }
                }

                Card {
                    id: remoteCard
                    Layout.minimumHeight: 352
                    Layout.preferredHeight: Math.max(352, remoteCardColumn.implicitHeight + 44)
                    ColumnLayout {
                        id: remoteCardColumn
                        anchors.fill: parent
                        anchors.margins: 22
                        spacing: 0
                        Caption { text: qsTr("远程控制") }
                        Heading { Layout.topMargin: 2; text: qsTr("远控伙伴设备") }
                        RowLayout {
                            Layout.topMargin: 15
                            Layout.fillWidth: true
                            spacing: 8
                            Caption {
                                Layout.fillWidth: true
                                text: page.directIpMode ? qsTr("伙伴的 IP 地址") : qsTr("伙伴的控制码")
                            }
                            ToolButton {
                                id: directIpButton
                                objectName: "directIpModeButton"
                                checkable: true
                                checked: page.directIpMode
                                enabled: !page.pendingDevice.length && !page.relayUnavailable
                                focusPolicy: Qt.TabFocus
                                implicitHeight: 24
                                leftPadding: 9; rightPadding: 9; topPadding: 0; bottomPadding: 0
                                Accessible.name: qsTr("IP 直连模式")
                                ToolTip.visible: hovered
                                ToolTip.delay: 450
                                ToolTip.text: page.relayUnavailable
                                              ? qsTr("中转服务器不可用，仅限 IP 直连模式")
                                              : (page.directIpMode ? qsTr("切回控制码输入") : qsTr("切换为 IP 直连模式"))
                                contentItem: Item {
                                    implicitWidth: directIpLabelRow.implicitWidth
                                    implicitHeight: directIpLabelRow.implicitHeight
                                    opacity: directIpButton.enabled ? 1.0 : 0.72
                                    Row {
                                        id: directIpLabelRow
                                        anchors.centerIn: parent
                                        spacing: 5
                                        Rectangle {
                                            visible: directIpButton.checked
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: 6; height: 6; radius: 3
                                            color: page.relayUnavailable ? page.caution : page.accent
                                        }
                                        Text {
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: qsTr("IP 直连")
                                            font.pixelSize: 12
                                            font.weight: directIpButton.checked ? Font.DemiBold : Font.Normal
                                            color: directIpButton.checked || directIpButton.hovered ? page.ink : page.muted
                                        }
                                    }
                                }
                                background: Rectangle {
                                    radius: 12
                                    opacity: directIpButton.enabled ? 1.0 : 0.78
                                    color: directIpButton.checked
                                           ? Qt.tint(page.panel, Qt.alpha(page.relayUnavailable ? page.cautionFill : page.accent,
                                                                          directIpButton.down ? 0.26 : directIpButton.hovered ? 0.20 : 0.14))
                                           : (directIpButton.down || directIpButton.hovered ? page.inset : page.well)
                                    border.color: directIpButton.checked
                                                  ? (page.relayUnavailable ? page.caution : page.accent)
                                                  : (directIpButton.visualFocus ? page.accent : page.line)
                                }
                                onClicked: page.setDirectIpMode(!page.directIpMode)
                            }
                        }
                        Item {
                            Layout.fillWidth: true
                            Layout.topMargin: 8
                            Layout.preferredHeight: 46
                            RemoteTextField {
                                id: remoteId
                                objectName: "remoteControlCode"
                                readonly property string rawCode: page.normalizedControlCode(text)
                                property bool formatting: false
                                anchors.fill: parent
                                visible: !page.directIpMode
                                leftPadding: 42
                                font.letterSpacing: 0.4
                                placeholderText: qsTr("输入 9 位控制码")
                                maximumLength: 43
                                Accessible.name: qsTr("伙伴的控制码")
                                inputMethodHints: Qt.ImhDigitsOnly
                                HomeIcon {
                                    objectName: "remoteControlCodeIcon"
                                    anchors.left: parent.left
                                    anchors.leftMargin: 14
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 18
                                    height: 18
                                    glyph: "device"
                                    ink: remoteId.activeFocus ? page.ink : page.muted
                                }
                                Keys.onPressed: (event) => {
                                    if (event.key === Qt.Key_Backspace && selectionStart === selectionEnd
                                            && cursorPosition > 1 && text.charAt(cursorPosition - 1) === " ") {
                                        remove(cursorPosition - 2, cursorPosition)
                                        event.accepted = true
                                    } else if (event.key === Qt.Key_Delete && selectionStart === selectionEnd
                                            && cursorPosition + 1 < text.length && text.charAt(cursorPosition) === " ") {
                                        remove(cursorPosition, cursorPosition + 2)
                                        event.accepted = true
                                    }
                                }
                                onTextChanged: {
                                    if (formatting)
                                        return
                                    const digitsBefore = text.slice(0, cursorPosition).replace(/[^0-9]/g, "").length
                                    const digits = text.replace(/[^0-9]/g, "").slice(0, 32)
                                    const formatted = page.grouped(digits)
                                    if (text !== formatted) {
                                        formatting = true
                                        text = formatted
                                        const clampedBefore = Math.min(digitsBefore, digits.length)
                                        cursorPosition = clampedBefore === 0
                                            ? 0
                                            : clampedBefore + Math.floor((clampedBefore - 1) / 3)
                                        formatting = false
                                    }
                                }
                                onAccepted: remoteCode.forceActiveFocus()
                            }
                            RemoteTextField {
                                id: remoteIp
                                objectName: "remoteIpAddress"
                                anchors.fill: parent
                                visible: page.directIpMode
                                leftPadding: 42
                                placeholderText: qsTr("192.168.1.10（可选 :端口）")
                                maximumLength: 24
                                Accessible.name: qsTr("伙伴的 IP 地址")
                                inputMethodHints: Qt.ImhLatinOnly | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                                validator: RegularExpressionValidator { regularExpression: /[0-9.: ]{0,24}/ }
                                HomeIcon {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 14
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 18
                                    height: 18
                                    glyph: "device"
                                    ink: remoteIp.activeFocus ? page.ink : page.muted
                                }
                                onTextEdited: {
                                    if (text.includes(" ")) {
                                        const position = text.slice(0, cursorPosition).replace(/ /g, "").length
                                        text = text.replace(/ /g, "")
                                        cursorPosition = position
                                    }
                                }
                                onAccepted: remoteCode.forceActiveFocus()
                            }
                        }
                        RowLayout {
                            Layout.topMargin: 14
                            Layout.fillWidth: true
                            spacing: 8
                            Caption { Layout.fillWidth: true; text: qsTr("伙伴的配对码") }
                            ToolButton {
                                id: toggleRemotePairingVisibility
                                objectName: "toggleRemotePairingVisibility"
                                readonly property string glyph: page.remotePairingVisible ? "eye" : "eye-off"
                                implicitWidth: 26
                                implicitHeight: 26
                                focusPolicy: Qt.TabFocus
                                Accessible.name: page.remotePairingVisible ? qsTr("隐藏伙伴配对码") : qsTr("显示伙伴配对码")
                                ToolTip.visible: hovered
                                ToolTip.delay: 450
                                ToolTip.text: Accessible.name
                                contentItem: Item {
                                    HomeIcon {
                                        anchors.centerIn: parent
                                        glyph: toggleRemotePairingVisibility.glyph
                                        ink: page.muted
                                    }
                                }
                                background: Rectangle {
                                    radius: 6
                                    color: toggleRemotePairingVisibility.down || toggleRemotePairingVisibility.hovered
                                           ? page.inset : "transparent"
                                    border.color: toggleRemotePairingVisibility.visualFocus ? page.accent : "transparent"
                                }
                                onClicked: page.remotePairingVisible = !page.remotePairingVisible
                            }
                        }
                        RemoteTextField {
                            id: remoteCode
                            objectName: "remotePairingCode"
                            Layout.topMargin: 6
                            Layout.preferredHeight: 46
                            font.pixelSize: 16
                            placeholderText: qsTr("输入伙伴设备的八位配对码")
                            maximumLength: 16
                            Accessible.name: qsTr("伙伴的八位配对码")
                            echoMode: page.remotePairingVisible ? TextInput.Normal : TextInput.Password
                            passwordMaskDelay: 0
                            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhLatinOnly | Qt.ImhNoPredictiveText
                            onTextChanged: {
                                const before = text.slice(0, cursorPosition).replace(/[^A-Za-z0-9]/g, "").length
                                const cleaned = text.replace(/[^A-Za-z0-9]/g, "").toUpperCase().slice(0, 8)
                                if (text !== cleaned) {
                                    text = cleaned
                                    cursorPosition = Math.min(before, cleaned.length)
                                }
                            }
                            onAccepted: page.requestConnection("")
                        }
                        Caption {
                            id: connectionNote
                            objectName: "connectionFeedback"
                            Layout.topMargin: 8
                            Layout.bottomMargin: text.length ? 10 : 0
                            Layout.fillWidth: true
                            font.pixelSize: 12
                            lineHeight: 1.35
                            wrapMode: Text.Wrap
                        }
                        Item {
                            Layout.fillHeight: true
                            Layout.minimumHeight: connectionNote.text.length ? 2 : 8
                        }
                        Button {
                            id: connectButton
                            objectName: "connectButton"
                            readonly property color fill: !enabled ? page.well : down ? Qt.darker(page.accent, 1.15)
                                                          : hovered ? Qt.lighter(page.accent, 1.08) : page.accent
                            Layout.fillWidth: true; Layout.preferredHeight: 41
                            enabled: !page.pendingDevice.length
                                     && (page.directIpMode
                                         ? page.validDirectIp(remoteIp.text)
                                         : page.validControlCode(remoteId.text))
                                     && /^[A-Za-z0-9]{8}$/.test(remoteCode.text)
                            text: page.pendingDevice.length ? qsTr("正在连接…") : qsTr("连接")
                            contentItem: Text {
                                text: connectButton.text; color: connectButton.enabled ? page.contrastingInk(connectButton.fill) : page.muted
                                font.weight: Font.DemiBold; font.pixelSize: 15
                                horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 10; border.color: connectButton.visualFocus ? page.accent : page.line
                                color: connectButton.fill
                            }
                            onClicked: page.requestConnection("")
                        }
                    }
                }
            }

            RowLayout {
                Layout.topMargin: 29; Layout.fillWidth: true; spacing: 8
                Heading { text: qsTr("我的设备"); font.pixelSize: 18 }
                Rectangle {
                    implicitWidth: Math.max(22, countLabel.implicitWidth + 10); implicitHeight: 22; radius: 11
                    color: page.panel; border.color: page.line
                    Text { id: countLabel; objectName: "deviceCountLabel"; anchors.centerIn: parent; text: page.history.length; color: page.muted; font.pixelSize: 12 }
                }
                Item { Layout.fillWidth: true }
                Caption { visible: scroll.width >= 700; text: qsTr("成功连接的设备会保存在这里，点击可再次连接，右键可删除") }
            }
            Caption { objectName: "emptyDevicesCaption"; visible: !page.history.length; Layout.topMargin: 15; text: qsTr("暂无成功连接的设备") }
            Flow {
                id: historyFlow
                Layout.topMargin: 13; Layout.fillWidth: true
                visible: page.history.length > 0
                spacing: 10
                Repeater {
                    model: page.history
                    delegate: Item {
                        id: deviceSlot
                        required property var modelData
                        readonly property string displayHostName: (modelData.hostName && modelData.hostName.length)
                                                                  ? modelData.hostName
                                                                  : qsTr("远程设备")
                        width: Math.min(252, historyFlow.width)
                        height: 76

                        Button {
                            id: deviceTile
                            objectName: "device-" + deviceSlot.modelData.deviceId
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: !page.pendingDevice.length && !page.relayUnavailable
                            Accessible.name: qsTr("连接设备 %1（%2）").arg(deviceSlot.displayHostName).arg(deviceSlot.modelData.deviceId)
                            leftPadding: 13; rightPadding: 13; topPadding: 10; bottomPadding: 10
                            background: Rectangle {
                                radius: 12
                                color: Qt.tint(page.panel, page.secondaryTint(deviceTile))
                                border.color: deviceTile.visualFocus
                                              || deviceTile.hovered
                                              || (deviceContextMenu.visible && page.contextDeviceId === deviceSlot.modelData.deviceId)
                                              ? page.accent : page.line
                            }
                            contentItem: RowLayout {
                                spacing: 11
                                Rectangle {
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitWidth: 38; implicitHeight: 38; radius: 10; color: page.well; border.color: page.line
                                    HomeIcon {
                                        objectName: "devicePlatformIcon"
                                        anchors.centerIn: parent
                                        glyph: page.platformGlyph(deviceSlot.modelData.platform)
                                        ink: page.ink
                                    }
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 2
                                    Text {
                                        objectName: "deviceHostName"
                                        Layout.fillWidth: true
                                        Layout.rightMargin: 26
                                        text: deviceSlot.displayHostName
                                        elide: Text.ElideRight
                                        color: page.ink
                                        font.weight: Font.DemiBold
                                        font.pixelSize: 16
                                    }
                                    Text {
                                        objectName: "deviceControlCode"
                                        Layout.fillWidth: true
                                        text: page.grouped(deviceSlot.modelData.deviceId)
                                        elide: Text.ElideRight
                                        color: Qt.alpha(page.ink, 0.78)
                                        font.weight: Font.Medium
                                        font.pixelSize: 13
                                        font.letterSpacing: 0.4
                                    }
                                    Caption {
                                        objectName: "deviceLastConnected"
                                        Layout.fillWidth: true
                                        text: qsTr("上次连接 · %1").arg(Qt.formatDateTime(deviceSlot.modelData.lastConnected, "MM-dd HH:mm"))
                                        elide: Text.ElideRight
                                        font.pixelSize: 11
                                    }
                                }
                            }
                            onClicked: page.requestConnection(deviceSlot.modelData.deviceId)
                            Keys.onMenuPressed: page.openDeviceContextMenu(deviceSlot.modelData.deviceId,
                                                                           deviceSlot.displayHostName,
                                                                           deviceSlot.modelData.platform,
                                                                           deviceSlot,
                                                                           Qt.point(deviceSlot.width - 12, deviceSlot.height - 12))
                            Keys.onDeletePressed: page.requestDeleteDevice(deviceSlot.modelData.deviceId,
                                                                           deviceSlot.displayHostName,
                                                                           deviceSlot.modelData.platform)
                        }

                        TapHandler {
                            acceptedButtons: Qt.RightButton
                            onTapped: (eventPoint) => {
                                page.openDeviceContextMenu(deviceSlot.modelData.deviceId,
                                                           deviceSlot.displayHostName,
                                                           deviceSlot.modelData.platform,
                                                           deviceSlot,
                                                           eventPoint.position)
                            }
                        }

                        // 右上角远程解锁凭据快捷按钮（已存本地解锁密码时高亮主题色）
                        ToolButton {
                            id: deviceUnlockBtn
                            objectName: "deviceUnlockBtn-" + deviceSlot.modelData.deviceId
                            anchors.top: parent.top
                            anchors.right: parent.right
                            anchors.topMargin: 6
                            anchors.rightMargin: 6
                            implicitWidth: 24
                            implicitHeight: 24
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus
                            readonly property bool hasSecret: Boolean(deviceSlot.modelData.hasUnlockSecret)
                            ToolTip.visible: hovered
                            ToolTip.delay: 400
                            ToolTip.text: hasSecret
                                ? (deviceSlot.modelData.autoUnlock !== false
                                    ? qsTr("已保存本地解锁密码（自动解锁已开），点击管理")
                                    : qsTr("已保存本地解锁密码（手动一键解锁），点击管理"))
                                : qsTr("设置本地远程解锁密码（仅存本机）")
                            contentItem: Item {
                                HomeIcon {
                                    anchors.centerIn: parent
                                    width: 13
                                    height: 13
                                    glyph: "key"
                                    ink: deviceUnlockBtn.hasSecret ? page.accent : page.muted
                                }
                            }
                            background: Rectangle {
                                radius: 6
                                color: deviceUnlockBtn.down
                                    ? page.localButtonHover
                                    : (deviceUnlockBtn.hovered
                                        ? page.inset
                                        : (deviceUnlockBtn.hasSecret ? Qt.alpha(page.accent, 0.14) : "transparent"))
                            }
                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                            onClicked: {
                                page.openUnlockConfigDialog(deviceSlot.modelData.deviceId,
                                                            deviceSlot.displayHostName,
                                                            deviceSlot.modelData.hasUnlockSecret,
                                                            deviceSlot.modelData.unlockKind,
                                                            deviceSlot.modelData.autoUnlock)
                            }
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: deviceContextMenu
        objectName: "deviceContextMenu"
        parent: page
        padding: 5
        modal: true
        dim: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Overlay.modal: Item {}

        onOpened: contextDeleteAction.forceActiveFocus(Qt.PopupFocusReason)
        onClosed: {
            page.contextDeviceId = ""
            page.contextDeviceName = ""
            page.contextDevicePlatform = ""
        }

        background: Rectangle {
            radius: 10
            color: page.popupBg
            border.width: 1
            border.color: page.popupBorder
        }

        contentItem: ColumnLayout {
            spacing: 2

            AbstractButton {
                id: contextUnlockAction
                objectName: "contextUnlockDevice"
                Layout.fillWidth: true
                implicitWidth: Math.max(136, contextUnlockRow.implicitWidth + leftPadding + rightPadding)
                implicitHeight: 32
                leftPadding: 10
                rightPadding: 12
                topPadding: 0
                bottomPadding: 0
                hoverEnabled: true
                focusPolicy: Qt.TabFocus
                background: Rectangle {
                    radius: 7
                    color: contextUnlockAction.down ? page.localButtonHover : (contextUnlockAction.hovered ? page.inset : "transparent")
                }
                contentItem: RowLayout {
                    id: contextUnlockRow
                    spacing: 8
                    HomeIcon { width: 14; height: 14; glyph: "key"; ink: page.ink }
                    Text { text: qsTr("远程解锁密码…"); color: page.ink; font.pixelSize: 13 }
                }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
                onClicked: {
                    const id = page.contextDeviceId
                    const name = page.contextDeviceName
                    let hasSec = false
                    let kind = "password"
                    let autoU = true
                    for (let i = 0; i < page.history.length; ++i) {
                        if (page.history[i].deviceId === id) {
                            hasSec = Boolean(page.history[i].hasUnlockSecret)
                            kind = page.history[i].unlockKind || "password"
                            autoU = page.history[i].autoUnlock !== undefined ? Boolean(page.history[i].autoUnlock) : true
                            break
                        }
                    }
                    page.openUnlockConfigDialog(id, name, hasSec, kind, autoU)
                }
            }

            AbstractButton {
                id: contextDeleteAction
                objectName: "contextDeleteDevice"
                Layout.fillWidth: true
                implicitWidth: Math.max(122, contextDeleteRow.implicitWidth + leftPadding + rightPadding)
                implicitHeight: 32
                leftPadding: 10
                rightPadding: 12
                topPadding: 0
                bottomPadding: 0
                hoverEnabled: true
                focusPolicy: Qt.TabFocus
                Accessible.name: qsTr("删除设备")

                background: Rectangle {
                    radius: 6
                    color: Qt.alpha(page.dangerFill,
                                    contextDeleteAction.down
                                        ? (page.darkMode ? 0.24 : 0.16)
                                        : (contextDeleteAction.hovered
                                           ? (page.darkMode ? 0.14 : 0.10)
                                           : 0))
                    border.width: contextDeleteAction.visualFocus ? 1 : 0
                    border.color: page.dangerInk
                }

                contentItem: RowLayout {
                    id: contextDeleteRow
                    spacing: 8

                    HomeIcon {
                        Layout.alignment: Qt.AlignVCenter
                        width: 15
                        height: 15
                        glyph: "trash"
                        ink: page.dangerInk
                    }

                    Text {
                        Layout.alignment: Qt.AlignVCenter
                        text: qsTr("删除设备")
                        color: page.dangerInk
                        font.pixelSize: 13
                        font.weight: Font.Medium
                    }
                }

                HoverHandler {
                    cursorShape: Qt.PointingHandCursor
                }

                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: page.requestDeleteDevice(page.contextDeviceId, page.contextDeviceName, page.contextDevicePlatform)
            }
        }
    }

    Popup {
        id: deleteConfirmDialog
        objectName: "deleteConfirmDialog"
        parent: page
        x: Math.round((page.width - width) / 2)
        y: Math.round((page.height - height) / 2)
        width: Math.min(380, Math.max(260, page.width - 36))
        padding: 22
        modal: true
        dim: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Overlay.modal: Rectangle {
            color: page.darkMode ? Qt.rgba(0, 0, 0, 0.56) : Qt.rgba(0, 0, 0, 0.34)
        }

        onOpened: cancelDeleteButton.forceActiveFocus(Qt.PopupFocusReason)
        onClosed: {
            page.pendingDeleteDeviceId = ""
            page.pendingDeleteHostName = ""
            page.pendingDeletePlatform = ""
        }

        background: Rectangle {
            radius: 16
            color: page.panel
            border.width: 1
            border.color: page.line
        }

        contentItem: ColumnLayout {
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 36
                    implicitHeight: 36
                    radius: 10
                    color: Qt.alpha(page.dangerFill, page.darkMode ? 0.16 : 0.11)

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 18
                        height: 18
                        glyph: "trash"
                        ink: page.dangerInk
                    }
                }

                Text {
                    objectName: "deleteConfirmTitle"
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: qsTr("删除设备")
                    color: page.ink
                    font.pixelSize: 17
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
            }

            Text {
                objectName: "deleteConfirmMessage"
                Layout.topMargin: 14
                Layout.fillWidth: true
                text: qsTr("确定要从“我的设备”中删除以下设备吗？删除后将不再保留该设备的连接记录和已保存的配对码。")
                color: page.muted
                font.pixelSize: 13
                lineHeight: 1.4
                wrapMode: Text.Wrap
            }

            Rectangle {
                Layout.topMargin: 12
                Layout.fillWidth: true
                implicitHeight: summaryRow.implicitHeight + 20
                radius: 10
                color: page.inset
                border.width: 1
                border.color: page.line

                RowLayout {
                    id: summaryRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.topMargin: 10
                    anchors.bottomMargin: 10
                    spacing: 10

                    Rectangle {
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 32
                        implicitHeight: 32
                        radius: 8
                        color: page.well
                        border.color: page.line

                        HomeIcon {
                            objectName: "deleteConfirmDeviceIcon"
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            glyph: page.platformGlyph(page.pendingDeletePlatform)
                            ink: page.ink
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 2

                        Text {
                            objectName: "deleteConfirmDeviceName"
                            Layout.fillWidth: true
                            text: page.pendingDeleteHostName
                            color: page.ink
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }

                        Text {
                            objectName: "deleteConfirmDeviceCode"
                            Layout.fillWidth: true
                            text: page.grouped(page.pendingDeleteDeviceId)
                            color: page.muted
                            font.pixelSize: 12
                            font.letterSpacing: 0.4
                            elide: Text.ElideRight
                        }
                    }
                }
            }

            RowLayout {
                Layout.topMargin: 18
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: cancelDeleteButton
                    objectName: "cancelDeleteButton"
                    implicitWidth: 84
                    implicitHeight: 36
                    hoverEnabled: true
                    focusPolicy: Qt.TabFocus
                    KeyNavigation.tab: confirmDeleteButton
                    KeyNavigation.backtab: confirmDeleteButton
                    text: qsTr("取消")
                    contentItem: Text {
                        text: cancelDeleteButton.text
                        color: page.ink
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: cancelDeleteButton.down
                               ? page.localButtonHover
                               : (cancelDeleteButton.hovered ? page.inset : page.well)
                        border.width: 1
                        border.color: cancelDeleteButton.visualFocus ? page.accent : page.line
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: deleteConfirmDialog.close()
                }

                Button {
                    id: confirmDeleteButton
                    objectName: "confirmDeleteButton"
                    readonly property color fill: down
                                                  ? page.dangerDown
                                                  : (hovered ? page.dangerHover : page.dangerFill)
                    implicitWidth: 84
                    implicitHeight: 36
                    hoverEnabled: true
                    focusPolicy: Qt.TabFocus
                    KeyNavigation.tab: cancelDeleteButton
                    KeyNavigation.backtab: cancelDeleteButton
                    text: qsTr("删除")
                    contentItem: Text {
                        text: confirmDeleteButton.text
                        color: "#ffffff"
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: confirmDeleteButton.fill
                        border.width: confirmDeleteButton.visualFocus ? 1 : 0
                        border.color: page.ink
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: page.confirmDeviceDeletion()
                }
            }
        }
    }

    // 本地加密远程解锁凭据配置弹窗（Windows DPAPI 仅存本机，绝不上传或落被控端）
    Popup {
        id: unlockConfigDialog
        objectName: "unlockConfigDialog"
        parent: page
        modal: true
        dim: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        width: Math.min(420, Math.max(300, page.width - 48))
        x: Math.round((page.width - width) / 2)
        y: Math.round((page.height - height) / 2)
        padding: 20

        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, page.darkMode ? 0.56 : 0.34) }

        onClosed: {
            unlockSecretInput.text = ""
            page.unlockEditShowSecret = false
            page.unlockEditFeedback = ""
        }

        background: Rectangle {
            radius: 14
            color: page.popupBg
            border.width: 1
            border.color: page.popupBorder
        }

        contentItem: ColumnLayout {
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                HomeIcon { width: 18; height: 18; glyph: "key"; ink: page.accent }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("远程解锁设置 · %1").arg(page.unlockEditHostName)
                    color: page.ink
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("密码仅通过 Windows DPAPI 加密保存在本机并强绑定该设备证书指纹，绝不保存在远端电脑。被控端需启用 SYSTEM 系统服务才能操作锁屏。")
                color: page.muted
                font.pixelSize: 12
                lineHeight: 1.35
                wrapMode: Text.Wrap
            }

            // 凭据类型：系统密码 / Windows PIN
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { id: "password", label: qsTr("系统密码（输完回车）") },
                        { id: "pin", label: qsTr("Windows PIN 码") }
                    ]
                    delegate: AbstractButton {
                        id: kindChip
                        required property var modelData
                        readonly property bool selected: page.unlockEditKind === modelData.id
                        objectName: "unlockKind-" + modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 34
                        hoverEnabled: true
                        background: Rectangle {
                            radius: 8
                            color: kindChip.selected ? Qt.alpha(page.accent, page.darkMode ? 0.22 : 0.12) : page.well
                            border.width: kindChip.selected ? 1.5 : 1
                            border.color: kindChip.selected ? page.accent : page.line
                        }
                        contentItem: Text {
                            text: kindChip.modelData.label
                            color: kindChip.selected ? page.accent : page.ink
                            font.pixelSize: 12
                            font.weight: kindChip.selected ? Font.DemiBold : Font.Normal
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        onClicked: page.unlockEditKind = kindChip.modelData.id
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                RemoteTextField {
                    id: unlockSecretInput
                    objectName: "unlockSecretInput"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 40
                    font.pixelSize: 14
                    maximumLength: 128
                    placeholderText: page.unlockEditHasSecret
                        ? qsTr("已保存（留空保持不变，或输入新密码/PIN）")
                        : (page.unlockEditKind === "pin" ? qsTr("输入远端 Windows PIN 码") : qsTr("输入远端 Windows 登录密码"))
                    echoMode: page.unlockEditShowSecret ? TextInput.Normal : TextInput.Password
                    passwordMaskDelay: 0
                    inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                }
                ToolButton {
                    implicitWidth: 36
                    implicitHeight: 40
                    hoverEnabled: true
                    contentItem: Item {
                        HomeIcon {
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            glyph: page.unlockEditShowSecret ? "eye" : "eye-off"
                            ink: page.muted
                        }
                    }
                    background: Rectangle {
                        radius: 9
                        color: parent.hovered ? page.inset : page.well
                        border.color: page.line
                    }
                    onClicked: page.unlockEditShowSecret = !page.unlockEditShowSecret
                }
            }

            // 自动解锁开关（默认开启）
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: qsTr("连上锁屏时自动解锁"); color: page.ink; font.pixelSize: 13; font.weight: Font.Medium }
                    Text { text: qsTr("每次锁屏仅自动尝试 1 次，失败立即停止防账号锁定"); color: page.muted; font.pixelSize: 11 }
                }
                Switch {
                    id: autoUnlockSwitch
                    objectName: "autoUnlockSwitch"
                    checked: page.unlockEditAutoUnlock
                    onToggled: page.unlockEditAutoUnlock = checked
                }
            }

            Text {
                visible: page.unlockEditFeedback.length > 0
                Layout.fillWidth: true
                text: page.unlockEditFeedback
                color: page.warning
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8

                Button {
                    objectName: "clearUnlockSecretButton"
                    visible: page.unlockEditHasSecret
                    implicitHeight: 34
                    text: qsTr("清除已保存")
                    contentItem: Text {
                        text: parent.text
                        color: page.dangerInk
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 8
                        color: parent.hovered ? Qt.alpha(page.dangerFill, 0.14) : "transparent"
                        border.color: Qt.alpha(page.dangerInk, 0.45)
                    }
                    onClicked: {
                        if (typeof page.backend.clearDeviceUnlockCredential === "function")
                            page.backend.clearDeviceUnlockCredential(page.unlockEditDeviceId)
                        unlockConfigDialog.close()
                    }
                }

                Item { Layout.fillWidth: true }

                Button {
                    implicitWidth: 72
                    implicitHeight: 34
                    text: qsTr("取消")
                    contentItem: Text {
                        text: parent.text
                        color: page.ink
                        font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 8
                        color: parent.hovered ? page.inset : page.well
                        border.color: page.line
                    }
                    onClicked: unlockConfigDialog.close()
                }

                Button {
                    objectName: "saveUnlockSecretButton"
                    implicitWidth: 80
                    implicitHeight: 34
                    text: qsTr("保存")
                    contentItem: Text {
                        text: parent.text
                        color: page.contrastingInk(page.accent)
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 8
                        color: page.accent
                    }
                    onClicked: {
                        const sec = unlockSecretInput.text
                        if (!sec.length && !page.unlockEditHasSecret) {
                            page.unlockEditFeedback = qsTr("请输入解锁密码或 PIN 码")
                            return
                        }
                        if (typeof page.backend.saveDeviceUnlockCredential === "function") {
                            const ok = page.backend.saveDeviceUnlockCredential(
                                page.unlockEditDeviceId, sec, page.unlockEditKind, page.unlockEditAutoUnlock)
                            if (!ok) {
                                page.unlockEditFeedback = qsTr("密码格式无效（不能为空或超过 128 字节）")
                                return
                            }
                        }
                        unlockConfigDialog.close()
                    }
                }
            }
        }
    }
}
