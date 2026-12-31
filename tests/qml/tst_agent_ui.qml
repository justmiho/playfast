import QtQuick
import QtQuick.Controls
import QtTest
import "../../app" as Client

Item {
    id: stage
    width: 1000; height: 700

    Component {
        id: mockAgentComponent
        QtObject {
            property bool remoteActive: true
            property bool hostAvailable: true
            property bool sessionConnected: true
            property bool barVisible: true
            property bool liveOn: false
            property bool busy: false
            property string statusLabel: "Ready"
            property string statusBadge: "就绪"
            property string statusDetail: ""
            property color statusColor: "#10B981"
            property string replyText: ""
            property string replyRole: "ai"
            property int replySeq: 0
            property bool replyWarning: false
            property bool replyVoice: false
            property string captionText: ""
            property string captionRole: "ai"
            property int captionSeq: 0
            property string goalText: ""
            property string goalState: ""
            property bool hasGoal: goalText.length > 0
            property bool goalRunning: goalText.length > 0 && goalState === "running"
            property bool goalBarShown: false
            property var tasks: [
                { key: "s1/t1", taskId: "t1", title: "在记事本输入测试文字", state: "done", notes: ["已定位窗口", "已完成输入"] }
            ]
            property var inkItems: [
                { shape: "rect", color: "#38BDF8", width: 4, points: [{x: 0.1, y: 0.1}, {x: 0.4, y: 0.4}], expiresAt: Date.now() + 10000 }
            ]
            property bool cursorVisible: true
            property real cursorNx: 0.5
            property real cursorNy: 0.5
            property string cursorVerb: "click"
            property var ripples: [
                { nx: 0.5, ny: 0.5, startedAt: Date.now(), expiresAt: Date.now() + 650 }
            ]
            property string dialect: "deepseek"
            property string url: "https://api.example.invalid/v1"
            property string model: "gpt-6"
            property bool hasApiKey: true
            property string asrMode: "local"
            property string asrProfile: "sensevoice-small"
            property string asrEndpoint: ""
            property string asrModel: ""
            property bool hasAsrApiKey: false
            property int captureMaxEdge: 1280
            property int captureJpegQuality: 58
            property string deviceTarget: "windows"
            property string displayTarget: "auto"
            property var remoteDisplays: [{ id: 1, name: "DISPLAY1" }, { id: 2, name: "DISPLAY25" }]
            property bool virtualCursor: true
            property bool routeRepliesToCaptions: true
            property bool ttsEnabled: false
            property int maxStepsPerTask: 160
            property int clickHoverMs: 30
            property int clickHoldMs: 45
            property bool gameClickMode: clickHoldMs >= 20
            property bool remoteEscStop: false
            property bool saving: false
            property string saveNotice: ""
            property bool saveNoticeOk: false

            property var sentTexts: []
            property int liveToggleCount: 0
            property int stopCount: 0
            property int clearInkCount: 0
            property int clearCompletedCount: 0
            property var lastSaved: null

            signal settingsChanged()
            signal stateChanged()
            signal replyChanged()
            signal goalChanged()
            signal overlayChanged()
            signal uiChanged()

            function sendText(t) {
                sentTexts.push(t)
                captionText = t
                captionRole = "user"
                captionSeq += 1
            }
            function toggleLive() { liveToggleCount += 1; liveOn = !liveOn }
            function stopTask(pauseVoice) {
                stopCount += 1
                if (goalRunning) goalState = "paused"
            }
            function setGoal(t, startNow) {
                const c = String(t || "").trim()
                if (!c.length) { clearGoal(); return }
                goalText = c
                goalState = startNow ? "running" : "paused"
            }
            function pauseGoal() { if (goalText.length) goalState = "paused" }
            function resumeGoal() { if (goalText.length) goalState = "running" }
            function toggleGoalRunning() {
                if (!goalText.length) return
                goalState = (goalState === "running") ? "paused" : "running"
            }
            function clearGoal() {
                goalText = ""
                goalState = ""
                goalBarShown = false
            }
            function setMaxStepsPerTask(n) { maxStepsPerTask = n }
            function setGameClickMode(g) { clickHoverMs = g ? 30 : 10; clickHoldMs = g ? 45 : 0 }
            function setRemoteEscStop(v) { remoteEscStop = v }
            function rerunTask(title) { sentTexts.push(title) }
            function clearReply() { replyText = "" }
            function clearInk() { clearInkCount += 1; inkItems = [] }
            function clearCompletedTasks() { clearCompletedCount += 1; tasks = [] }
            function handleEscapeKey() { stopCount += 1 }
            function refreshRemoteDisplays() {}
            function setDeviceTarget(t) { deviceTarget = t }
            function setDisplayTarget(t) { displayTarget = t }
            function setVirtualCursor(v) { virtualCursor = v }
            function setRouteRepliesToCaptions(v) { routeRepliesToCaptions = v }
            function setTtsEnabled(v) { ttsEnabled = v }
            function saveConfig(d, u, m, k, ck, am, ap, ae, amod, ak, cak, edge, qual, quick) {
                lastSaved = { dialect: d, url: u, model: m, key: k, quick: quick }
            }
        }
    }

    Component {
        id: mockThemeComponent
        QtObject {
            // Exact property names exposed by SettingsPage.qml
            property bool darkMode: true
            property color panel: "#19191c"
            property color inset: "#202024"
            property color well: "#131315"
            property color line: "#26262b"
            property color hoverFill: Qt.rgba(1, 1, 1, 0.06)
            property color ink: "#f2f3f6"
            property color muted: "#a7a9b4"
            property color accent: "#0a84ff"
            property color success: "#67da96"
            property color warning: "#ffab9b"
        }
    }

    Component {
        id: floatingComponent
        Client.AgentFloatingWindow {
            darkMode: true
            accent: "#0A84FF"
        }
    }

    Component {
        id: overlayComponent
        Client.AgentOverlayWindow {
            darkMode: true
            width: 800
            height: 600
        }
    }

    Component {
        id: historyComponent
        Client.AgentHistoryWindow {
            darkMode: true
        }
    }

    Component {
        id: settingsPanelComponent
        Client.AgentSettingsPanel {
            width: 680
        }
    }

    TestCase {
        name: "AgentNativeUI"
        when: windowShown

        function test_floatingBarGeometryAndDrawers() {
            const agent = createTemporaryObject(mockAgentComponent, stage)
            const win = createTemporaryObject(floatingComponent, stage, { agent: agent })
            verify(win !== null)
            verify((win.flags & Qt.WindowStaysOnTopHint) === 0, "AgentFloatingWindow must not force global topmost")
            win.show()
            wait(50)

            // Verify all 5 right-hand tool icons (Goal + Ink + API + Activity + Settings) have real non-zero layout dimensions!
            const goalBtn = findChild(win, "agentToolGoal")
            const inkBtn = findChild(win, "agentToolInk")
            const apiBtn = findChild(win, "agentToolApi")
            const actBtn = findChild(win, "agentToolActivity")
            const cfgBtn = findChild(win, "agentToolSettings")
            verify(goalBtn && goalBtn.width >= 28 && goalBtn.height >= 28, "goalBtn collapsed")
            verify(inkBtn && inkBtn.width >= 28 && inkBtn.height >= 28, "inkBtn collapsed: " + (inkBtn ? inkBtn.width : -1))
            verify(apiBtn && apiBtn.width >= 28 && apiBtn.height >= 28, "apiBtn collapsed")
            verify(actBtn && actBtn.width >= 28 && actBtn.height >= 28, "actBtn collapsed")
            verify(cfgBtn && cfgBtn.width >= 28 && cfgBtn.height >= 28, "cfgBtn collapsed")

            // Goal bar is completely hidden when there is no goal!
            const goalBar = findChild(win, "agentGoalBar")
            verify(goalBar !== null && !goalBar.visible, "Goal bar must stay hidden when no goal exists")
            const baseH = win.height
            compare(baseH, 54)

            // Click target button -> opens slim Goal Bar above capsule in input mode
            win.handleGoalButtonClicked()
            wait(30)
            verify(goalBar.visible)
            verify(win.editingGoal)
            verify(win.height > baseH)
            verify(agent.goalBarShown)

            const goalInput = findChild(win, "agentGoalInput")
            const goalStatus = findChild(win, "agentGoalStatusLabel")
            const goalDelBtn = findChild(win, "agentGoalDeleteBtn")
            const goalToggleBtn = findChild(win, "agentGoalToggleBtn")
            verify(goalInput !== null && goalInput.visible)

            // Type goal and commit -> displays "进行的目标"
            goalInput.text = "帮我打完这把云顶之弈排位"
            win.commitGoalEdit(true)
            wait(20)
            verify(!win.editingGoal)
            verify(goalBar.visible)
            compare(agent.goalText, "帮我打完这把云顶之弈排位")
            compare(goalStatus.text, "进行的目标")

            // Pause goal -> displays "暂停的目标"
            mouseClick(goalToggleBtn)
            wait(20)
            compare(agent.goalState, "paused")
            compare(goalStatus.text, "暂停的目标")

            // Delete goal -> disappears completely ("删了就没有了")
            mouseClick(goalDelBtn)
            wait(20)
            verify(!goalBar.visible)
            compare(agent.goalText, "")
            compare(win.height, baseH)
            win.toggleDrawer("api")
            verify(win.activeDrawer === "api")
            verify(win.height > baseH)

            win.toggleDrawer("activity")
            verify(win.activeDrawer === "activity")
            verify(win.height > baseH)

            win.toggleDrawer("ink")
            verify(win.activeDrawer === "ink")
            verify(win.height > baseH)

            win.toggleDrawer("ink")
            compare(win.activeDrawer, "")

            // Submit text from input bar
            const draft = findChild(win, "agentDraftInput")
            verify(draft !== null)
            draft.text = "打开记事本"
            win.submitText()
            compare(draft.text, "")
            compare(agent.sentTexts.length, 1)
            compare(agent.sentTexts[0], "打开记事本")

            // Reply card visibility & "你说：" vs "✦ AI：" role differentiation
            const replyArea = findChild(win, "agentReplyTextArea")
            agent.replyRole = "ai"
            agent.replyText = "已完成测试回复"
            verify(win.showReplyCard)
            verify(replyArea !== null)
            compare(replyArea.text, "✦ AI：已完成测试回复")
            compare(replyArea.color, Qt.color("#67E8F9"))

            agent.replyRole = "user"
            agent.replyText = "打开记事本"
            compare(replyArea.text, "你说：打开记事本")
            compare(replyArea.color, Qt.color("#FFFFFF"))
            win.close()
        }

        function test_overlayAndHistoryAndSettingsPanel() {
            const agent = createTemporaryObject(mockAgentComponent, stage)
            const theme = createTemporaryObject(mockThemeComponent, stage)
            const backend = Qt.createQmlObject('import QtQuick; QtObject { property var agent: null }', stage)
            backend.agent = agent

            // Overlay renders ink, cursor, ripples, caption cleanly
            const ov = createTemporaryObject(overlayComponent, stage, { agent: agent })
            verify(ov !== null)
            verify((ov.flags & Qt.WindowStaysOnTopHint) === 0, "AgentOverlayWindow must not force global topmost")
            verify(ov.hasVisuals)
            agent.captionRole = "ai"
            agent.captionText = "正在点击按钮"
            ov.show()
            wait(40)
            const capLbl = findChild(ov, "agentCaptionLabel")
            const capPill = findChild(ov, "agentCaptionPill")
            verify(capLbl !== null && capPill !== null)
            compare(capLbl.text, "✦ AI：正在点击按钮")
            compare(capLbl.color, Qt.color("#67E8F9"))
            compare(capPill.anchors.bottomMargin, 92)

            agent.captionRole = "user"
            agent.captionText = "开始排队"
            agent.goalBarShown = true
            compare(capLbl.text, "你说：开始排队")
            compare(capLbl.color, Qt.color("#FFFFFF"))
            tryCompare(capPill.anchors, "bottomMargin", 138, 400)
            ov.close()

            // History window renders tasks and has both WS_SYSMENU titlebar close + in-window close button
            const hist = createTemporaryObject(historyComponent, stage, { agent: agent })
            verify(hist !== null)
            verify((hist.flags & Qt.WindowStaysOnTopHint) === 0, "AgentHistoryWindow must not force global topmost")
            verify((hist.flags & Qt.WindowSystemMenuHint) !== 0)
            verify((hist.flags & Qt.WindowCloseButtonHint) !== 0)
            hist.show()
            wait(40)
            const closeBtn = findChild(hist, "agentHistoryCloseBtn")
            verify(closeBtn !== null && closeBtn.visible && closeBtn.width >= 50)
            mouseClick(closeBtn)
            wait(20)
            verify(!hist.visible)

            // Settings panel loads & uses real SettingsPage dark palette (never white cards in dark mode!)
            const panel = createTemporaryObject(settingsPanelComponent, stage, { theme: theme, backend: backend })
            verify(panel !== null)
            waitForRendering(panel)
            const card = findChild(panel, "agentSettingsCard")
            verify(card !== null)
            compare(card.color, Qt.color("#19191c"))
            panel.selectDialect("openai_realtime")
            compare(panel.editDialect, "openai_realtime")
            panel.submitSave()
            verify(agent.lastSaved !== null)
            compare(agent.lastSaved.dialect, "openai_realtime")
            compare(agent.lastSaved.quick, false)
        }
    }
}
