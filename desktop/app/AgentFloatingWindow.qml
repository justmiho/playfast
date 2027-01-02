pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import QtQuick.Templates as T

// C-scheme Crystal Glass AI Floating Companion:
// - 620x52 Crystal Glass .aibar (state-colored .vpill + input + circular send/stop .rbtn + target / history / collapse)
// - 54x54 Clean Matte Frosted .aiball (zero specular dome reflection; .halo / .comet / .rec / .g-run / .g-paused)
// - 36px Single-Line Crystal Glass .goal pill (click text to edit inline)
// - 40px .memo playbook undo toast & 620px .drawer recent tasks card
Window {
    id: win
    objectName: "agentFloatingWindow"
    required property var agent
    required property bool darkMode
    property color accent: "#3B8CFF"
    property bool localDesktopMode: false
    property string targetLabel: ""
    property rect targetBounds: Qt.rect(0, 0, 0, 0)
    property rect remoteWindowBounds: Qt.rect(0, 0, 0, 0)
    property bool hasSavedPos: false
    property int savedPillX: 0
    property int savedPillY: 0
    property bool initialCompactOrb: false
    property var screenBoundsLookup: null
    property var clampPosLookup: null
    property bool quitting: false

    signal openSettingsRequested()
    signal openHistoryRequested()
    signal dismissRequested()
    signal captureExclusionSyncRequested(var windowObj, bool excluded)
    signal restorePreviousForegroundRequested()
    signal restoreRemoteSessionFocusRequested()
    signal positionCommitted(int pillX, int pillY)
    signal positionResetRequested()
    signal compactOrbCommitted(bool compact)

    flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    color: "transparent"

    Theme {
        id: theme
        dark: win.darkMode
    }

    property string activeDrawer: "" // "" | "activity"
    property bool compactOrb: initialCompactOrb
    property bool editingGoal: false
    property bool userMoved: false
    property bool positionInitialized: false
    property int pillX: 0
    property int pillY: 0

    readonly property int shadowPad: 14
    readonly property int orbSize: 54
    readonly property rect desktopMonitorRect: {
        if (!localDesktopMode && remoteWindowBounds.width > 0 && remoteWindowBounds.height > 0) {
            if (typeof screenBoundsLookup === "function") {
                const r = screenBoundsLookup(
                    Math.round(remoteWindowBounds.x + remoteWindowBounds.width * 0.5),
                    Math.round(remoteWindowBounds.y + remoteWindowBounds.height * 0.5)
                )
                if (r && r.width > 0 && r.height > 0)
                    return r
            }
        }
        if (targetBounds.width > 0 && targetBounds.height > 0)
            return targetBounds
        if (remoteWindowBounds.width > 0 && remoteWindowBounds.height > 0)
            return remoteWindowBounds
        if (transientParent && transientParent.width > 0 && transientParent.height > 0)
            return Qt.rect(transientParent.x, transientParent.y, transientParent.width, transientParent.height)
        return Qt.rect(0, 0, 1920, 1080)
    }

    readonly property int expandedBarWidth: Math.min(
        620,
        Math.max(380, (desktopMonitorRect.width > 0 ? desktopMonitorRect.width : 1280) - 36))
    readonly property int expandedBarHeight: 52
    readonly property int barWidth: compactOrb ? orbSize : expandedBarWidth
    readonly property int barHeight: compactOrb ? orbSize : expandedBarHeight
    readonly property int goalBarHeight: 36
    readonly property int playbookToastHeight: 40

    readonly property bool isBusy: Boolean(agent && agent.busy)
    readonly property bool isLiveOn: Boolean(agent && agent.liveOn)
    readonly property bool isHostOnline: Boolean(!agent || (agent.hostAvailable !== false
        && (agent.connected !== false || agent.sessionConnected !== false)))
    readonly property string currentGoalText: (agent && agent.goalText !== undefined) ? String(agent.goalText) : ""
    readonly property string currentGoalState: (agent && agent.goalState !== undefined) ? String(agent.goalState) : ""
    readonly property bool isGoalRunning: currentGoalText.length > 0 && currentGoalState === "running"
    readonly property bool isGoalPaused: currentGoalText.length > 0 && currentGoalState !== "running"

    readonly property bool showGoalBar: !compactOrb && (editingGoal || currentGoalText.length > 0)
    readonly property bool showPlaybookToast: !compactOrb && Boolean(agent && agent.hasPlaybookToast && activeDrawer === "")
    readonly property bool showReplyCard: !compactOrb && Boolean(agent && String(agent.replyText || "").length > 0 && activeDrawer === "")
    readonly property bool showDrawerCard: !compactOrb && activeDrawer === "activity"

    // AI_ST state mapping matching prototype lines 1122-1126
    readonly property var aiStateInfo: {
        if (!isHostOnline)
            return { key: "off", label: qsTr("离线"), color: "#F59E0B" }
        const badge = agent && agent.statusBadge ? String(agent.statusBadge) : ""
        if (badge.indexOf("识别") >= 0)
            return { key: "asr", label: qsTr("识别中"), color: "#38BDF8" }
        if (isBusy) {
            const lbl = badge.indexOf("思考") >= 0 ? qsTr("思考中") : qsTr("执行中")
            return { key: "exec", label: lbl, color: "#22D3EE" }
        }
        if (isLiveOn)
            return { key: "listen", label: qsTr("监听中"), color: "#10B981" }
        return { key: "idle", label: qsTr("待机"), color: win.darkMode ? "#73FFFFFF" : "#FF64748B" }
    }

    readonly property int topCardHeight: showDrawerCard
        ? drawerCard.height
        : (showReplyCard ? replyCard.height : 0)
    readonly property int topGapHeight: topCardHeight > 0 ? 8 : 0
    readonly property int goalSectionHeight: showGoalBar ? (goalBarHeight + 8) : 0
    readonly property int toastSectionHeight: showPlaybookToast ? (playbookToastHeight + 8) : 0

    readonly property rect activeScreenRect: {
        const cx = Math.round(pillX + barWidth * 0.5)
        const cy = Math.round(pillY + barHeight * 0.5)
        if (typeof screenBoundsLookup === "function") {
            const r = screenBoundsLookup(cx, cy)
            if (r && r.width > 0 && r.height > 0)
                return r
        }
        return desktopMonitorRect
    }

    readonly property bool expandUpward: (pillY + barHeight * 0.5) >= (activeScreenRect.y + activeScreenRect.height * 0.5)
    readonly property int maxDrawerHeight: {
        const edgeMargin = 14
        const avail = expandUpward
            ? ((pillY - activeScreenRect.y) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
            : ((activeScreenRect.y + activeScreenRect.height) - (pillY + barHeight) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
        return Math.max(150, Math.min(320, avail))
    }

    readonly property int upperStackHeight: expandUpward ? (topCardHeight + topGapHeight + toastSectionHeight + goalSectionHeight) : 0
    readonly property int lowerStackHeight: expandUpward ? 0 : (goalSectionHeight + toastSectionHeight + topGapHeight + topCardHeight)

    readonly property rect pillScreenRect: Qt.rect(pillX, pillY, barWidth, barHeight)
    readonly property rect floatingScreenRect: Qt.rect(
        pillX,
        pillY - upperStackHeight,
        barWidth,
        upperStackHeight + barHeight + lowerStackHeight
    )

    x: pillX - shadowPad
    y: pillY - upperStackHeight - shadowPad
    width: barWidth + shadowPad * 2
    height: upperStackHeight + barHeight + lowerStackHeight + shadowPad * 2

    onShowGoalBarChanged: {
        if (agent && agent.goalBarShown !== undefined)
            agent.goalBarShown = showGoalBar
    }

    Component.onCompleted: {
        if (agent && agent.goalBarShown !== undefined)
            agent.goalBarShown = showGoalBar
        applyInitialOrSavedPosition()
        Qt.callLater(() => captureExclusionSyncRequested(win, true))
    }

    onLocalDesktopModeChanged: {
        if (!positionInitialized && !userMoved && !hasSavedPos)
            repositionBottomCenter()
        else if (positionInitialized)
            applyClampedPillPos(pillX, pillY)
        Qt.callLater(() => {
            if (win.visible && !win.quitting)
                win.raise()
            captureExclusionSyncRequested(win, true)
        })
    }

    onTargetBoundsChanged: {
        if (!userMoved && !hasSavedPos)
            repositionBottomCenter()
        else if (positionInitialized)
            applyClampedPillPos(pillX, pillY)
    }

    onRemoteWindowBoundsChanged: {
        if (!localDesktopMode) {
            if (!userMoved && !hasSavedPos)
                repositionBottomCenter()
            else if (positionInitialized)
                applyClampedPillPos(pillX, pillY)
        }
    }

    onVisibleChanged: {
        if (visible) {
            if (!positionInitialized)
                applyInitialOrSavedPosition()
            else if (!userMoved && !hasSavedPos)
                repositionBottomCenter()
            Qt.callLater(() => captureExclusionSyncRequested(win, true))
        }
    }

    onClosing: (event) => {
        if (!win.quitting) {
            event.accepted = false
            win.dismissRequested()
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
        if (userMoved)
            return
        const b = desktopMonitorRect
        const bw = b.width > 0 ? b.width : 1920
        const bh = b.height > 0 ? b.height : 1080
        pillX = b.x + Math.round((bw - barWidth) / 2)
        pillY = b.y + Math.max(48, bh - barHeight - 44)
        positionInitialized = true
    }

    function setCompactOrb(compact, focusAfterExpand) {
        const nextCompact = Boolean(compact)
        if (nextCompact === compactOrb) {
            if (!nextCompact && focusAfterExpand)
                Qt.callLater(() => focusInput())
            return
        }
        if (nextCompact) {
            activeDrawer = ""
            editingGoal = false
            const nextX = pillX + expandedBarWidth - orbSize
            const nextY = pillY + Math.round((expandedBarHeight - orbSize) * 0.5)
            compactOrb = true
            userMoved = true
            applyClampedPillPos(nextX, nextY)
            compactOrbCommitted(true)
            positionCommitted(pillX, pillY)
        } else {
            const nextX = pillX + orbSize - expandedBarWidth
            const nextY = pillY - Math.round((expandedBarHeight - orbSize) * 0.5)
            compactOrb = false
            applyClampedPillPos(nextX, nextY)
            compactOrbCommitted(false)
            if (userMoved)
                positionCommitted(pillX, pillY)
            if (focusAfterExpand)
                Qt.callLater(() => focusInput())
        }
    }

    function toggleCompactOrb() {
        setCompactOrb(!compactOrb, false)
    }

    function focusInput() {
        if (compactOrb)
            setCompactOrb(false, false)
        raise()
        requestActivate()
        draftInput.forceActiveFocus()
    }

    function toggleDrawer(kind) {
        if (kind !== "activity") {
            activeDrawer = ""
            return
        }
        if (compactOrb)
            setCompactOrb(false, false)
        activeDrawer = (activeDrawer === "activity") ? "" : "activity"
    }

    function submitText() {
        if (!agent)
            return
        const t = draftInput.text.trim()
        if (!t.length)
            return
        draftInput.text = ""
        agent.sendText(t)
        if (localDesktopMode)
            Qt.callLater(() => restorePreviousForegroundRequested())
        else
            Qt.callLater(() => restoreRemoteSessionFocusRequested())
    }

    function openGoalEditor(initialText, autoFocus) {
        if (compactOrb)
            setCompactOrb(false, false)
        activeDrawer = ""
        goalInput.text = initialText !== undefined ? initialText : currentGoalText
        editingGoal = true
        if (autoFocus) {
            raise()
            requestActivate()
            Qt.callLater(() => {
                goalInput.forceActiveFocus()
                if (goalInput.text.length > 0)
                    goalInput.selectAll()
            })
        }
    }

    function clearAndHideGoal() {
        editingGoal = false
        goalInput.text = ""
        if (agent && typeof agent.clearGoal === "function")
            agent.clearGoal()
    }

    function commitGoalEdit(startImmediately) {
        const cleaned = goalInput.text.trim()
        editingGoal = false
        if (!cleaned.length) {
            clearAndHideGoal()
            return
        }
        if (agent && typeof agent.setGoal === "function")
            agent.setGoal(cleaned, Boolean(startImmediately))
    }

    function handleGoalButtonClicked() {
        if (!editingGoal && currentGoalText.length === 0)
            openGoalEditor("", false)
        else if (editingGoal && goalInput.text.trim().length === 0 && currentGoalText.length === 0)
            editingGoal = false
        else
            openGoalEditor(currentGoalText, false)
    }

    // Animated 4-bar voice waveform (.wave)
    component VoiceWaveBars: Row {
        id: wv
        property color barColor: "#FFFFFF"
        property bool animating: true
        spacing: 2.5
        height: 16

        Repeater {
            model: [
                { h: 7,  dur: 440 },
                { h: 14, dur: 520 },
                { h: 9,  dur: 400 },
                { h: 12, dur: 480 }
            ]
            delegate: Item {
                required property var modelData
                width: 3
                height: 16

                Rectangle {
                    id: wBar
                    anchors.centerIn: parent
                    width: 3
                    height: modelData.h
                    radius: 1.5
                    color: wv.barColor

                    SequentialAnimation on scale {
                        running: wv.animating && wv.visible && Qt.platform.pluginName !== "offscreen"
                        loops: Animation.Infinite
                        NumberAnimation { from: 1.0; to: 0.42; duration: modelData.dur; easing.type: Easing.InOutSine }
                        NumberAnimation { from: 0.42; to: 1.0; duration: modelData.dur; easing.type: Easing.InOutSine }
                    }
                }
            }
        }
    }

    // Shared drag helper for moving the floating bar / orb across monitors
    QtObject {
        id: dragState
        property bool dragging: false
        property bool moved: false
        property real startScreenX: 0
        property real startScreenY: 0
        property int startPillX: 0
        property int startPillY: 0

        function begin(mouse, item) {
            const g = item.mapToGlobal(mouse.x, mouse.y)
            dragging = true
            moved = false
            startScreenX = g.x
            startScreenY = g.y
            startPillX = win.pillX
            startPillY = win.pillY
        }

        function update(mouse, item) {
            if (!dragging)
                return
            const g = item.mapToGlobal(mouse.x, mouse.y)
            const dx = g.x - startScreenX
            const dy = g.y - startScreenY
            if (!moved && (Math.abs(dx) > 4 || Math.abs(dy) > 4))
                moved = true
            if (moved) {
                win.userMoved = true
                win.applyClampedPillPos(startPillX + dx, startPillY + dy)
            }
        }

        function finish() {
            const wasMoved = moved
            dragging = false
            moved = false
            if (wasMoved)
                win.positionCommitted(win.pillX, win.pillY)
            return wasMoved
        }
    }

    Item {
        id: rootStage
        anchors.fill: parent

        readonly property int pillLocalY: win.shadowPad + win.upperStackHeight
        readonly property int goalLocalY: win.expandUpward
            ? (pillLocalY - win.goalBarHeight - 8)
            : (pillLocalY + win.barHeight + 8)
        readonly property int toastLocalY: win.expandUpward
            ? ((win.showGoalBar ? goalLocalY : pillLocalY) - win.playbookToastHeight - 8)
            : ((win.showGoalBar ? (goalLocalY + win.goalBarHeight) : (pillLocalY + win.barHeight)) + 8)
        readonly property int cardLocalY: win.expandUpward
            ? (win.shadowPad)
            : ((win.showPlaybookToast ? (toastLocalY + win.playbookToastHeight)
                : (win.showGoalBar ? (goalLocalY + win.goalBarHeight) : (pillLocalY + win.barHeight))) + 8)

        // ─────────────────────────────────────────────────────────
        // 1. Recent Tasks Drawer (.glass.strong.drawer)
        // ─────────────────────────────────────────────────────────
        Item {
            id: drawerCard
            objectName: "agentDrawerCard"
            visible: win.showDrawerCard
            x: win.shadowPad
            y: rootStage.cardLocalY
            width: win.expandedBarWidth
            implicitHeight: Math.min(win.maxDrawerHeight, drawerCol.implicitHeight + 28)
            height: visible ? implicitHeight : 0

            readonly property var allTasks: (win.agent && win.agent.tasks) ? win.agent.tasks : []
            readonly property var activeTaskObj: {
                for (let i = 0; i < allTasks.length; ++i) {
                    if (String(allTasks[i].state) === "active")
                        return allTasks[i]
                }
                return null
            }

            PfGlass {
                anchors.fill: parent
                darkMode: win.darkMode
                mode: "overlay"
                strong: true
                menuSurface: true
                glassRadius: theme.rDrawer
                shadowStrength: 0.72
            }

            ColumnLayout {
                id: drawerCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 14
                spacing: 6

                // Active task section ("正在执行")
                RowLayout {
                    visible: drawerCard.activeTaskObj !== null
                    Layout.fillWidth: true
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                    Text {
                        text: qsTr("正在执行")
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.Bold
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: qsTr("共 %1 条").arg(drawerCard.allTasks.length)
                        color: theme.faint
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.features: ({ "tnum": 1 })
                    }
                }

                Item {
                    visible: drawerCard.activeTaskObj !== null
                    Layout.fillWidth: true
                    implicitHeight: 50

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 12

                        Rectangle {
                            width: 32; height: 32; radius: 10
                            color: theme.field
                            border.width: 1
                            border.color: theme.hair

                            PfSpinner {
                                anchors.centerIn: parent
                                size: 16
                                strokeWidth: 2
                                spinColor: "#22D3EE"
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                text: drawerCard.activeTaskObj ? String(drawerCard.activeTaskObj.title || "") : ""
                                color: theme.ink
                                font.family: theme.uiFont
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Text {
                                text: (win.agent && String(win.agent.statusDetail || "").length > 0)
                                    ? String(win.agent.statusDetail)
                                    : qsTr("进行中")
                                color: theme.muted
                                font.family: theme.uiFont
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        PfButton {
                            darkMode: win.darkMode
                            kind: "glass"
                            size: "mini"
                            danger: true
                            text: qsTr("停止")
                            onClicked: if (win.agent) win.agent.stopTask(false)
                        }
                    }
                }

                // Recent tasks header ("最近任务")
                RowLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                    Layout.topMargin: drawerCard.activeTaskObj !== null ? 4 : 0

                    Text {
                        text: qsTr("最近任务")
                        color: theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.Bold
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        visible: drawerCard.activeTaskObj === null
                        text: qsTr("共 %1 条").arg(drawerCard.allTasks.length)
                        color: theme.faint
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.features: ({ "tnum": 1 })
                    }
                }

                Text {
                    visible: drawerCard.allTasks.length === 0
                    text: qsTr("暂无任务记录")
                    color: theme.faint
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 6
                    Layout.topMargin: 6
                    Layout.bottomMargin: 6
                }

                Repeater {
                    model: {
                        const out = []
                        for (let i = 0; i < drawerCard.allTasks.length && out.length < 3; ++i) {
                            if (String(drawerCard.allTasks[i].state) !== "active")
                                out.push(drawerCard.allTasks[i])
                        }
                        return out
                    }
                    delegate: Item {
                        id: recTaskRow
                        required property var modelData
                        readonly property bool done: String(modelData.state) === "done"
                        Layout.fillWidth: true
                        implicitHeight: 48

                        Rectangle {
                            anchors.fill: parent
                            radius: theme.rTask
                            color: recHover.hovered ? theme.g1 : "transparent"
                        }

                        HoverHandler { id: recHover }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 12

                            Rectangle {
                                width: 32; height: 32; radius: 10
                                color: theme.field
                                border.width: 1
                                border.color: theme.hair

                                HomeIcon {
                                    anchors.centerIn: parent
                                    width: 15; height: 15
                                    glyph: recTaskRow.done ? "check" : "pause"
                                    ink: recTaskRow.done ? theme.ok : theme.muted
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Text {
                                    text: String(recTaskRow.modelData.title || "")
                                    color: theme.ink
                                    font.family: theme.uiFont
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: recTaskRow.done ? qsTr("已完成") : qsTr("已停止")
                                    color: theme.muted
                                    font.family: theme.uiFont
                                    font.pixelSize: 12
                                }
                            }

                            PfButton {
                                darkMode: win.darkMode
                                kind: "glass"
                                size: "mini"
                                text: qsTr("重跑")
                                onClicked: {
                                    win.activeDrawer = ""
                                    if (win.agent)
                                        win.agent.rerunTask(String(recTaskRow.modelData.title || ""))
                                }
                            }
                        }
                    }
                }

                // Drawer footer links
                RowLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                    Layout.topMargin: 6
                    spacing: 14

                    PfButton {
                        objectName: "agentDrawerHistoryBtn"
                        darkMode: win.darkMode
                        kind: "link"
                        text: qsTr("完整历史")
                        onClicked: {
                            win.activeDrawer = ""
                            win.openHistoryRequested()
                        }
                    }

                    PfButton {
                        objectName: "agentDrawerSettingsBtn"
                        darkMode: win.darkMode
                        kind: "link"
                        text: qsTr("AI 设置")
                        onClicked: {
                            win.activeDrawer = ""
                            win.openSettingsRequested()
                        }
                    }

                    Item { Layout.fillWidth: true }

                    PfButton {
                        objectName: "agentDrawerHideBtn"
                        darkMode: win.darkMode
                        kind: "link"
                        hasCustomLinkColor: true
                        linkColor: theme.muted
                        text: qsTr("隐藏悬浮条")
                        onClicked: {
                            win.activeDrawer = ""
                            win.dismissRequested()
                        }
                    }
                }
            }
        }

        // ─────────────────────────────────────────────────────────
        // 2. Reply Card (when captions are disabled & replyText set)
        // ─────────────────────────────────────────────────────────
        Item {
            id: replyCard
            objectName: "agentReplyCard"
            visible: win.showReplyCard
            x: win.shadowPad
            y: rootStage.cardLocalY
            width: win.expandedBarWidth
            implicitHeight: Math.min(200, replyInner.implicitHeight + 24)
            height: visible ? implicitHeight : 0

            PfGlass {
                anchors.fill: parent
                darkMode: win.darkMode
                mode: "crystal"
                floatingWindowSurface: true
                glassRadius: 20
            }

            RowLayout {
                id: replyInner
                anchors.fill: parent
                anchors.margins: 12
                spacing: 10

                Text {
                    id: replyTextArea
                    objectName: "agentReplyTextArea"
                    text: win.agent && win.agent.replyText ? String(win.agent.replyText) : ""
                    textFormat: Text.PlainText
                    color: (win.agent && win.agent.replyWarning) ? theme.warn : theme.crystalInk
                    font.family: theme.uiFont
                    font.pixelSize: 14
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }

                PfIconButton {
                    darkMode: win.darkMode
                    size: "sm"
                    iconSize: 14
                    glyph: "x"
                    onClicked: if (win.agent && typeof win.agent.clearReply === "function") win.agent.clearReply()
                }
            }
        }

        // ─────────────────────────────────────────────────────────
        // 3. Playbook Memory Toast (.glass.strong.memo: height 40)
        // ─────────────────────────────────────────────────────────
        Item {
            id: playbookToast
            objectName: "agentPlaybookToast"
            visible: win.showPlaybookToast
            width: Math.min(win.expandedBarWidth, memoRow.implicitWidth + 22)
            height: win.playbookToastHeight
            x: win.shadowPad + Math.round((win.expandedBarWidth - width) * 0.5)
            y: rootStage.toastLocalY

            PfGlass {
                anchors.fill: parent
                darkMode: win.darkMode
                mode: "overlay"
                strong: true
                menuSurface: true
                glassRadius: 999
            }

            RowLayout {
                id: memoRow
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 6
                spacing: 8

                HomeIcon {
                    width: 15; height: 15
                    glyph: "spark"
                    ink: theme.accent
                }

                Text {
                    text: qsTr("已记住：") + (win.agent && win.agent.playbookToastRule ? String(win.agent.playbookToastRule) : "")
                    color: theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: 13
                    elide: Text.ElideRight
                    Layout.maximumWidth: win.expandedBarWidth - 110
                }

                PfButton {
                    objectName: "agentPlaybookUndoBtn"
                    darkMode: win.darkMode
                    kind: "glass"
                    size: "mini"
                    text: qsTr("撤销")
                    onClicked: {
                        if (win.agent && typeof win.agent.undoPlaybookToast === "function")
                            win.agent.undoPlaybookToast()
                    }
                }
            }
        }

        // ─────────────────────────────────────────────────────────
        // 4. Slim Single-Line Crystal Glass Goal Bar (.glass.goal: height 36)
        // ─────────────────────────────────────────────────────────
        Item {
            id: goalBar
            objectName: "agentGoalBar"
            visible: win.showGoalBar
            x: win.shadowPad
            y: rootStage.goalLocalY
            width: win.expandedBarWidth
            height: win.goalBarHeight

            readonly property color goalTone: (win.isGoalRunning || win.editingGoal) ? "#67E8F9" : "#FBBF24"

            PfGlass {
                anchors.fill: parent
                darkMode: win.darkMode
                mode: "crystal"
                floatingWindowSurface: true
                glassRadius: 999
                customBorderWidth: win.editingGoal ? 1.5 : 0
                customBorderColor: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.82)
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 13
                anchors.rightMargin: 6
                spacing: 8

                HomeIcon {
                    width: 15; height: 15
                    glyph: "target"
                    ink: goalBar.goalTone
                    Layout.alignment: Qt.AlignVCenter
                }

                Text {
                    objectName: "agentGoalStatusLabel"
                    visible: !win.editingGoal
                    text: win.isGoalRunning ? qsTr("进行中") : qsTr("已暂停")
                    color: goalBar.goalTone
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    Layout.alignment: Qt.AlignVCenter
                }

                // Display goal text (click to edit inline)
                Item {
                    visible: !win.editingGoal
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Text {
                        objectName: "agentGoalTextLabel"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        text: win.currentGoalText
                        color: theme.crystalInk
                        opacity: goalTxtHover.hovered ? 0.86 : 1.0
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        elide: Text.ElideRight
                    }

                    HoverHandler { id: goalTxtHover; cursorShape: Qt.IBeamCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.IBeamCursor
                        onClicked: win.openGoalEditor(win.currentGoalText, true)
                    }
                }

                // Inline goal editor input
                Item {
                    visible: win.editingGoal
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Text {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        visible: goalInput.text.length === 0 && (!goalInput.preeditText || goalInput.preeditText.length === 0)
                        text: qsTr("输入持续目标，回车开始")
                        color: theme.crystalInk
                        opacity: 0.45
                        font.family: theme.uiFont
                        font.pixelSize: 13
                    }

                    T.TextField {
                        id: goalInput
                        objectName: "agentGoalInput"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        leftPadding: 0; rightPadding: 0; topPadding: 0; bottomPadding: 0
                        background: Item {}
                        color: theme.crystalInk
                        selectionColor: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.35)
                        selectedTextColor: theme.crystalInk
                        selectByMouse: true
                        clip: true
                        font.family: theme.uiFont
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        onAccepted: win.commitGoalEdit(true)
                        Keys.onEscapePressed: (event) => {
                            event.accepted = true
                            win.editingGoal = false
                        }
                    }
                }

                // Play / Pause Goal (.goal .gb)
                Rectangle {
                    id: goalToggleBtn
                    objectName: "agentGoalToggleBtn"
                    width: 26; height: 26; radius: 13
                    color: gtHover.hovered ? Qt.rgba(0.5, 0.5, 0.5, 0.22) : "transparent"

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        glyph: (win.editingGoal || !win.isGoalRunning) ? "play" : "pause"
                        ink: win.isGoalRunning ? "#67E8F9" : theme.crystalInk
                    }

                    HoverHandler { id: gtHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (win.editingGoal)
                                win.commitGoalEdit(true)
                            else if (win.agent && typeof win.agent.toggleGoalRunning === "function")
                                win.agent.toggleGoalRunning()
                        }
                    }
                }

                // Delete Goal (.goal .gb.del)
                Rectangle {
                    objectName: "agentGoalDeleteBtn"
                    width: 26; height: 26; radius: 13
                    color: gdHover.hovered ? Qt.rgba(theme.err.r, theme.err.g, theme.err.b, 0.20) : "transparent"

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        glyph: "trash"
                        ink: gdHover.hovered ? theme.err : theme.crystalInk
                    }

                    HoverHandler { id: gdHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.clearAndHideGoal()
                    }
                }
            }
        }

        // ─────────────────────────────────────────────────────────
        // 5. Expanded Crystal Glass AI Bar (.glass.aibar: 620x52)
        // ─────────────────────────────────────────────────────────
        Item {
            id: pillBar
            objectName: "agentPillBar"
            visible: !win.compactOrb
            x: win.shadowPad
            y: rootStage.pillLocalY
            width: win.expandedBarWidth
            height: win.expandedBarHeight

            Keys.onEscapePressed: (event) => {
                event.accepted = true
                if (win.isBusy && win.agent)
                    win.agent.stopTask(false)
                else if (win.activeDrawer.length > 0)
                    win.activeDrawer = ""
                else
                    win.dismissRequested()
            }

            PfGlass {
                anchors.fill: parent
                darkMode: win.darkMode
                mode: "crystal"
                floatingWindowSurface: true
                glassRadius: 999
                shadowStrength: 0.72
            }

            // Background drag area for moving the pill across monitors
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onPressed: mouse => dragState.begin(mouse, pillBar)
                onPositionChanged: mouse => dragState.update(mouse, pillBar)
                onReleased: dragState.finish()
            }

            // Hidden programmatic target badge retained for test inspection
            Text {
                objectName: "agentTargetBadge"
                visible: false
                text: win.targetLabel
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 7
                anchors.rightMargin: 7
                spacing: 8

                // Left State / Live Voice Pill (.vpill: height 38)
                Item {
                    id: micPill
                    objectName: "agentMicPill"
                    implicitWidth: vpillRow.implicitWidth + 24
                    implicitHeight: 38

                    readonly property color stCol: win.aiStateInfo.color
                    readonly property bool isIdleState: win.aiStateInfo.key === "idle"

                    // Colored state glow
                    Rectangle {
                        visible: !micPill.isIdleState
                        x: 2; y: 4
                        width: parent.width - 4
                        height: parent.height
                        radius: 19
                        color: Qt.rgba(micPill.stCol.r, micPill.stCol.g, micPill.stCol.b, 0.35)
                    }

                    Shape {
                        anchors.fill: parent
                        preferredRendererType: Shape.CurveRenderer
                        antialiasing: true

                        ShapePath {
                            strokeWidth: 1
                            strokeColor: Qt.rgba(1, 1, 1, 0.28)
                            fillGradient: LinearGradient {
                                x1: 0; y1: 0; x2: 0; y2: 38
                                GradientStop {
                                    position: 0.0
                                    color: micPill.isIdleState
                                        ? (win.darkMode ? "#40FFFFFF" : "#FF7B8798")
                                        : Qt.lighter(micPill.stCol, 1.22)
                                }
                                GradientStop {
                                    position: 1.0
                                    color: micPill.isIdleState
                                        ? (win.darkMode ? "#26FFFFFF" : "#FF5E6A7D")
                                        : Qt.rgba(micPill.stCol.r, micPill.stCol.g, micPill.stCol.b, 0.88)
                                }
                            }
                            PathRectangle {
                                x: 0.5; y: 0.5
                                width: Math.max(0, micPill.width - 1)
                                height: 37
                                radius: 18.5
                            }
                        }
                    }

                    RowLayout {
                        id: vpillRow
                        anchors.centerIn: parent
                        spacing: 7

                        VoiceWaveBars {
                            visible: win.aiStateInfo.key === "listen"
                            barColor: "#FFFFFF"
                            Layout.alignment: Qt.AlignVCenter
                        }

                        PfSpinner {
                            visible: win.aiStateInfo.key === "exec" || win.aiStateInfo.key === "asr"
                            size: 14
                            strokeWidth: 1.9
                            spinColor: "#FFFFFF"
                            Layout.alignment: Qt.AlignVCenter
                        }

                        HomeIcon {
                            visible: win.aiStateInfo.key === "idle" || win.aiStateInfo.key === "off"
                            width: 15; height: 15
                            glyph: "mic"
                            ink: "#FFFFFF"
                            Layout.alignment: Qt.AlignVCenter
                        }

                        Text {
                            text: win.aiStateInfo.label
                            color: "#FFFFFF"
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            Layout.alignment: Qt.AlignVCenter
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onPressed: mouse => dragState.begin(mouse, micPill)
                        onPositionChanged: mouse => dragState.update(mouse, micPill)
                        onReleased: {
                            if (!dragState.finish() && win.agent && typeof win.agent.toggleLive === "function")
                                win.agent.toggleLive()
                        }
                    }
                }

                // Center Text Input (.aibar input)
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.leftMargin: 4
                    clip: true

                    Text {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        visible: draftInput.text.length === 0 && (!draftInput.preeditText || draftInput.preeditText.length === 0)
                        text: {
                            if (win.aiStateInfo.key === "listen")
                                return qsTr("正在聆听…")
                            if (win.isBusy)
                                return qsTr("补充指令…")
                            const tgt = win.targetLabel.trim()
                            return tgt.length > 0 ? qsTr("操控 %1").arg(tgt) : qsTr("输入指令")
                        }
                        color: theme.crystalInk
                        opacity: 0.45
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.Medium
                        elide: Text.ElideRight
                    }

                    T.TextField {
                        id: draftInput
                        objectName: "agentDraftInput"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        leftPadding: 0; rightPadding: 0; topPadding: 0; bottomPadding: 0
                        background: Item {}
                        color: theme.crystalInk
                        selectionColor: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.35)
                        selectedTextColor: theme.crystalInk
                        selectByMouse: true
                        clip: true
                        font.family: theme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.Medium
                        onAccepted: win.submitText()

                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton
                            cursorShape: Qt.IBeamCursor
                            onPressed: (mouse) => {
                                draftInput.forceActiveFocus()
                                draftCtxMenu.popup(draftInput, mouse.x, mouse.y)
                            }
                        }
                    }

                    AppTextContextMenu {
                        id: draftCtxMenu
                        darkMode: win.darkMode
                        targetField: draftInput
                    }
                }

                // Circular Send / Stop Button (.rbtn: 38x38)
                Item {
                    id: sendStopBtn
                    objectName: "agentSendStopButton"
                    width: 38; height: 38

                    readonly property bool showStop: win.isBusy && draftInput.text.trim().length === 0
                    readonly property bool canSend: showStop || draftInput.text.trim().length > 0
                    readonly property color baseFill: showStop ? "#E5484D" : theme.accent

                    opacity: canSend ? 1.0 : 0.55

                    Shape {
                        anchors.fill: parent
                        preferredRendererType: Shape.CurveRenderer
                        antialiasing: true

                        ShapePath {
                            strokeWidth: 1
                            strokeColor: Qt.rgba(1, 1, 1, 0.35)
                            fillGradient: LinearGradient {
                                x1: 0; y1: 0; x2: 0; y2: 38
                                GradientStop { position: 0.0; color: Qt.lighter(sendStopBtn.baseFill, 1.18) }
                                GradientStop { position: 0.6; color: sendStopBtn.baseFill }
                                GradientStop { position: 1.0; color: Qt.darker(sendStopBtn.baseFill, 1.05) }
                            }
                            PathRectangle {
                                x: 0.5; y: 0.5; width: 37; height: 37; radius: 18.5
                            }
                        }
                    }

                    HomeIcon {
                        anchors.centerIn: parent
                        width: sendStopBtn.showStop ? 15 : 17
                        height: sendStopBtn.showStop ? 15 : 17
                        glyph: sendStopBtn.showStop ? "stop" : "send"
                        ink: "#FFFFFF"
                    }

                    MouseArea {
                        anchors.fill: parent
                        enabled: sendStopBtn.canSend
                        cursorShape: sendStopBtn.canSend ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            if (sendStopBtn.showStop) {
                                if (win.agent)
                                    win.agent.stopTask(false)
                            } else {
                                win.submitText()
                            }
                        }
                    }
                }

                // 32x32 Circular Tool Buttons (.aib)
                // 1) Continuous Goal (.aib.goal-on / .goal-paused)
                Rectangle {
                    objectName: "agentToolGoal"
                    width: 32; height: 32; radius: 16
                    color: win.isGoalRunning
                        ? (win.darkMode ? "#3838BDF8" : "#290284C7")
                        : (win.isGoalPaused
                            ? (win.darkMode ? "#33FBBF24" : "#29F59E0B")
                            : (goalBtnHover.hovered ? Qt.rgba(0.5, 0.5, 0.5, 0.20) : "transparent"))
                    border.width: (win.isGoalRunning || win.isGoalPaused) ? 1 : 0
                    border.color: win.isGoalRunning
                        ? (win.darkMode ? "#8C67E8F9" : "#730284C7")
                        : (win.darkMode ? "#80FBBF24" : "#66B45309")

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 17; height: 17
                        glyph: "target"
                        ink: win.isGoalRunning
                            ? (win.darkMode ? "#67E8F9" : "#0284C7")
                            : (win.isGoalPaused
                                ? (win.darkMode ? "#FBBF24" : "#B45309")
                                : theme.crystalInk)
                        opacity: (win.isGoalRunning || win.isGoalPaused || goalBtnHover.hovered) ? 1.0 : 0.78
                    }

                    HoverHandler { id: goalBtnHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.handleGoalButtonClicked()
                    }
                }

                // 2) Recent Tasks & History (.aib)
                Rectangle {
                    objectName: "agentToolActivity"
                    width: 32; height: 32; radius: 16
                    color: (win.activeDrawer === "activity" || histBtnHover.hovered)
                        ? Qt.rgba(0.5, 0.5, 0.5, 0.20)
                        : "transparent"

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 17; height: 17
                        glyph: "history"
                        ink: theme.crystalInk
                        opacity: (win.activeDrawer === "activity" || histBtnHover.hovered) ? 1.0 : 0.78
                    }

                    HoverHandler { id: histBtnHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.toggleDrawer("activity")
                    }
                }

                // 3) Collapse to Floating Orb (.aib)
                Rectangle {
                    objectName: "agentToolOrb"
                    width: 32; height: 32; radius: 16
                    color: orbBtnHover.hovered ? Qt.rgba(0.5, 0.5, 0.5, 0.20) : "transparent"

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 17; height: 17
                        glyph: "chevd"
                        ink: theme.crystalInk
                        opacity: orbBtnHover.hovered ? 1.0 : 0.78
                    }

                    HoverHandler { id: orbBtnHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.setCompactOrb(true, false)
                    }
                }
            }
        }

        // ─────────────────────────────────────────────────────────
        // 6. Compact Clean Frosted Floating Orb (.glass.aiball: 54x54)
        //    Design System §1: clean matte frosted disc, NO dome reflection!
        // ─────────────────────────────────────────────────────────
        Item {
            id: floatingOrb
            objectName: "agentFloatingOrb"
            visible: win.compactOrb
            x: win.shadowPad
            y: rootStage.pillLocalY
            width: win.orbSize
            height: win.orbSize

            readonly property bool isRecState: win.isLiveOn && !win.isBusy
            readonly property bool showComet: win.isBusy || win.isGoalRunning

            // Outer ambient halo (.halo / .rec / .g-run)
            Rectangle {
                visible: win.isBusy || floatingOrb.isRecState || win.isGoalRunning
                anchors.centerIn: parent
                width: win.orbSize + 12
                height: win.orbSize + 12
                radius: width * 0.5
                color: floatingOrb.isRecState
                    ? "#2634D399"
                    : (win.isGoalRunning ? "#2938BDF8" : "#2296C3FF")
            }

            // Rotating comet ring (.comet: inset -5px)
            PfSpinner {
                visible: floatingOrb.showComet
                anchors.centerIn: parent
                size: win.orbSize + 8
                strokeWidth: 2.2
                spinColor: win.isGoalRunning ? "#67E8F9" : "#E0EEFF"
            }

            // Clean matte frosted disc (54x54)
            Rectangle {
                anchors.fill: parent
                radius: width * 0.5
                scale: floatingOrb.isRecState ? 1.05 : 1.0
                Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

                gradient: Gradient {
                    GradientStop {
                        position: 0.0
                        color: floatingOrb.isRecState
                            ? "#C716B076"
                            : (win.isGoalRunning
                                ? "#940E4A68"
                                : (win.isGoalPaused ? "#8F5C3E0E" : theme.orbBgA))
                    }
                    GradientStop {
                        position: 1.0
                        color: floatingOrb.isRecState
                            ? "#B8129663"
                            : (win.isGoalRunning
                                ? "#880B3B54"
                                : (win.isGoalPaused ? "#824A310A" : theme.orbBgB))
                    }
                }

                border.width: (win.isGoalRunning || win.isGoalPaused) ? 1.5 : 1.0
                border.color: win.isGoalRunning
                    ? "#A667E8F9"
                    : (win.isGoalPaused ? "#99FBBF24" : (win.darkMode ? "#38FFFFFF" : "#80FFFFFF"))
            }

            VoiceWaveBars {
                visible: floatingOrb.isRecState
                anchors.centerIn: parent
                barColor: "#FFFFFF"
            }

            HomeIcon {
                visible: !floatingOrb.isRecState
                anchors.centerIn: parent
                width: 22; height: 22
                glyph: (win.isGoalRunning || win.isGoalPaused) ? "target" : "spark"
                ink: win.isGoalRunning
                    ? "#67E8F9"
                    : (win.isGoalPaused ? "#FBBF24" : (win.darkMode ? "#FFFFFF" : theme.ink))
            }

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.PointingHandCursor
                onPressed: mouse => dragState.begin(mouse, floatingOrb)
                onPositionChanged: mouse => dragState.update(mouse, floatingOrb)
                onReleased: (mouse) => {
                    const wasMoved = dragState.finish()
                    if (wasMoved)
                        return
                    if (mouse.button === Qt.RightButton) {
                        if (win.agent && typeof win.agent.toggleLive === "function")
                            win.agent.toggleLive()
                    } else {
                        win.setCompactOrb(false, false)
                    }
                }
            }
        }
    }
}
