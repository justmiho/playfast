import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Upstream-faithful MiniSkydive floating companion bar + drawers + reply card.
// Floats cleanly over the native SDL remote desktop viewport child HWND.
Window {
    id: win
    objectName: "agentFloatingWindow"
    required property var agent
    required property bool darkMode
    required property color accent
    property bool localDesktopMode: false
    property string targetLabel: ""
    property rect targetBounds: Qt.rect(0, 0, 0, 0)
    property bool hasSavedPos: false
    property int savedPillX: 0
    property int savedPillY: 0
    property var screenBoundsLookup: null
    property var clampPosLookup: null
    property bool quitting: false
    signal openSettingsRequested()
    signal openHistoryRequested()
    signal dismissRequested()
    signal captureExclusionSyncRequested(var windowObj, bool excluded)
    signal restorePreviousForegroundRequested()
    signal positionCommitted(int pillX, int pillY)
    signal positionResetRequested()

    // Remote mode: owned by main window via transientParent so it floats over SDL WS_CHILD without forcing global topmost.
    // Local mode: independent always-on-top native MiniSkydive floating companion bar (excluded from capture via WDA_EXCLUDEFROMCAPTURE).
    flags: localDesktopMode
        ? (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint)
        : (Qt.Tool | Qt.FramelessWindowHint)
    color: "transparent"

    readonly property color barBg: darkMode ? "#E6161B24" : "#F5FCFEFF"
    readonly property color goalBarBg: darkMode ? "#EE1E222B" : "#F7F4F8FD"
    readonly property color cardBg: darkMode ? "#EE1C222E" : "#FAFFFFFF"
    readonly property color borderColor: darkMode ? "#495064" : "#D9E3F1"
    readonly property color fgColor: darkMode ? "#FFFFFF" : "#293F59"
    readonly property color aiColor: darkMode ? "#67E8F9" : "#0369A1"
    readonly property color secondaryColor: darkMode ? "#C8D3E4" : "#47607D"
    readonly property color mutedColor: darkMode ? "#8FA0B8" : "#64748B"
    readonly property color fieldBg: darkMode ? "#1D232E" : "#F4F8FE"
    readonly property color blueColor: darkMode ? "#0A84FF" : "#007AFF"
    readonly property color roseColor: "#FF375F"
    readonly property color emeraldColor: darkMode ? "#34D399" : "#059669"
    readonly property color amberColor: darkMode ? "#FBBF24" : "#B45309"

    // Active drawer: "" | "ink" | "api" | "activity"
    property string activeDrawer: ""
    property bool editingGoal: false
    property bool userMoved: false
    property bool positionInitialized: false
    property int pillX: 0
    property int pillY: 0
    property real wavePhase: 0

    readonly property int barWidth: Math.min(
        640,
        Math.max(410, (localDesktopMode
            ? (targetBounds.width > 0 ? targetBounds.width : 1280)
            : (transientParent ? transientParent.width : 800)) - 36))
    readonly property int barHeight: 54
    readonly property int goalBarHeight: 38
    readonly property int playbookToastHeight: 34
    readonly property string currentGoalText: (agent && agent.goalText !== undefined) ? String(agent.goalText) : ""
    readonly property string currentGoalState: (agent && agent.goalState !== undefined) ? String(agent.goalState) : ""
    readonly property bool showGoalBar: editingGoal || currentGoalText.length > 0
    readonly property bool showPlaybookToast: Boolean(agent && agent.hasPlaybookToast && activeDrawer === "")
    readonly property bool showReplyCard: Boolean(agent && agent.replyText.length > 0 && activeDrawer === "")
    readonly property int topCardHeight: activeDrawer !== "" ? drawerCard.implicitHeight
                                        : (showReplyCard ? replyCard.implicitHeight : 0)
    readonly property int topGapHeight: topCardHeight > 0 ? 10 : 0
    readonly property int goalSectionHeight: showGoalBar ? (goalBarHeight + 8) : 0
    readonly property int toastSectionHeight: showPlaybookToast ? (playbookToastHeight + 8) : 0

    // Reference screen bounds for automatic up/down layout around the input bar (pillBar).
    readonly property rect activeScreenRect: {
        const cx = Math.round(pillX + barWidth * 0.5)
        const cy = Math.round(pillY + barHeight * 0.5)
        if (typeof screenBoundsLookup === "function") {
            const r = screenBoundsLookup(cx, cy)
            if (r && r.width > 0 && r.height > 0) return r
        }
        if (targetBounds.width > 0 && targetBounds.height > 0) return targetBounds
        if (transientParent && transientParent.width > 0 && transientParent.height > 0) {
            return Qt.rect(transientParent.x, transientParent.y, transientParent.width, transientParent.height)
        }
        return Qt.rect(0, 0, 1920, 1080)
    }

    // Automatically expand upward when input bar sits in lower half of screen,
    // and flip downward when dragged into upper half of screen.
    readonly property bool expandUpward: (pillY + barHeight * 0.5) >= (activeScreenRect.y + activeScreenRect.height * 0.5)
    readonly property int maxDrawerHeight: {
        const edgeMargin = 12
        const avail = expandUpward
            ? ((pillY - activeScreenRect.y) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
            : ((activeScreenRect.y + activeScreenRect.height) - (pillY + barHeight) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
        return Math.max(120, avail)
    }
    readonly property int upperStackHeight: expandUpward ? (topCardHeight + topGapHeight + toastSectionHeight + goalSectionHeight) : 0
    readonly property int lowerStackHeight: expandUpward ? 0 : (goalSectionHeight + toastSectionHeight + topGapHeight + topCardHeight)

    // Exposed live global geometry for AgentOverlayWindow subtitle auto-layout.
    readonly property rect pillScreenRect: Qt.rect(pillX, pillY, barWidth, barHeight)
    readonly property rect floatingScreenRect: Qt.rect(x, y, width, height)

    x: pillX
    y: pillY - upperStackHeight
    width: barWidth
    height: upperStackHeight + barHeight + lowerStackHeight

    onShowGoalBarChanged: {
        if (agent && agent.goalBarShown !== undefined) {
            agent.goalBarShown = showGoalBar
        }
    }
    Component.onCompleted: {
        if (agent && agent.goalBarShown !== undefined) {
            agent.goalBarShown = showGoalBar
        }
        applyInitialOrSavedPosition()
        Qt.callLater(() => captureExclusionSyncRequested(win, win.localDesktopMode))
    }

    onLocalDesktopModeChanged: {
        // Scheme A: keep the exact persistent desktop position across Local <-> Remote switches!
        if (!userMoved && !hasSavedPos) {
            repositionBottomCenter()
        } else {
            applyClampedPillPos(pillX, pillY)
        }
        Qt.callLater(() => {
            if (win.localDesktopMode && !win.quitting) {
                win.showNormal()
                win.raise()
            }
            captureExclusionSyncRequested(win, win.localDesktopMode)
        })
    }
    onTargetBoundsChanged: {
        if (!userMoved && !hasSavedPos) {
            repositionBottomCenter()
        } else if (positionInitialized) {
            applyClampedPillPos(pillX, pillY)
        }
    }

    function applyClampedPillPos(nx, ny) {
        if (typeof clampPosLookup === "function") {
            const p = clampPosLookup(Math.round(nx), Math.round(ny), barWidth, barHeight)
            if (p !== undefined && p !== null) {
                pillX = Math.round(p.x)
                pillY = Math.round(p.y)
                positionInitialized = true
                return
            }
        }
        const b = activeScreenRect
        const minX = b.x + 8
        const maxX = Math.max(minX, b.x + b.width - barWidth - 8)
        const minY = b.y + 8
        const maxY = Math.max(minY, b.y + b.height - barHeight - 8)
        pillX = Math.max(minX, Math.min(maxX, Math.round(nx)))
        pillY = Math.max(minY, Math.min(maxY, Math.round(ny)))
        positionInitialized = true
    }

    function applyInitialOrSavedPosition() {
        if (hasSavedPos) {
            userMoved = true
            applyClampedPillPos(savedPillX, savedPillY)
            return
        }
        repositionBottomCenter()
    }

    function repositionBottomCenter() {
        if (userMoved) return
        if (localDesktopMode) {
            const bx = targetBounds.width > 0 ? targetBounds.x : 0
            const by = targetBounds.height > 0 ? targetBounds.y : 0
            const bw = targetBounds.width > 0 ? targetBounds.width : 1920
            const bh = targetBounds.height > 0 ? targetBounds.height : 1080
            pillX = bx + Math.round((bw - barWidth) / 2)
            pillY = by + Math.max(48, bh - barHeight - 56)
            positionInitialized = true
            return
        }
        if (!transientParent) {
            const bx = targetBounds.width > 0 ? targetBounds.x : 0
            const by = targetBounds.height > 0 ? targetBounds.y : 0
            const bw = targetBounds.width > 0 ? targetBounds.width : 1920
            const bh = targetBounds.height > 0 ? targetBounds.height : 1080
            pillX = bx + Math.round((bw - barWidth) / 2)
            pillY = by + Math.max(48, bh - barHeight - 56)
            positionInitialized = true
            return
        }
        pillX = transientParent.x + Math.round((transientParent.width - barWidth) / 2)
        pillY = transientParent.y + Math.max(48, transientParent.height - barHeight - 24)
        positionInitialized = true
    }

    function focusInput() {
        raise()
        requestActivate()
        draftInput.forceActiveFocus()
    }

    function toggleDrawer(kind) {
        if (activeDrawer === kind) {
            activeDrawer = ""
        } else {
            activeDrawer = kind
            if (kind === "api") quickApiSync()
        }
        repositionBottomCenter()
    }

    function quickApiSync() {
        if (!agent) return
        quickDialect = agent.dialect || "deepseek"
        quickUrl.text = agent.url || ""
        quickModel.text = agent.model || ""
        quickKey.text = ""
        quickAsrMode = agent.asrMode || "local"
    }

    function submitText() {
        if (!agent) return
        const t = draftInput.text.trim()
        if (!t.length) return
        draftInput.text = ""
        agent.sendText(t)
        if (localDesktopMode) {
            Qt.callLater(() => restorePreviousForegroundRequested())
        }
    }

    function openGoalEditor(initialText) {
        activeDrawer = ""
        goalInput.text = initialText !== undefined ? initialText : currentGoalText
        editingGoal = true
        raise()
        requestActivate()
        Qt.callLater(function() {
            goalInput.forceActiveFocus()
            if (goalInput.text.length > 0) {
                goalInput.selectAll()
            }
        })
    }

    function clearAndHideGoal() {
        editingGoal = false
        goalInput.text = ""
        if (agent && typeof agent.clearGoal === "function") {
            agent.clearGoal()
        }
    }

    function commitGoalEdit(startImmediately) {
        const cleaned = goalInput.text.trim()
        editingGoal = false
        if (!cleaned.length) {
            clearAndHideGoal()
            return
        }
        if (agent && typeof agent.setGoal === "function") {
            agent.setGoal(cleaned, Boolean(startImmediately))
        }
    }

    function handleGoalButtonClicked() {
        if (!editingGoal && currentGoalText.length === 0) {
            openGoalEditor("")
        } else if (editingGoal && goalInput.text.trim().length === 0 && currentGoalText.length === 0) {
            editingGoal = false
        } else {
            openGoalEditor(currentGoalText)
        }
    }

    property string quickDialect: "deepseek"
    property string quickAsrMode: "local"

    component PillActionBtn: Rectangle {
        property string labelText: ""
        property bool primary: false
        property bool subtle: false
        property bool enabledBtn: true
        signal triggered()
        implicitHeight: 28
        implicitWidth: Math.max(56, pLbl.implicitWidth + 20)
        radius: 14
        opacity: enabledBtn ? 1.0 : 0.55
        color: primary ? (pMa.pressed ? Qt.darker(win.blueColor, 1.12) : win.blueColor)
             : (subtle ? (pMa.containsMouse ? Qt.alpha(win.fgColor, 0.10) : "transparent")
                       : (pMa.containsMouse ? Qt.alpha(win.fgColor, 0.14) : win.fieldBg))
        border.width: (primary || subtle) ? 0 : 1
        border.color: win.borderColor
        Label {
            id: pLbl
            anchors.centerIn: parent
            text: parent.labelText
            color: parent.primary ? "#FFFFFF" : (parent.subtle ? win.secondaryColor : win.fgColor)
            font.pixelSize: 12
            font.weight: parent.primary ? Font.DemiBold : Font.Normal
        }
        MouseArea {
            id: pMa
            anchors.fill: parent
            enabled: parent.enabledBtn
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: parent.triggered()
        }
    }

    onVisibleChanged: {
        if (visible) {
            if (!positionInitialized) {
                applyInitialOrSavedPosition()
            } else if (!userMoved && !hasSavedPos) {
                repositionBottomCenter()
            }
            Qt.callLater(() => captureExclusionSyncRequested(win, win.localDesktopMode))
        }
    }
    onClosing: event => {
        if (!quitting) {
            event.accepted = false
            dismissRequested()
        }
    }

    Timer {
        interval: 80
        repeat: true
        running: win.visible && Boolean(win.agent && (win.agent.liveOn || win.agent.busy))
        onTriggered: win.wavePhase += (win.agent && win.agent.statusLabel.toLowerCase() === "hearing") ? 0.55 : 0.22
    }

    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (win.editingGoal) {
                if (goalInput.text.trim().length === 0) {
                    win.clearAndHideGoal()
                } else {
                    win.editingGoal = false
                }
            } else if (win.activeDrawer !== "") {
                win.activeDrawer = ""
            } else if (win.agent) {
                win.agent.handleEscapeKey()
            }
        }
    }
    Shortcut {
        sequence: "Ctrl+Space"
        enabled: !draftInput.activeFocus && !goalInput.activeFocus
            && !quickUrl.activeFocus && !quickModel.activeFocus && !quickKey.activeFocus
        onActivated: if (win.agent) win.agent.toggleLive()
    }
    Shortcut {
        sequence: "Ctrl+,"
        onActivated: win.openSettingsRequested()
    }

    Timer {
        id: goalBlurTimer
        interval: 120
        repeat: false
        onTriggered: {
            if (!win.editingGoal || goalInput.activeFocus) return
            const cleaned = goalInput.text.trim()
            if (!cleaned.length) {
                win.clearAndHideGoal()
            } else if (cleaned !== win.currentGoalText) {
                win.commitGoalEdit(win.currentGoalState === "running")
            } else {
                win.editingGoal = false
            }
        }
    }

    component TargetBullseyeIcon: Canvas {
        id: targetCanvas
        property color strokeColor: win.secondaryColor
        implicitWidth: 16
        implicitHeight: 16
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.fillStyle = strokeColor
            ctx.lineWidth = 1.35
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            const cx = width * 0.5
            const cy = height * 0.5
            ctx.beginPath()
            ctx.arc(cx, cy, 5.8, 0, Math.PI * 2)
            ctx.stroke()
            ctx.beginPath()
            ctx.arc(cx, cy, 3.0, 0, Math.PI * 2)
            ctx.stroke()
            ctx.beginPath()
            ctx.arc(cx, cy, 1.0, 0, Math.PI * 2)
            ctx.fill()
            ctx.beginPath()
            ctx.moveTo(cx + 2.4, cy - 2.4)
            ctx.lineTo(cx + 6.0, cy - 6.0)
            ctx.moveTo(cx + 3.6, cy - 6.0)
            ctx.lineTo(cx + 6.0, cy - 6.0)
            ctx.lineTo(cx + 6.0, cy - 3.6)
            ctx.stroke()
        }
    }

    Item {
        anchors.fill: parent

        // 1. Drawer card (Ink / API Quick / Activity) — auto-placed above or below input bar
        Rectangle {
            id: drawerCard
            objectName: "agentDrawerCard"
            visible: win.activeDrawer !== ""
            x: 0
            y: win.expandUpward ? 0 : (win.barHeight + win.goalSectionHeight + win.toastSectionHeight + win.topGapHeight)
            width: win.barWidth
            height: implicitHeight
            implicitHeight: Math.min(win.maxDrawerHeight, drawerHeader.implicitHeight + drawerBody.implicitHeight + 38)
            radius: 20
            color: win.cardBg
            border.width: 1
            border.color: win.borderColor
            clip: true

            ColumnLayout {
                id: drawerContent
                anchors.fill: parent
                anchors.margins: 14
                spacing: 10

                // Drawer Header (always visible, never clipped)
                RowLayout {
                    id: drawerHeader
                    Layout.fillWidth: true
                    Label {
                        text: win.activeDrawer === "ink" ? qsTr("屏幕标注与字幕")
                            : win.activeDrawer === "api" ? qsTr("API 与模型")
                            : (win.agent && win.agent.hasActiveTask ? qsTr("正在执行") : qsTr("最近任务"))
                        color: win.blueColor
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                    PillActionBtn {
                        visible: win.activeDrawer === "activity"
                        labelText: qsTr("完整历史")
                        subtle: true
                        onTriggered: {
                            win.activeDrawer = ""
                            win.openHistoryRequested()
                        }
                    }
                    PillActionBtn {
                        visible: win.activeDrawer === "activity"
                        labelText: qsTr("隐藏悬浮条")
                        subtle: true
                        onTriggered: {
                            win.activeDrawer = ""
                            win.dismissRequested()
                        }
                    }
                    PillActionBtn {
                        labelText: "✕"
                        subtle: true
                        implicitWidth: 28
                        onTriggered: win.activeDrawer = ""
                    }
                }

                ScrollView {
                    id: drawerScroll
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    contentWidth: availableWidth

                    ColumnLayout {
                        id: drawerBody
                        width: drawerScroll.availableWidth > 0 ? drawerScroll.availableWidth : Math.max(1, drawerCard.width - 28)
                        spacing: 10

                // INK DRAWER
                RowLayout {
                    visible: win.activeDrawer === "ink"
                    Layout.fillWidth: true
                    spacing: 16
                    RowLayout {
                        spacing: 6
                        Label { text: qsTr("虚拟 AI 光标"); color: win.fgColor; font.pixelSize: 12 }
                        Switch {
                            checked: win.agent ? win.agent.virtualCursor : true
                            onToggled: if (win.agent) win.agent.setVirtualCursor(checked)
                        }
                    }
                    RowLayout {
                        spacing: 6
                        Label { text: qsTr("底部字幕"); color: win.fgColor; font.pixelSize: 12 }
                        Switch {
                            checked: win.agent ? win.agent.routeRepliesToCaptions : true
                            onToggled: if (win.agent) win.agent.setRouteRepliesToCaptions(checked)
                        }
                    }
                    Item { Layout.fillWidth: true }
                    PillActionBtn {
                        labelText: qsTr("清除标注")
                        onTriggered: if (win.agent) win.agent.clearInk()
                    }
                }

                // API QUICK DRAWER (DSH-style 1-tap Fast/Slow model pool switcher + quick inline setup)
                ColumnLayout {
                    visible: win.activeDrawer === "api"
                    Layout.fillWidth: true
                    spacing: 8

                    ColumnLayout {
                        visible: Boolean(win.agent && win.agent.fastModelPool && win.agent.fastModelPool.length > 0)
                        Layout.fillWidth: true
                        spacing: 6

                        Label {
                            text: qsTr("⚡ 快脑（主模型）")
                            color: win.secondaryColor
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }
                        Flow {
                            objectName: "floatingFastPoolFlow"
                            Layout.fillWidth: true
                            spacing: 4
                            Repeater {
                                model: (win.agent && win.agent.fastModelPool) ? win.agent.fastModelPool : []
                                PillActionBtn {
                                    objectName: "floatingFastPoolItem-" + String(modelData.key)
                                    labelText: String(modelData.label)
                                    primary: Boolean(
                                        win.agent &&
                                        String(win.agent.fastProviderId) === String(modelData.providerId) &&
                                        String(win.agent.fastModel) === String(modelData.model)
                                    )
                                    onTriggered: {
                                        if (win.agent && typeof win.agent.selectFastBrain === "function") {
                                            win.agent.selectFastBrain(String(modelData.providerId), String(modelData.model))
                                            win.quickApiSync()
                                        }
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            visible: Boolean(win.agent && !win.agent.fastIsRealtime && win.agent.slowModelPool && win.agent.slowModelPool.length > 0)
                            Layout.fillWidth: true
                            spacing: 4
                            Label {
                                text: qsTr("🧠 慢脑（规划与质检）")
                                color: win.secondaryColor
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                            Flow {
                                objectName: "floatingSlowPoolFlow"
                                Layout.fillWidth: true
                                spacing: 4
                                Repeater {
                                    model: (win.agent && win.agent.slowModelPool) ? win.agent.slowModelPool : []
                                    PillActionBtn {
                                        labelText: String(modelData.mode) === "follow_fast" ? qsTr("跟随快脑") : String(modelData.label)
                                        primary: {
                                            if (!win.agent) return false
                                            const m = String(win.agent.slowMode || "follow_fast")
                                            if (String(modelData.mode) === "follow_fast") return m !== "custom"
                                            return m === "custom" &&
                                                String(win.agent.slowProviderId) === String(modelData.providerId) &&
                                                String(win.agent.slowModel) === String(modelData.model)
                                        }
                                        onTriggered: {
                                            if (win.agent && typeof win.agent.selectSlowBrain === "function") {
                                                win.agent.selectSlowBrain(
                                                    String(modelData.mode),
                                                    String(modelData.providerId || ""),
                                                    String(modelData.model || ""),
                                                    String(win.agent.slowReasoningEffort || "low")
                                                )
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: win.borderColor }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("协议"); color: win.fgColor; font.pixelSize: 12; Layout.preferredWidth: 68 }
                        RowLayout {
                            spacing: 4
                            Repeater {
                                model: [
                                    { id: "deepseek", label: "HTTP VLM" },
                                    { id: "openai_realtime", label: "OpenAI Realtime" },
                                    { id: "gemini_live", label: "Gemini Live" }
                                ]
                                PillActionBtn {
                                    labelText: modelData.label
                                    primary: win.quickDialect === modelData.id
                                    onTriggered: {
                                        win.quickDialect = modelData.id
                                        if (modelData.id === "openai_realtime" && !quickUrl.text.trim()) {
                                            quickUrl.text = "wss://api.openai.com/v1/realtime"
                                            quickModel.text = "gpt-4o-realtime-preview"
                                        } else if (modelData.id === "gemini_live" && !quickUrl.text.trim()) {
                                            quickUrl.text = "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent"
                                            quickModel.text = "gemini-2.0-flash-live-001"
                                        }
                                    }
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("接口地址"); color: win.fgColor; font.pixelSize: 12; Layout.preferredWidth: 68 }
                        TextField {
                            id: quickUrl
                            objectName: "agentQuickUrlField"
                            Layout.fillWidth: true
                            implicitHeight: 32
                            font.pixelSize: 12
                            color: win.fgColor
                            placeholderTextColor: win.mutedColor
                            leftPadding: 10; rightPadding: 10
                            placeholderText: "https://api.example.com/v1"
                            background: Rectangle { radius: 8; color: win.fieldBg; border.width: 1; border.color: parent.activeFocus ? win.blueColor : win.borderColor }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("模型名称"); color: win.fgColor; font.pixelSize: 12; Layout.preferredWidth: 68 }
                        TextField {
                            id: quickModel
                            objectName: "agentQuickModelField"
                            Layout.fillWidth: true
                            implicitHeight: 32
                            font.pixelSize: 12
                            color: win.fgColor
                            placeholderTextColor: win.mutedColor
                            leftPadding: 10; rightPadding: 10
                            placeholderText: qsTr("输入模型 ID")
                            background: Rectangle { radius: 8; color: win.fieldBg; border.width: 1; border.color: parent.activeFocus ? win.blueColor : win.borderColor }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("API 密钥"); color: win.fgColor; font.pixelSize: 12; Layout.preferredWidth: 68 }
                        TextField {
                            id: quickKey
                            Layout.fillWidth: true
                            implicitHeight: 32
                            font.pixelSize: 12
                            color: win.fgColor
                            placeholderTextColor: win.mutedColor
                            leftPadding: 10; rightPadding: 10
                            echoMode: TextInput.Password
                            placeholderText: (win.agent && win.agent.hasApiKey) ? qsTr("已保存，留空可保留原密钥") : qsTr("输入密钥")
                            background: Rectangle { radius: 8; color: win.fieldBg; border.width: 1; border.color: parent.activeFocus ? win.blueColor : win.borderColor }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("语音识别"); color: win.fgColor; font.pixelSize: 12; Layout.preferredWidth: 68 }
                        PillActionBtn {
                            labelText: qsTr("本地识别")
                            primary: win.quickAsrMode === "local"
                            onTriggered: win.quickAsrMode = "local"
                        }
                        PillActionBtn {
                            labelText: qsTr("远程接口")
                            primary: win.quickAsrMode === "http"
                            onTriggered: win.quickAsrMode = "http"
                        }
                        Item { Layout.fillWidth: true }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        PillActionBtn {
                            labelText: qsTr("全部设置…")
                            subtle: true
                            onTriggered: {
                                win.activeDrawer = ""
                                win.openSettingsRequested()
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: win.agent ? win.agent.saveNotice : ""
                            color: (win.agent && win.agent.saveNoticeOk) ? win.emeraldColor : win.amberColor
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                        PillActionBtn {
                            labelText: (win.agent && win.agent.saving) ? qsTr("正在应用…") : qsTr("保存并应用")
                            primary: true
                            enabledBtn: !(win.agent && win.agent.saving)
                            onTriggered: {
                                if (!win.agent) return
                                win.agent.saveConfig(
                                    win.quickDialect, quickUrl.text, quickModel.text, quickKey.text, false,
                                    win.quickAsrMode, win.agent.asrProfile, win.agent.asrEndpoint,
                                    win.agent.asrModel, "", false,
                                    win.agent.captureMaxEdge, win.agent.captureJpegQuality, true
                                )
                                quickKey.text = ""
                            }
                        }
                    }
                }

                // ACTIVITY DRAWER
                ColumnLayout {
                    visible: win.activeDrawer === "activity"
                    Layout.fillWidth: true
                    spacing: 6
                    Label {
                        visible: !win.agent || win.agent.tasks.length === 0
                        text: qsTr("说出或输入指令后，任务会出现在这里。")
                        color: win.secondaryColor
                        font.pixelSize: 12
                        Layout.topMargin: 4
                        Layout.bottomMargin: 4
                    }
                    Repeater {
                        model: win.agent ? win.agent.tasks.slice(0, 4) : []
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Rectangle {
                                implicitWidth: 8; implicitHeight: 8; radius: 4
                                color: modelData.state === "active" ? "#38BDF8"
                                     : (modelData.state === "done" ? win.emeraldColor : win.roseColor)
                            }
                            Label {
                                Layout.fillWidth: true
                                text: modelData.title || ""
                                textFormat: Text.PlainText
                                color: win.fgColor
                                font.pixelSize: 13
                                font.weight: modelData.state === "active" ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                            Button {
                                visible: modelData.state === "active"
                                text: qsTr("停止")
                                flat: true
                                font.pixelSize: 11
                                onClicked: if (win.agent) win.agent.stopTask(false)
                            }
                            Button {
                                visible: modelData.state !== "active"
                                text: qsTr("重跑")
                                flat: true
                                font.pixelSize: 11
                                onClicked: if (win.agent) win.agent.rerunTask(modelData.title)
                            }
                        }
                    }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: win.borderColor }
                    Label {
                        text: qsTr("Enter 发送   ·   Ctrl + Space 语音   ·   Esc 停止   ·   Esc × 2 暂停")
                        color: win.mutedColor
                        font.pixelSize: 11
                    }
                }
                    }
                }
            }
        }

        // 2. Reply Card (when no drawer open and replyText non-empty) — auto-placed above or below input bar
        Rectangle {
            id: replyCard
            objectName: "agentReplyCard"
            visible: win.showReplyCard
            x: 0
            y: win.expandUpward ? 0 : (win.barHeight + win.goalSectionHeight + win.toastSectionHeight + win.topGapHeight)
            width: win.barWidth
            height: implicitHeight
            implicitHeight: Math.min(260, replyRow.implicitHeight + 22)
            radius: 18
            color: win.cardBg
            border.width: 1
            readonly property string effectiveRole: (win.agent && win.agent.replyRole !== undefined && String(win.agent.replyRole).length > 0)
                                                    ? String(win.agent.replyRole)
                                                    : ((win.agent && win.agent.replyWarning) ? "warning"
                                                       : ((win.agent && win.agent.replyVoice) ? "user" : "ai"))
            readonly property color roleInk: effectiveRole === "warning" ? win.amberColor
                                           : (effectiveRole === "user" ? win.fgColor : win.aiColor)
            readonly property string rolePrefix: effectiveRole === "warning" ? "⚠ "
                                               : (effectiveRole === "user" ? qsTr("你说：") : "✦ AI：")
            border.color: effectiveRole === "warning" ? win.amberColor : win.borderColor

            property int seenSeq: -1
            readonly property int currentSeq: (win.agent && win.agent.replySeq !== undefined) ? win.agent.replySeq : 0
            onCurrentSeqChanged: {
                if (visible && currentSeq !== seenSeq) {
                    seenSeq = currentSeq
                    replyFadeAnim.restart()
                }
            }
            onVisibleChanged: if (visible) replyFadeAnim.restart()
            NumberAnimation {
                id: replyFadeAnim
                target: replyCard
                property: "opacity"
                from: 0.35
                to: 1.0
                duration: 160
                easing.type: Easing.OutCubic
            }

            RowLayout {
                id: replyRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 15
                anchors.rightMargin: 10
                anchors.topMargin: 11
                spacing: 8

                ScrollView {
                    Layout.fillWidth: true
                    Layout.maximumHeight: 200
                    clip: true
                    TextArea {
                        objectName: "agentReplyTextArea"
                        readOnly: true
                        wrapMode: TextArea.Wrap
                        text: win.agent && win.agent.replyText.length > 0 ? (replyCard.rolePrefix + win.agent.replyText) : ""
                        color: replyCard.roleInk
                        font.pixelSize: 14
                        selectByMouse: true
                        background: null
                        padding: 0
                    }
                }
                ToolButton {
                    Layout.alignment: Qt.AlignTop
                    implicitWidth: 24
                    implicitHeight: 24
                    text: "✕"
                    font.pixelSize: 11
                    onClicked: if (win.agent) win.agent.clearReply()
                }
            }
        }

        // 2.3 Playbook Auto-Learned Toast Pill (`💡 已记住 [scope]：rule  [撤销]  ✕`)
        Rectangle {
            id: playbookToastBar
            objectName: "agentPlaybookToast"
            visible: win.showPlaybookToast
            x: 0
            y: win.expandUpward
                ? (win.upperStackHeight - win.goalSectionHeight - win.toastSectionHeight)
                : (win.barHeight + win.goalSectionHeight + 8)
            width: win.barWidth
            height: win.playbookToastHeight
            radius: 11
            color: win.goalBarBg
            border.width: 1
            border.color: Qt.alpha(win.emeraldColor, 0.55)

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 8
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: "💡 " + qsTr("已记住 [%1]：%2")
                        .arg(win.agent && win.agent.playbookToastLabel ? win.agent.playbookToastLabel : qsTr("全局"))
                        .arg(win.agent && win.agent.playbookToastRule ? win.agent.playbookToastRule : "")
                    color: win.fgColor
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                PillActionBtn {
                    objectName: "agentPlaybookUndoBtn"
                    labelText: qsTr("撤销")
                    subtle: true
                    onTriggered: if (win.agent && typeof win.agent.undoPlaybookToast === "function") win.agent.undoPlaybookToast()
                }
                ToolButton {
                    implicitWidth: 22
                    implicitHeight: 22
                    text: "✕"
                    font.pixelSize: 11
                    onClicked: if (win.agent && typeof win.agent.dismissPlaybookToast === "function") win.agent.dismissPlaybookToast()
                }
            }
        }

        // 2.5 Slim Goal Bar (auto-placed 8px above or below pillBar)
        Rectangle {
            id: goalBar
            objectName: "agentGoalBar"
            visible: win.showGoalBar
            x: 0
            y: win.expandUpward ? (win.upperStackHeight - win.goalSectionHeight) : (win.barHeight + 8)
            width: win.barWidth
            height: win.goalBarHeight
            radius: 11
            color: win.goalBarBg
            border.width: 1
            border.color: win.editingGoal ? win.blueColor : win.borderColor

            onVisibleChanged: if (visible) goalBarFade.restart()
            NumberAnimation {
                id: goalBarFade
                target: goalBar
                property: "opacity"
                from: 0.3
                to: 1.0
                duration: 140
                easing.type: Easing.OutCubic
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 8
                spacing: 8

                TargetBullseyeIcon {
                    Layout.alignment: Qt.AlignVCenter
                    strokeColor: (!win.editingGoal && win.currentGoalState === "running") ? win.aiColor
                               : ((!win.editingGoal && win.currentGoalState === "done") ? win.emeraldColor : win.mutedColor)
                }

                Label {
                    id: goalStatusLbl
                    objectName: "agentGoalStatusLabel"
                    visible: !win.editingGoal
                    Layout.alignment: Qt.AlignVCenter
                    text: win.currentGoalState === "running" ? qsTr("进行的目标")
                        : (win.currentGoalState === "done" ? qsTr("完成的目标") : qsTr("暂停的目标"))
                    color: win.currentGoalState === "running" ? win.aiColor
                         : (win.currentGoalState === "done" ? win.emeraldColor : win.secondaryColor)
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }

                Item {
                    visible: !win.editingGoal
                    Layout.fillWidth: true
                    implicitHeight: 28
                    Label {
                        id: goalTextLbl
                        objectName: "agentGoalTextLabel"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        text: win.currentGoalText
                        color: win.fgColor
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    MouseArea {
                        id: goalTextMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.IBeamCursor
                        onClicked: win.openGoalEditor(win.currentGoalText)
                    }
                    ToolTip.visible: goalTextMa.containsMouse && goalTextLbl.truncated
                    ToolTip.delay: 400
                    ToolTip.text: win.currentGoalText
                }

                TextField {
                    id: goalInput
                    objectName: "agentGoalInput"
                    visible: win.editingGoal
                    Layout.fillWidth: true
                    implicitHeight: 30
                    font.pixelSize: 13
                    color: win.fgColor
                    placeholderTextColor: win.mutedColor
                    placeholderText: qsTr("输入目标，回车开始…")
                    background: null
                    padding: 0
                    selectByMouse: true
                    onAccepted: win.commitGoalEdit(true)
                    onActiveFocusChanged: {
                        if (win.editingGoal && !activeFocus) {
                            goalBlurTimer.restart()
                        }
                    }
                    Keys.onPressed: event => {
                        if ((event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete) && goalInput.text.length === 0) {
                            event.accepted = true
                            win.clearAndHideGoal()
                        }
                    }
                }

                // Edit button (monochrome pen-in-box)
                Rectangle {
                    objectName: "agentGoalEditBtn"
                    visible: !win.editingGoal
                    implicitWidth: 26
                    implicitHeight: 26
                    radius: 6
                    color: editMa.containsMouse ? Qt.alpha(win.fgColor, 0.10) : "transparent"
                    Canvas {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        property color pen: editMa.containsMouse ? win.fgColor : win.mutedColor
                        onPenChanged: requestPaint()
                        onPaint: {
                            const ctx = getContext("2d")
                            ctx.reset()
                            ctx.strokeStyle = pen
                            ctx.lineWidth = 1.3
                            ctx.lineCap = "round"
                            ctx.lineJoin = "round"
                            ctx.beginPath()
                            ctx.moveTo(6.5, 2.5); ctx.lineTo(2.8, 2.5); ctx.lineTo(2.8, 11.5); ctx.lineTo(11.5, 11.5); ctx.lineTo(11.5, 7.8)
                            ctx.stroke()
                            ctx.beginPath()
                            ctx.moveTo(10.8, 2.0); ctx.lineTo(12.2, 3.4); ctx.lineTo(7.4, 8.2); ctx.lineTo(5.5, 8.6); ctx.lineTo(5.9, 6.7); ctx.closePath()
                            ctx.stroke()
                        }
                    }
                    MouseArea {
                        id: editMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.openGoalEditor(win.currentGoalText)
                    }
                    ToolTip.visible: editMa.containsMouse
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("编辑目标")
                }

                // Delete button (monochrome trash bin)
                Rectangle {
                    objectName: "agentGoalDeleteBtn"
                    implicitWidth: 26
                    implicitHeight: 26
                    radius: 6
                    color: delMa.containsMouse ? Qt.alpha(win.roseColor, 0.14) : "transparent"
                    Canvas {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        property color pen: delMa.containsMouse ? win.roseColor : win.mutedColor
                        onPenChanged: requestPaint()
                        onPaint: {
                            const ctx = getContext("2d")
                            ctx.reset()
                            ctx.strokeStyle = pen
                            ctx.lineWidth = 1.3
                            ctx.lineCap = "round"
                            ctx.lineJoin = "round"
                            ctx.beginPath()
                            ctx.moveTo(2.4, 3.8); ctx.lineTo(11.6, 3.8)
                            ctx.moveTo(5.2, 3.8); ctx.lineTo(5.2, 2.4); ctx.lineTo(8.8, 2.4); ctx.lineTo(8.8, 3.8)
                            ctx.moveTo(3.8, 3.8); ctx.lineTo(4.4, 11.6); ctx.lineTo(9.6, 11.6); ctx.lineTo(10.2, 3.8)
                            ctx.moveTo(6.0, 6.2); ctx.lineTo(6.0, 9.5)
                            ctx.moveTo(8.0, 6.2); ctx.lineTo(8.0, 9.5)
                            ctx.stroke()
                        }
                    }
                    MouseArea {
                        id: delMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            goalBlurTimer.stop()
                            win.clearAndHideGoal()
                        }
                    }
                    ToolTip.visible: delMa.containsMouse
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("删除目标")
                }

                // Play / Pause circle button
                Rectangle {
                    objectName: "agentGoalToggleBtn"
                    implicitWidth: 26
                    implicitHeight: 26
                    radius: 6
                    readonly property bool isRunningNow: !win.editingGoal && win.currentGoalState === "running"
                    color: togMa.containsMouse ? Qt.alpha(win.fgColor, 0.10) : "transparent"
                    Canvas {
                        id: togCanvas
                        anchors.centerIn: parent
                        width: 15; height: 15
                        property bool showPause: parent.isRunningNow
                        property color pen: togMa.containsMouse ? win.fgColor : (parent.isRunningNow ? win.aiColor : win.mutedColor)
                        onShowPauseChanged: requestPaint()
                        onPenChanged: requestPaint()
                        onPaint: {
                            const ctx = getContext("2d")
                            ctx.reset()
                            ctx.strokeStyle = pen
                            ctx.fillStyle = pen
                            ctx.lineWidth = 1.3
                            ctx.lineCap = "round"
                            ctx.beginPath()
                            ctx.arc(7.5, 7.5, 5.8, 0, Math.PI * 2)
                            ctx.stroke()
                            if (showPause) {
                                ctx.beginPath()
                                ctx.moveTo(6.1, 5.2); ctx.lineTo(6.1, 9.8)
                                ctx.moveTo(8.9, 5.2); ctx.lineTo(8.9, 9.8)
                                ctx.stroke()
                            } else {
                                ctx.beginPath()
                                ctx.moveTo(6.2, 5.0); ctx.lineTo(10.3, 7.5); ctx.lineTo(6.2, 10.0); ctx.closePath()
                                ctx.fill()
                            }
                        }
                    }
                    MouseArea {
                        id: togMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            goalBlurTimer.stop()
                            if (win.editingGoal) {
                                win.commitGoalEdit(true)
                            } else if (win.agent && typeof win.agent.toggleGoalRunning === "function") {
                                win.agent.toggleGoalRunning()
                            }
                        }
                    }
                    ToolTip.visible: togMa.containsMouse
                    ToolTip.delay: 450
                    ToolTip.text: parent.isRunningNow ? qsTr("暂停目标") : qsTr("开始 / 继续目标")
                }
            }
        }

        // 3. Main Floating Companion Pill Bar (fixed screen anchor at pillX, pillY)
        Rectangle {
            id: pillBar
            objectName: "agentPillBar"
            x: 0
            y: win.upperStackHeight
            width: win.barWidth
            height: win.barHeight
            radius: height / 2
            color: win.barBg
            border.width: 1
            border.color: draftInput.activeFocus ? win.blueColor : win.borderColor

            // Drag handle on bar background (uses global coordinates so midline flip never jitters)
            MouseArea {
                id: pillDragArea
                anchors.fill: parent
                property point pressGlobalPos: Qt.point(0, 0)
                property int startPillX: 0
                property int startPillY: 0
                property bool dragged: false
                onPressed: mouse => {
                    pressGlobalPos = pillDragArea.mapToGlobal(mouse.x, mouse.y)
                    startPillX = win.pillX
                    startPillY = win.pillY
                    dragged = false
                }
                onPositionChanged: mouse => {
                    if (pressed) {
                        const curGlobal = pillDragArea.mapToGlobal(mouse.x, mouse.y)
                        const dx = curGlobal.x - pressGlobalPos.x
                        const dy = curGlobal.y - pressGlobalPos.y
                        if (Math.abs(dx) >= 1 || Math.abs(dy) >= 1) {
                            win.userMoved = true
                            dragged = true
                            win.applyClampedPillPos(startPillX + dx, startPillY + dy)
                        }
                    }
                }
                onReleased: {
                    if (dragged) {
                        dragged = false
                        win.positionCommitted(win.pillX, win.pillY)
                    }
                }
                onDoubleClicked: {
                    win.userMoved = false
                    win.positionResetRequested()
                    win.repositionBottomCenter()
                }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 9
                anchors.rightMargin: 10
                spacing: 8

                // Left Status & Live Voice Pill
                Rectangle {
                    id: micPill
                    objectName: "agentMicPill"
                    implicitHeight: 36
                    implicitWidth: micRow.implicitWidth + 22
                    radius: 18
                    readonly property color badgeAccent: win.agent ? win.agent.statusColor : win.mutedColor
                    color: Qt.alpha(badgeAccent, micArea.containsMouse ? 0.24 : 0.14)
                    RowLayout {
                        id: micRow
                        anchors.centerIn: parent
                        spacing: 7

                        // Animated 4-bar waveform when liveOn, else mic_off / status dot
                        Row {
                            spacing: 2
                            visible: Boolean(win.agent && win.agent.liveOn)
                            Repeater {
                                model: [0.55, 1.0, 0.82, 0.50]
                                Rectangle {
                                    width: 2.5
                                    radius: 1.5
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: micPill.badgeAccent
                                    height: Math.max(4, Math.round(15 * modelData * (0.35 + 0.65 * Math.abs(Math.sin(win.wavePhase + index * 1.1)))))
                                }
                            }
                        }
                        Rectangle {
                            visible: !(win.agent && win.agent.liveOn)
                            implicitWidth: 8; implicitHeight: 8; radius: 4
                            color: micPill.badgeAccent
                        }
                        Label {
                            text: win.agent ? win.agent.statusBadge : qsTr("离线")
                            color: micPill.badgeAccent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                    }
                    MouseArea {
                        id: micArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (win.agent) win.agent.toggleLive()
                    }
                    ToolTip.visible: micArea.containsMouse
                    ToolTip.text: (win.agent && win.agent.liveOn) ? qsTr("点击暂停实时语音 (Ctrl+Space)") : qsTr("点击开启实时语音 (Ctrl+Space)")
                }

                // Active Target Indicator Badge ("本机" vs "远端 · 主机名")
                Rectangle {
                    id: targetBadge
                    objectName: "agentTargetBadge"
                    implicitHeight: 24
                    implicitWidth: Math.min(132, targetLbl.implicitWidth + 16)
                    radius: 12
                    color: win.localDesktopMode
                        ? Qt.alpha(win.fgColor, win.darkMode ? 0.10 : 0.08)
                        : Qt.alpha(win.blueColor, win.darkMode ? 0.22 : 0.14)
                    border.width: 1
                    border.color: win.localDesktopMode
                        ? Qt.alpha(win.fgColor, 0.16)
                        : Qt.alpha(win.blueColor, 0.40)

                    Label {
                        id: targetLbl
                        anchors.centerIn: parent
                        width: Math.min(implicitWidth, 116)
                        elide: Text.ElideRight
                        text: win.localDesktopMode
                            ? qsTr("本机")
                            : (win.targetLabel.length > 0 ? qsTr("远端 · %1").arg(win.targetLabel) : qsTr("远端"))
                        color: win.localDesktopMode ? win.secondaryColor : win.blueColor
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    MouseArea {
                        id: targetBadgeMa
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                    }
                    ToolTip.visible: targetBadgeMa.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 400
                    ToolTip.text: win.localDesktopMode
                        ? qsTr("当前控制本机桌面（受自我保护不会触碰 Playfast；连接远端后自动切换为远端 AI）")
                        : qsTr("当前控制远程电脑（最小化 Playfast 窗口后自动切回本机 AI）")
                }

                // Center Input Field
                TextField {
                    id: draftInput
                    objectName: "agentDraftInput"
                    Layout.fillWidth: true
                    implicitHeight: 34
                    font.pixelSize: 14
                    color: win.fgColor
                    placeholderTextColor: win.mutedColor
                    placeholderText: (win.agent && win.agent.busy) ? qsTr("向 MiniSkydive 提问…")
                                   : (win.agent && win.agent.liveOn) ? qsTr("向 MiniSkydive 提问，或直接说话…")
                                   : qsTr("语音已暂停，仍可输入指令…")
                    background: null
                    selectByMouse: true
                    onAccepted: win.submitText()
                }

                // Dynamic Send / Stop Button
                Rectangle {
                    visible: draftInput.text.trim().length > 0 || Boolean(win.agent && win.agent.busy)
                    readonly property bool isSend: draftInput.text.trim().length > 0
                    implicitHeight: 30
                    implicitWidth: isSend ? 34 : 62
                    radius: 15
                    color: isSend ? win.blueColor : win.roseColor
                    Label {
                        anchors.centerIn: parent
                        text: parent.isSend ? "↑" : qsTr("停止")
                        color: "#FFFFFF"
                        font.pixelSize: parent.isSend ? 15 : 12
                        font.weight: Font.DemiBold
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (parent.isSend) win.submitText()
                            else if (win.agent) win.agent.stopTask(false)
                        }
                    }
                }

                // Divider
                Rectangle {
                    implicitWidth: 1
                    implicitHeight: 22
                    color: win.borderColor
                }

                // Right 4 upstream tool icons: Ink, API, Activity, Settings
                component ToolBtn: Rectangle {
                    property string glyph: ""
                    property string tip: ""
                    property bool active: false
                    signal clicked()
                    implicitWidth: 30; implicitHeight: 30; radius: 15
                    color: active ? Qt.alpha(win.blueColor, 0.22) : (ma.containsMouse ? Qt.alpha(win.fgColor, 0.10) : "transparent")
                    Label {
                        anchors.centerIn: parent
                        text: parent.glyph
                        color: parent.active ? win.blueColor : win.secondaryColor
                        font.pixelSize: 14
                    }
                    MouseArea {
                        id: ma
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: parent.clicked()
                    }
                    ToolTip.visible: ma.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 450
                    ToolTip.text: tip
                }

                Rectangle {
                    objectName: "agentToolGoal"
                    implicitWidth: 30; implicitHeight: 30; radius: 15
                    readonly property bool active: win.showGoalBar
                    color: active ? Qt.alpha(win.blueColor, 0.22) : (goalBtnMa.containsMouse ? Qt.alpha(win.fgColor, 0.10) : "transparent")
                    TargetBullseyeIcon {
                        anchors.centerIn: parent
                        strokeColor: parent.active ? win.blueColor : win.secondaryColor
                    }
                    MouseArea {
                        id: goalBtnMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.handleGoalButtonClicked()
                    }
                    ToolTip.visible: goalBtnMa.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("持续目标")
                }

                ToolBtn {
                    objectName: "agentToolInk"
                    glyph: "✎"
                    tip: qsTr("屏幕标注与字幕")
                    active: win.activeDrawer === "ink"
                    onClicked: win.toggleDrawer("ink")
                }
                ToolBtn {
                    objectName: "agentToolApi"
                    glyph: "⌘"
                    tip: qsTr("API 地址、模型与密钥")
                    active: win.activeDrawer === "api"
                    onClicked: win.toggleDrawer("api")
                }
                ToolBtn {
                    objectName: "agentToolActivity"
                    glyph: "☰"
                    tip: qsTr("最近任务")
                    active: win.activeDrawer === "activity"
                    onClicked: win.toggleDrawer("activity")
                }
                ToolBtn {
                    objectName: "agentToolSettings"
                    glyph: "⚙"
                    tip: qsTr("设置 (Ctrl+,)")
                    onClicked: {
                        win.activeDrawer = ""
                        win.openSettingsRequested()
                    }
                }
            }
        }
    }
}
