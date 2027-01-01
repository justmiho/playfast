import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Minimalist Apple-style frosted glass AI floating companion (A+B hybrid):
// - Expanded Spotlight-style input pill (Voice + Input + Goal / Recent Tasks / Collapse to Orb)
// - Compact 52x52 Frosted Floating Orb (drag across monitors, left-click expand, right-click voice)
// Subtitles live in dedicated click-through AgentCaptionWindow anchored to activeScreenRect.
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
    property bool initialCompactOrb: false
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
    signal compactOrbCommitted(bool compact)

    // Remote mode: owned by main window via transientParent so it floats over SDL WS_CHILD without forcing global topmost.
    // Local mode: independent always-on-top native floating companion excluded from capture via WDA_EXCLUDEFROMCAPTURE.
    flags: localDesktopMode
        ? (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint)
        : (Qt.Tool | Qt.FramelessWindowHint)
    color: "transparent"

    // Apple HIG restrained glass palette
    readonly property color glassFill: darkMode ? "#CC161922" : "#E4FAFBFD"
    readonly property color cardGlassFill: darkMode ? "#D8191D28" : "#ECFFFFFF"
    readonly property color glassBorder: darkMode ? Qt.rgba(1, 1, 1, 0.15) : Qt.rgba(0.06, 0.09, 0.16, 0.10)
    readonly property color glassInnerHighlight: darkMode ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(1, 1, 1, 0.90)
    readonly property color fgColor: darkMode ? "#F5F5F7" : "#1D1D1F"
    readonly property color secondaryColor: darkMode ? "#AEAEB2" : "#636366"
    readonly property color mutedColor: darkMode ? "#8E8E93" : "#8E8E93"
    readonly property color aiColor: darkMode ? "#64D2FF" : "#0071E3"
    readonly property color blueColor: darkMode ? "#0A84FF" : "#007AFF"
    readonly property color roseColor: darkMode ? "#FF453A" : "#FF3B30"
    readonly property color emeraldColor: darkMode ? "#30D158" : "#34C759"
    readonly property color amberColor: darkMode ? "#FFD60A" : "#FF9F0A"
    readonly property color hoverFill: darkMode ? Qt.rgba(1, 1, 1, 0.10) : Qt.rgba(0.06, 0.09, 0.16, 0.07)
    readonly property color subtleDivider: darkMode ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0.06, 0.09, 0.16, 0.09)

    // Active drawer: "" | "activity"
    property string activeDrawer: ""
    property bool compactOrb: initialCompactOrb
    property bool editingGoal: false
    property bool userMoved: false
    property bool positionInitialized: false
    property int pillX: 0
    property int pillY: 0
    property real wavePhase: 0

    readonly property int shadowPad: 10
    readonly property int orbSize: 52
    readonly property int expandedBarWidth: Math.min(
        500,
        Math.max(380, (localDesktopMode
            ? (targetBounds.width > 0 ? targetBounds.width : 1280)
            : (transientParent ? transientParent.width : 800)) - 36))
    readonly property int expandedBarHeight: 48
    readonly property int barWidth: compactOrb ? orbSize : expandedBarWidth
    readonly property int barHeight: compactOrb ? orbSize : expandedBarHeight
    readonly property int goalBarHeight: 36
    readonly property int playbookToastHeight: 34

    readonly property string currentGoalText: (agent && agent.goalText !== undefined) ? String(agent.goalText) : ""
    readonly property string currentGoalState: (agent && agent.goalState !== undefined) ? String(agent.goalState) : ""
    readonly property bool showGoalBar: !compactOrb && (editingGoal || currentGoalText.length > 0)
    readonly property bool showPlaybookToast: !compactOrb && Boolean(agent && agent.hasPlaybookToast && activeDrawer === "")
    readonly property bool showReplyCard: !compactOrb && Boolean(agent && agent.replyText.length > 0 && activeDrawer === "")
    readonly property bool showDrawerCard: !compactOrb && activeDrawer === "activity"

    readonly property int topCardHeight: showDrawerCard ? drawerCard.implicitHeight
                                        : (showReplyCard ? replyCard.implicitHeight : 0)
    readonly property int topGapHeight: topCardHeight > 0 ? 8 : 0
    readonly property int goalSectionHeight: showGoalBar ? (goalBarHeight + 8) : 0
    readonly property int toastSectionHeight: showPlaybookToast ? (playbookToastHeight + 8) : 0

    // Reference screen bounds for automatic up/down layout & multi-monitor caption anchoring.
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

    readonly property bool expandUpward: (pillY + barHeight * 0.5) >= (activeScreenRect.y + activeScreenRect.height * 0.5)
    readonly property int maxDrawerHeight: {
        const edgeMargin = 14
        const avail = expandUpward
            ? ((pillY - activeScreenRect.y) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
            : ((activeScreenRect.y + activeScreenRect.height) - (pillY + barHeight) - goalSectionHeight - toastSectionHeight - 10 - edgeMargin)
        return Math.max(120, Math.min(300, avail))
    }
    readonly property int upperStackHeight: expandUpward ? (topCardHeight + topGapHeight + toastSectionHeight + goalSectionHeight) : 0
    readonly property int lowerStackHeight: expandUpward ? 0 : (goalSectionHeight + toastSectionHeight + topGapHeight + topCardHeight)

    // Exact visual bounds in global desktop coordinates (excluding transparent shadow padding) for AgentCaptionWindow.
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
        if (localDesktopMode || !transientParent) {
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

    function setCompactOrb(compact, focusAfterExpand) {
        const nextCompact = Boolean(compact)
        if (nextCompact === compactOrb) {
            if (!nextCompact && focusAfterExpand) {
                Qt.callLater(() => focusInput())
            }
            return
        }
        if (nextCompact) {
            activeDrawer = ""
            editingGoal = false
            // Anchor orb right under the right-hand collapse button for effortless cursor continuity.
            const nextX = pillX + expandedBarWidth - orbSize
            const nextY = pillY + Math.round((expandedBarHeight - orbSize) * 0.5)
            compactOrb = true
            userMoved = true
            applyClampedPillPos(nextX, nextY)
            compactOrbCommitted(true)
            positionCommitted(pillX, pillY)
        } else {
            // Expand leftward from orb's right edge, auto-clamping rightward if near left monitor edge.
            const nextX = pillX + orbSize - expandedBarWidth
            const nextY = pillY - Math.round((expandedBarHeight - orbSize) * 0.5)
            compactOrb = false
            applyClampedPillPos(nextX, nextY)
            compactOrbCommitted(false)
            if (userMoved) {
                positionCommitted(pillX, pillY)
            }
            if (focusAfterExpand) {
                Qt.callLater(() => focusInput())
            }
        }
    }

    function toggleCompactOrb() {
        setCompactOrb(!compactOrb, compactOrb)
    }

    function focusInput() {
        if (compactOrb) {
            setCompactOrb(false, false)
        }
        raise()
        requestActivate()
        draftInput.forceActiveFocus()
    }

    function toggleDrawer(kind) {
        if (kind !== "activity") {
            activeDrawer = ""
            return
        }
        if (compactOrb) {
            setCompactOrb(false, false)
        }
        activeDrawer = (activeDrawer === "activity") ? "" : "activity"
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
        if (compactOrb) {
            setCompactOrb(false, false)
        }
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

    // Reusable Apple frosted glass card / pill surface with soft layered shadow & top specular highlight
    component FrostedGlass: Item {
        property real cornerRadius: 20
        property color fillColor: win.glassFill
        property color borderColor: win.glassBorder
        property bool elevatedShadow: true

        Rectangle {
            visible: parent.elevatedShadow
            anchors.fill: parent
            anchors.margins: -5
            anchors.topMargin: -2
            anchors.bottomMargin: -8
            radius: parent.cornerRadius + 5
            color: win.darkMode ? Qt.rgba(0, 0, 0, 0.22) : Qt.rgba(0.06, 0.09, 0.16, 0.06)
        }
        Rectangle {
            visible: parent.elevatedShadow
            anchors.fill: parent
            anchors.margins: -2
            anchors.topMargin: 0
            anchors.bottomMargin: -4
            radius: parent.cornerRadius + 2
            color: win.darkMode ? Qt.rgba(0, 0, 0, 0.28) : Qt.rgba(0.06, 0.09, 0.16, 0.08)
        }
        Rectangle {
            anchors.fill: parent
            radius: parent.cornerRadius
            color: parent.fillColor
            border.width: 1
            border.color: parent.borderColor
            clip: true

            Rectangle {
                anchors.fill: parent
                anchors.margins: 1
                radius: Math.max(0, parent.radius - 1)
                gradient: Gradient {
                    GradientStop { position: 0.0; color: win.darkMode ? Qt.rgba(1, 1, 1, 0.10) : Qt.rgba(1, 1, 1, 0.58) }
                    GradientStop { position: 0.40; color: win.darkMode ? Qt.rgba(1, 1, 1, 0.02) : Qt.rgba(1, 1, 1, 0.14) }
                    GradientStop { position: 1.0; color: win.darkMode ? Qt.rgba(0, 0, 0, 0.06) : Qt.rgba(0.90, 0.93, 0.98, 0.10) }
                }
            }
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: Math.min(parent.width * 0.25, parent.radius * 0.65)
                anchors.rightMargin: Math.min(parent.width * 0.25, parent.radius * 0.65)
                anchors.topMargin: 1
                height: 1
                color: win.glassInnerHighlight
            }
        }
    }

    component SubtleTextBtn: Rectangle {
        property string labelText: ""
        property bool destructive: false
        signal triggered()
        implicitHeight: 26
        implicitWidth: Math.max(48, lbl.implicitWidth + 16)
        radius: 13
        color: ma.containsMouse
            ? (destructive ? Qt.alpha(win.roseColor, 0.14) : win.hoverFill)
            : "transparent"
        Label {
            id: lbl
            anchors.centerIn: parent
            text: parent.labelText
            color: parent.destructive
                ? (ma.containsMouse ? win.roseColor : win.secondaryColor)
                : (ma.containsMouse ? win.fgColor : win.secondaryColor)
            font.pixelSize: 12
            font.weight: Font.Medium
        }
        MouseArea {
            id: ma
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: parent.triggered()
        }
    }

    // Unified Apple SF-style 1.4px vector icons
    component TargetBullseyeIcon: Canvas {
        property color strokeColor: win.secondaryColor
        implicitWidth: 16
        implicitHeight: 16
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.fillStyle = strokeColor
            ctx.lineWidth = 1.4
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            const cx = width * 0.5
            const cy = height * 0.5
            ctx.beginPath()
            ctx.arc(cx, cy, 5.8, 0, Math.PI * 2)
            ctx.stroke()
            ctx.beginPath()
            ctx.arc(cx, cy, 2.9, 0, Math.PI * 2)
            ctx.stroke()
            ctx.beginPath()
            ctx.arc(cx, cy, 1.0, 0, Math.PI * 2)
            ctx.fill()
        }
    }

    component HistoryClockIcon: Canvas {
        property color strokeColor: win.secondaryColor
        implicitWidth: 16
        implicitHeight: 16
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.lineWidth = 1.4
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            const cx = width * 0.5
            const cy = height * 0.5
            ctx.beginPath()
            ctx.arc(cx, cy, 5.6, -Math.PI * 0.72, Math.PI * 1.15, false)
            ctx.stroke()
            // Counter-clockwise arrowhead
            ctx.beginPath()
            ctx.moveTo(2.4, 3.8)
            ctx.lineTo(2.4, 6.6)
            ctx.lineTo(5.2, 6.6)
            ctx.stroke()
            // Clock hands
            ctx.beginPath()
            ctx.moveTo(cx, cy - 3.0)
            ctx.lineTo(cx, cy + 0.3)
            ctx.lineTo(cx + 2.4, cy + 1.8)
            ctx.stroke()
        }
    }

    component OrbToggleIcon: Canvas {
        property color strokeColor: win.secondaryColor
        implicitWidth: 16
        implicitHeight: 16
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.fillStyle = strokeColor
            ctx.lineWidth = 1.4
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            const cx = width * 0.5
            const cy = height * 0.5
            // Outer sleek orb ring
            ctx.beginPath()
            ctx.arc(cx, cy, 5.7, 0, Math.PI * 2)
            ctx.stroke()
            // Inner glowing core dot
            ctx.beginPath()
            ctx.arc(cx, cy, 2.2, 0, Math.PI * 2)
            ctx.fill()
        }
    }

    component SparkleOrbGlyph: Canvas {
        property color strokeColor: win.fgColor
        implicitWidth: 22
        implicitHeight: 22
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.fillStyle = strokeColor
            const cx = width * 0.5
            const cy = height * 0.5
            const rOut = 8.2
            const rIn = 2.4
            ctx.beginPath()
            ctx.moveTo(cx, cy - rOut)
            ctx.quadraticCurveTo(cx + rIn * 0.5, cy - rIn * 0.5, cx + rOut, cy)
            ctx.quadraticCurveTo(cx + rIn * 0.5, cy + rIn * 0.5, cx, cy + rOut)
            ctx.quadraticCurveTo(cx - rIn * 0.5, cy + rIn * 0.5, cx - rOut, cy)
            ctx.quadraticCurveTo(cx - rIn * 0.5, cy - rIn * 0.5, cx, cy - rOut)
            ctx.closePath()
            ctx.fill()
        }
    }

    component CloseGlyph: Canvas {
        property color strokeColor: win.secondaryColor
        implicitWidth: 12
        implicitHeight: 12
        onStrokeColorChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.lineWidth = 1.45
            ctx.lineCap = "round"
            ctx.beginPath()
            ctx.moveTo(3, 3); ctx.lineTo(9, 9)
            ctx.moveTo(9, 3); ctx.lineTo(3, 9)
            ctx.stroke()
        }
    }

    Item {
        id: stageRoot
        x: win.shadowPad
        y: win.shadowPad
        width: win.barWidth
        height: win.upperStackHeight + win.barHeight + win.lowerStackHeight

        // =====================================================================
        // 1. Recent Tasks Drawer (minimalist frosted card; includes History / Settings / Hide links)
        // =====================================================================
        Item {
            id: drawerCard
            objectName: "agentDrawerCard"
            visible: win.showDrawerCard
            x: 0
            y: win.expandUpward ? 0 : (win.barHeight + win.goalSectionHeight + win.toastSectionHeight + win.topGapHeight)
            width: win.barWidth
            height: implicitHeight
            implicitHeight: Math.min(win.maxDrawerHeight, drawerHeader.implicitHeight + drawerBody.implicitHeight + drawerFooter.implicitHeight + 48)

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: 20
                fillColor: win.cardGlassFill
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 14
                anchors.topMargin: 13
                anchors.bottomMargin: 10
                spacing: 8

                RowLayout {
                    id: drawerHeader
                    Layout.fillWidth: true
                    Label {
                        text: (win.agent && win.agent.hasActiveTask) ? qsTr("正在执行") : qsTr("最近任务")
                        color: win.fgColor
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                    Rectangle {
                        implicitWidth: 24; implicitHeight: 24; radius: 12
                        color: closeDrawerMa.containsMouse ? win.hoverFill : "transparent"
                        CloseGlyph {
                            anchors.centerIn: parent
                            strokeColor: closeDrawerMa.containsMouse ? win.fgColor : win.mutedColor
                        }
                        MouseArea {
                            id: closeDrawerMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: win.activeDrawer = ""
                        }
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
                        width: drawerScroll.availableWidth > 0 ? drawerScroll.availableWidth : Math.max(1, drawerCard.width - 30)
                        spacing: 4

                        Label {
                            visible: !win.agent || win.agent.tasks.length === 0
                            text: qsTr("输入或说出指令后，任务会出现在这里。")
                            color: win.mutedColor
                            font.pixelSize: 12
                            Layout.topMargin: 6
                            Layout.bottomMargin: 6
                        }

                        Repeater {
                            model: win.agent ? win.agent.tasks.slice(0, 4) : []
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 32
                                radius: 10
                                color: rowMa.containsMouse ? win.hoverFill : "transparent"
                                MouseArea {
                                    id: rowMa
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    acceptedButtons: Qt.NoButton
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 6
                                    spacing: 9
                                    Rectangle {
                                        implicitWidth: 7; implicitHeight: 7; radius: 3.5
                                        color: modelData.state === "active" ? win.aiColor
                                             : (modelData.state === "done" ? win.emeraldColor : win.roseColor)
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: modelData.title || ""
                                        textFormat: Text.PlainText
                                        color: win.fgColor
                                        font.pixelSize: 13
                                        font.weight: modelData.state === "active" ? Font.Medium : Font.Normal
                                        elide: Text.ElideRight
                                    }
                                    SubtleTextBtn {
                                        visible: modelData.state === "active"
                                        labelText: qsTr("停止")
                                        destructive: true
                                        onTriggered: if (win.agent) win.agent.stopTask(false)
                                    }
                                    SubtleTextBtn {
                                        visible: modelData.state !== "active"
                                        labelText: qsTr("重跑")
                                        onTriggered: if (win.agent) win.agent.rerunTask(modelData.title)
                                    }
                                }
                            }
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: win.subtleDivider }

                RowLayout {
                    id: drawerFooter
                    Layout.fillWidth: true
                    spacing: 4
                    SubtleTextBtn {
                        objectName: "agentDrawerHistoryBtn"
                        labelText: qsTr("完整历史")
                        onTriggered: {
                            win.activeDrawer = ""
                            win.openHistoryRequested()
                        }
                    }
                    SubtleTextBtn {
                        objectName: "agentDrawerSettingsBtn"
                        labelText: qsTr("AI 设置")
                        onTriggered: {
                            win.activeDrawer = ""
                            win.openSettingsRequested()
                        }
                    }
                    Item { Layout.fillWidth: true }
                    SubtleTextBtn {
                        objectName: "agentDrawerHideBtn"
                        labelText: qsTr("隐藏悬浮条")
                        onTriggered: {
                            win.activeDrawer = ""
                            win.dismissRequested()
                        }
                    }
                }
            }
        }

        // =====================================================================
        // 2. Reply Card (when routeRepliesToCaptions is OFF and no drawer open)
        // =====================================================================
        Item {
            id: replyCard
            objectName: "agentReplyCard"
            visible: win.showReplyCard
            x: 0
            y: win.expandUpward ? 0 : (win.barHeight + win.goalSectionHeight + win.toastSectionHeight + win.topGapHeight)
            width: win.barWidth
            height: implicitHeight
            implicitHeight: Math.min(240, replyRow.implicitHeight + 22)

            readonly property string effectiveRole: (win.agent && win.agent.replyRole !== undefined && String(win.agent.replyRole).length > 0)
                                                    ? String(win.agent.replyRole)
                                                    : ((win.agent && win.agent.replyWarning) ? "warning"
                                                       : ((win.agent && win.agent.replyVoice) ? "user" : "ai"))
            readonly property color roleInk: effectiveRole === "warning" ? win.amberColor
                                           : (effectiveRole === "user" ? win.fgColor : win.aiColor)
            readonly property string rolePrefix: effectiveRole === "warning" ? "⚠ "
                                               : (effectiveRole === "user" ? qsTr("你说：") : "✦ AI：")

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

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: 18
                fillColor: win.cardGlassFill
                borderColor: replyCard.effectiveRole === "warning" ? Qt.alpha(win.amberColor, 0.45) : win.glassBorder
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
                    Layout.maximumHeight: 190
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
                Rectangle {
                    Layout.alignment: Qt.AlignTop
                    implicitWidth: 24; implicitHeight: 24; radius: 12
                    color: closeReplyMa.containsMouse ? win.hoverFill : "transparent"
                    CloseGlyph {
                        anchors.centerIn: parent
                        strokeColor: closeReplyMa.containsMouse ? win.fgColor : win.mutedColor
                    }
                    MouseArea {
                        id: closeReplyMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (win.agent) win.agent.clearReply()
                    }
                }
            }
        }

        // =====================================================================
        // 3. Playbook Auto-Learned Toast Pill (frosted capsule)
        // =====================================================================
        Item {
            id: playbookToastBar
            objectName: "agentPlaybookToast"
            visible: win.showPlaybookToast
            x: 0
            y: win.expandUpward
                ? (win.upperStackHeight - win.goalSectionHeight - win.toastSectionHeight)
                : (win.barHeight + win.goalSectionHeight + 8)
            width: win.barWidth
            height: win.playbookToastHeight

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: 17
                fillColor: win.cardGlassFill
                borderColor: Qt.alpha(win.emeraldColor, 0.45)
                elevatedShadow: false
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 13
                anchors.rightMargin: 8
                spacing: 8

                Rectangle {
                    implicitWidth: 7; implicitHeight: 7; radius: 3.5
                    color: win.emeraldColor
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("已记住 [%1]：%2")
                        .arg(win.agent && win.agent.playbookToastLabel ? win.agent.playbookToastLabel : qsTr("全局"))
                        .arg(win.agent && win.agent.playbookToastRule ? win.agent.playbookToastRule : "")
                    color: win.fgColor
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                SubtleTextBtn {
                    objectName: "agentPlaybookUndoBtn"
                    labelText: qsTr("撤销")
                    onTriggered: if (win.agent && typeof win.agent.undoPlaybookToast === "function") win.agent.undoPlaybookToast()
                }
                Rectangle {
                    implicitWidth: 22; implicitHeight: 22; radius: 11
                    color: dismissPbMa.containsMouse ? win.hoverFill : "transparent"
                    CloseGlyph {
                        anchors.centerIn: parent
                        strokeColor: dismissPbMa.containsMouse ? win.fgColor : win.mutedColor
                    }
                    MouseArea {
                        id: dismissPbMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (win.agent && typeof win.agent.dismissPlaybookToast === "function") win.agent.dismissPlaybookToast()
                    }
                }
            }
        }

        // =====================================================================
        // 4. Slim Frosted Goal Pill (auto-placed 8px above or below pillBar)
        // =====================================================================
        Item {
            id: goalBar
            objectName: "agentGoalBar"
            visible: win.showGoalBar
            x: 0
            y: win.expandUpward ? (win.upperStackHeight - win.goalSectionHeight) : (win.barHeight + 8)
            width: win.barWidth
            height: win.goalBarHeight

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

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: 18
                fillColor: win.cardGlassFill
                borderColor: win.editingGoal ? Qt.alpha(win.blueColor, 0.70) : win.glassBorder
                elevatedShadow: false
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 13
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
                    implicitHeight: 26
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
                    implicitHeight: 28
                    font.pixelSize: 13
                    color: win.fgColor
                    placeholderTextColor: win.mutedColor
                    placeholderText: qsTr("输入持续目标，回车开始…")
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

                // Play / Pause circle button
                Rectangle {
                    objectName: "agentGoalToggleBtn"
                    implicitWidth: 24; implicitHeight: 24; radius: 12
                    readonly property bool isRunningNow: !win.editingGoal && win.currentGoalState === "running"
                    color: togMa.containsMouse ? win.hoverFill : "transparent"
                    Canvas {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        property bool showPause: parent.isRunningNow
                        property color pen: togMa.containsMouse ? win.fgColor : (parent.isRunningNow ? win.aiColor : win.mutedColor)
                        onShowPauseChanged: requestPaint()
                        onPenChanged: requestPaint()
                        onPaint: {
                            const ctx = getContext("2d")
                            ctx.reset()
                            ctx.strokeStyle = pen
                            ctx.fillStyle = pen
                            ctx.lineWidth = 1.35
                            ctx.lineCap = "round"
                            ctx.beginPath()
                            ctx.arc(7, 7, 5.5, 0, Math.PI * 2)
                            ctx.stroke()
                            if (showPause) {
                                ctx.beginPath()
                                ctx.moveTo(5.6, 4.9); ctx.lineTo(5.6, 9.1)
                                ctx.moveTo(8.4, 4.9); ctx.lineTo(8.4, 9.1)
                                ctx.stroke()
                            } else {
                                ctx.beginPath()
                                ctx.moveTo(5.8, 4.7); ctx.lineTo(9.7, 7.0); ctx.lineTo(5.8, 9.3); ctx.closePath()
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

                // Delete goal button
                Rectangle {
                    objectName: "agentGoalDeleteBtn"
                    implicitWidth: 24; implicitHeight: 24; radius: 12
                    color: delMa.containsMouse ? Qt.alpha(win.roseColor, 0.14) : "transparent"
                    CloseGlyph {
                        anchors.centerIn: parent
                        strokeColor: delMa.containsMouse ? win.roseColor : win.mutedColor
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
                    ToolTip.text: qsTr("清除目标")
                }
            }
        }

        // =====================================================================
        // 5A. Mode A: Expanded Minimalist Apple Spotlight Pill Bar
        // =====================================================================
        Item {
            id: pillBar
            objectName: "agentPillBar"
            visible: !win.compactOrb
            x: 0
            y: win.upperStackHeight
            width: win.expandedBarWidth
            height: win.expandedBarHeight

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: height * 0.5
                fillColor: win.glassFill
                borderColor: draftInput.activeFocus ? Qt.alpha(win.blueColor, 0.70) : win.glassBorder
            }

            // Drag handle across bar background (global coordinates avoid midline flip jitter)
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
                        if (Math.abs(dx) >= 2 || Math.abs(dy) >= 2) {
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
                anchors.leftMargin: 8
                anchors.rightMargin: 9
                spacing: 6

                // Left Voice & Status Pill
                Rectangle {
                    id: micPill
                    objectName: "agentMicPill"
                    implicitHeight: 32
                    implicitWidth: micRow.implicitWidth + 20
                    radius: 16
                    readonly property color badgeAccent: win.agent ? win.agent.statusColor : win.mutedColor
                    color: Qt.alpha(badgeAccent, micArea.containsMouse ? 0.24 : 0.14)
                    RowLayout {
                        id: micRow
                        anchors.centerIn: parent
                        spacing: 6

                        Row {
                            spacing: 2
                            visible: Boolean(win.agent && win.agent.liveOn)
                            Repeater {
                                model: [0.55, 1.0, 0.80, 0.50]
                                Rectangle {
                                    width: 2.2
                                    radius: 1.1
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: micPill.badgeAccent
                                    height: Math.max(4, Math.round(13 * modelData * (0.35 + 0.65 * Math.abs(Math.sin(win.wavePhase + index * 1.1)))))
                                }
                            }
                        }
                        Rectangle {
                            visible: !(win.agent && win.agent.liveOn)
                            implicitWidth: 7; implicitHeight: 7; radius: 3.5
                            color: micPill.badgeAccent
                        }
                        Label {
                            text: win.agent ? win.agent.statusBadge : qsTr("离线")
                            color: micPill.badgeAccent
                            font.pixelSize: 12
                            font.weight: Font.Medium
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
                    ToolTip.delay: 450
                    ToolTip.text: (win.agent && win.agent.liveOn) ? qsTr("暂停实时语音 (Ctrl+Space)") : qsTr("开启实时语音 (Ctrl+Space)")
                }

                // Remote target micro-pill (hidden in local mode to keep bar ultra-clean)
                Rectangle {
                    id: targetBadge
                    objectName: "agentTargetBadge"
                    visible: !win.localDesktopMode
                    implicitHeight: 22
                    implicitWidth: Math.min(104, targetLbl.implicitWidth + 14)
                    radius: 11
                    color: Qt.alpha(win.blueColor, win.darkMode ? 0.18 : 0.12)
                    border.width: 1
                    border.color: Qt.alpha(win.blueColor, 0.32)

                    Label {
                        id: targetLbl
                        anchors.centerIn: parent
                        width: Math.min(implicitWidth, 90)
                        elide: Text.ElideRight
                        text: win.targetLabel.length > 0 ? win.targetLabel : qsTr("远端")
                        color: win.blueColor
                        font.pixelSize: 11
                        font.weight: Font.Medium
                    }
                    MouseArea {
                        id: targetBadgeMa
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                    }
                    ToolTip.visible: targetBadgeMa.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 400
                    ToolTip.text: qsTr("当前控制远端电脑：%1").arg(targetLbl.text)
                }

                // Center Minimalist Input Field
                TextField {
                    id: draftInput
                    objectName: "agentDraftInput"
                    Layout.fillWidth: true
                    implicitHeight: 32
                    font.pixelSize: 14
                    color: win.fgColor
                    placeholderTextColor: win.mutedColor
                    placeholderText: (win.agent && win.agent.busy) ? qsTr("补充指令…")
                                   : (win.agent && win.agent.liveOn) ? qsTr("问点什么，或直接说话…")
                                   : qsTr("输入指令…")
                    background: null
                    leftPadding: 4
                    rightPadding: 2
                    selectByMouse: true
                    onAccepted: win.submitText()
                }

                // Dynamic Circular Send / Stop Action Button
                Rectangle {
                    visible: draftInput.text.trim().length > 0 || Boolean(win.agent && win.agent.busy)
                    readonly property bool isSend: draftInput.text.trim().length > 0
                    implicitWidth: 28; implicitHeight: 28; radius: 14
                    color: isSend
                        ? (actionMa.pressed ? Qt.darker(win.blueColor, 1.12) : win.blueColor)
                        : (actionMa.pressed ? Qt.darker(win.roseColor, 1.12) : win.roseColor)

                    Canvas {
                        anchors.centerIn: parent
                        width: 14; height: 14
                        property bool sendMode: parent.isSend
                        onSendModeChanged: requestPaint()
                        onPaint: {
                            const ctx = getContext("2d")
                            ctx.reset()
                            ctx.strokeStyle = "#FFFFFF"
                            ctx.fillStyle = "#FFFFFF"
                            ctx.lineWidth = 1.7
                            ctx.lineCap = "round"
                            ctx.lineJoin = "round"
                            if (sendMode) {
                                ctx.beginPath()
                                ctx.moveTo(7, 11.0); ctx.lineTo(7, 3.2)
                                ctx.moveTo(3.8, 6.4); ctx.lineTo(7, 3.2); ctx.lineTo(10.2, 6.4)
                                ctx.stroke()
                            } else {
                                ctx.fillRect(4.3, 4.3, 5.4, 5.4)
                            }
                        }
                    }
                    MouseArea {
                        id: actionMa
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (parent.isSend) win.submitText()
                            else if (win.agent) win.agent.stopTask(false)
                        }
                    }
                    ToolTip.visible: actionMa.containsMouse
                    ToolTip.delay: 400
                    ToolTip.text: parent.isSend ? qsTr("发送 (Enter)") : qsTr("停止任务 (Esc)")
                }

                // Hairline Divider
                Rectangle {
                    implicitWidth: 1
                    implicitHeight: 18
                    color: win.subtleDivider
                }

                // Right 3 Minimalist Primary Tools: Goal · Recent Tasks / History · Toggle Orb
                Rectangle {
                    objectName: "agentToolGoal"
                    implicitWidth: 30; implicitHeight: 30; radius: 15
                    readonly property bool active: win.showGoalBar
                    color: active ? Qt.alpha(win.blueColor, 0.20) : (goalBtnMa.containsMouse ? win.hoverFill : "transparent")
                    TargetBullseyeIcon {
                        anchors.centerIn: parent
                        strokeColor: parent.active ? win.blueColor : (goalBtnMa.containsMouse ? win.fgColor : win.secondaryColor)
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

                Rectangle {
                    objectName: "agentToolActivity"
                    implicitWidth: 30; implicitHeight: 30; radius: 15
                    readonly property bool active: win.activeDrawer === "activity"
                    color: active ? Qt.alpha(win.blueColor, 0.20) : (actBtnMa.containsMouse ? win.hoverFill : "transparent")
                    HistoryClockIcon {
                        anchors.centerIn: parent
                        strokeColor: parent.active ? win.blueColor : (actBtnMa.containsMouse ? win.fgColor : win.secondaryColor)
                    }
                    MouseArea {
                        id: actBtnMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.toggleDrawer("activity")
                    }
                    ToolTip.visible: actBtnMa.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("最近任务与历史")
                }

                Rectangle {
                    objectName: "agentToolOrb"
                    implicitWidth: 30; implicitHeight: 30; radius: 15
                    color: orbBtnMa.containsMouse ? win.hoverFill : "transparent"
                    OrbToggleIcon {
                        anchors.centerIn: parent
                        strokeColor: orbBtnMa.containsMouse ? win.fgColor : win.secondaryColor
                    }
                    MouseArea {
                        id: orbBtnMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.setCompactOrb(true, false)
                    }
                    ToolTip.visible: orbBtnMa.containsMouse && win.activeDrawer === ""
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("切换为悬浮球")
                }
            }
        }

        // =====================================================================
        // 5B. Mode B: Compact Apple Frosted Glass Floating Orb (52x52)
        // =====================================================================
        Item {
            id: floatingOrb
            objectName: "agentFloatingOrb"
            visible: win.compactOrb
            x: 0
            y: 0
            width: win.orbSize
            height: win.orbSize

            readonly property color orbAccent: win.agent ? win.agent.statusColor : win.blueColor
            readonly property bool orbActive: Boolean(win.agent && (win.agent.liveOn || win.agent.busy || win.agent.goalRunning))

            FrostedGlass {
                anchors.fill: parent
                cornerRadius: win.orbSize * 0.5
                fillColor: win.glassFill
                borderColor: floatingOrb.orbActive
                    ? Qt.alpha(floatingOrb.orbAccent, 0.62)
                    : (orbMa.containsMouse ? Qt.alpha(win.blueColor, 0.52) : win.glassBorder)
            }

            // Subtle internal ambient radial tint when active or hovered
            Rectangle {
                anchors.fill: parent
                anchors.margins: 4
                radius: (width) * 0.5
                color: Qt.alpha(floatingOrb.orbAccent, floatingOrb.orbActive ? 0.16 : (orbMa.containsMouse ? 0.10 : 0.06))
            }

            // Live 4-bar waveform when voice is ON; otherwise sleek Apple sparkle glyph
            Row {
                anchors.centerIn: parent
                spacing: 2.5
                visible: Boolean(win.agent && win.agent.liveOn)
                Repeater {
                    model: [0.55, 1.0, 0.82, 0.52]
                    Rectangle {
                        width: 2.6
                        radius: 1.3
                        anchors.verticalCenter: parent.verticalCenter
                        color: floatingOrb.orbAccent
                        height: Math.max(5, Math.round(18 * modelData * (0.35 + 0.65 * Math.abs(Math.sin(win.wavePhase + index * 1.1)))))
                    }
                }
            }

            SparkleOrbGlyph {
                anchors.centerIn: parent
                visible: !(win.agent && win.agent.liveOn)
                strokeColor: floatingOrb.orbActive ? floatingOrb.orbAccent : win.fgColor
            }

            // Tiny status indicator dot at bottom-right when controlling a remote PC
            Rectangle {
                visible: !win.localDesktopMode
                width: 10; height: 10; radius: 5
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.rightMargin: 3
                anchors.bottomMargin: 3
                color: win.blueColor
                border.width: 2
                border.color: win.darkMode ? "#161922" : "#FFFFFF"
            }

            MouseArea {
                id: orbMa
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.PointingHandCursor
                property point pressGlobalPos: Qt.point(0, 0)
                property int startPillX: 0
                property int startPillY: 0
                property bool dragged: false

                onPressed: mouse => {
                    if (mouse.button === Qt.RightButton) {
                        if (win.agent) win.agent.toggleLive()
                        return
                    }
                    pressGlobalPos = orbMa.mapToGlobal(mouse.x, mouse.y)
                    startPillX = win.pillX
                    startPillY = win.pillY
                    dragged = false
                }
                onPositionChanged: mouse => {
                    if (pressed && (mouse.buttons & Qt.LeftButton)) {
                        const curGlobal = orbMa.mapToGlobal(mouse.x, mouse.y)
                        const dx = curGlobal.x - pressGlobalPos.x
                        const dy = curGlobal.y - pressGlobalPos.y
                        if (Math.abs(dx) >= 3 || Math.abs(dy) >= 3) {
                            win.userMoved = true
                            dragged = true
                            win.applyClampedPillPos(startPillX + dx, startPillY + dy)
                        }
                    }
                }
                onReleased: mouse => {
                    if (mouse.button !== Qt.LeftButton) return
                    if (dragged) {
                        dragged = false
                        win.positionCommitted(win.pillX, win.pillY)
                    } else {
                        win.setCompactOrb(false, true)
                    }
                }
            }

            ToolTip.visible: orbMa.containsMouse && !orbMa.pressed
            ToolTip.delay: 450
            ToolTip.text: (win.agent ? (win.agent.statusBadge + " · ") : "") + qsTr("左键展开输入条 · 右键切换语音 · 拖动移动")
        }
    }
}
