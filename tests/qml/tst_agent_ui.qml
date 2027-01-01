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
            property var channels: [
                { id: "ch_default", name: "默认渠道", dialect: "deepseek", baseUrl: "https://api.example.invalid/v1", enabled: true, hasApiKey: true, models: ["gpt-6", "qwen-vl-fast"] },
                { id: "ch_or", name: "OpenRouter", dialect: "deepseek", baseUrl: "https://openrouter.ai/api/v1", enabled: true, hasApiKey: true, models: ["claude-sonnet-4"] },
                { id: "ch_live", name: "Gemini Live", dialect: "gemini_live", baseUrl: "wss://live.example/ws", enabled: true, hasApiKey: true, models: ["gemini-2.0-flash-live-001"] }
            ]
            property string fastProviderId: "ch_default"
            property string fastModel: "qwen-vl-fast"
            property bool fastIsRealtime: dialect === "openai_realtime" || dialect === "gemini_live"
            property string slowMode: "follow_fast"
            property string slowProviderId: ""
            property string slowModel: ""
            property string slowReasoningEffort: "low"
            property var fastModelPool: [
                { key: "ch_default/gpt-6", providerId: "ch_default", providerName: "默认渠道", dialect: "deepseek", badge: "VLM", model: "gpt-6", label: "默认渠道 / gpt-6", isRealtime: false },
                { key: "ch_default/qwen-vl-fast", providerId: "ch_default", providerName: "默认渠道", dialect: "deepseek", badge: "VLM", model: "qwen-vl-fast", label: "默认渠道 / qwen-vl-fast", isRealtime: false },
                { key: "ch_or/claude-sonnet-4", providerId: "ch_or", providerName: "OpenRouter", dialect: "deepseek", badge: "VLM", model: "claude-sonnet-4", label: "OpenRouter / claude-sonnet-4", isRealtime: false },
                { key: "ch_live/gemini-2.0-flash-live-001", providerId: "ch_live", providerName: "Gemini Live", dialect: "gemini_live", badge: "Live", model: "gemini-2.0-flash-live-001", label: "Gemini Live / gemini-2.0-flash-live-001", isRealtime: true }
            ]
            property var slowModelPool: [
                { key: "follow_fast", mode: "follow_fast", providerId: "", model: "", label: "跟随快脑（同模型共享缓存）" },
                { key: "ch_default/gpt-6", mode: "custom", providerId: "ch_default", model: "gpt-6", label: "默认渠道 / gpt-6" },
                { key: "ch_or/claude-sonnet-4", mode: "custom", providerId: "ch_or", model: "claude-sonnet-4", label: "OpenRouter / claude-sonnet-4" }
            ]
            property bool playbookEnabled: true
            property int playbookCount: 3
            property bool hasPlaybookToast: playbookToastId.length > 0 && playbookToastRule.length > 0
            property string playbookToastId: ""
            property string playbookToastLabel: ""
            property string playbookToastRule: ""
            property int undoPlaybookCalls: 0
            property int clearPlaybookCalls: 0
            property bool fetchingModels: false
            property bool modelsFetchOk: false
            property string modelsFetchStatus: ""
            property var fetchedModels: []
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
            function saveProviderChannel(id, name, d, baseUrl, models, key, clearKey, enabled) {
                const assigned = (id && String(id).length > 0) ? String(id) : "ch_new"
                const next = []
                let found = false
                for (let i = 0; i < channels.length; ++i) {
                    if (channels[i].id === assigned) {
                        next.push({ id: assigned, name: name || channels[i].name, dialect: d, baseUrl: baseUrl, enabled: enabled, hasApiKey: clearKey ? false : (Boolean(key) || channels[i].hasApiKey), models: models })
                        found = true
                    } else {
                        next.push(channels[i])
                    }
                }
                if (!found) {
                    next.push({ id: assigned, name: name || assigned, dialect: d, baseUrl: baseUrl, enabled: enabled, hasApiKey: Boolean(key), models: models })
                }
                channels = next
                if (fastProviderId === assigned) {
                    dialect = d
                    url = baseUrl
                    if (models && models.length > 0 && models.indexOf(fastModel) < 0) {
                        fastModel = models[0]
                        model = models[0]
                    }
                }
                settingsChanged()
                return assigned
            }
            function selectFastBrain(pid, m) {
                fastProviderId = pid
                fastModel = m
                for (let i = 0; i < channels.length; ++i) {
                    if (channels[i].id === pid) {
                        dialect = channels[i].dialect
                        url = channels[i].baseUrl
                        model = m
                        break
                    }
                }
            }
            function selectSlowBrain(mode, pid, m, eff) {
                slowMode = mode
                slowProviderId = pid
                slowModel = m
                slowReasoningEffort = eff
            }
            function setSlowReasoningEffort(eff) { slowReasoningEffort = eff }
            function setPlaybookEnabled(v) { playbookEnabled = Boolean(v) }
            function clearPlaybook() { clearPlaybookCalls += 1; playbookCount = 0; playbookToastId = ""; playbookToastRule = "" }
            function undoPlaybookToast() { undoPlaybookCalls += 1; playbookToastId = ""; playbookToastRule = "" }
            function dismissPlaybookToast() { playbookToastId = ""; playbookToastRule = "" }
            function fetchProviderModels(_cid, _url, _k) {
                modelsFetchOk = true
                modelsFetchStatus = "已拉取 2 个模型"
                fetchedModels = ["deepseek-vl2", "qwen2.5-vl-72b"]
            }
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

            // Playbook undo toast appears cleanly when auto-learned & 1-click undo clears it
            const pbToast = findChild(win, "agentPlaybookToast")
            verify(pbToast !== null && !pbToast.visible)
            agent.playbookToastId = "pb_99"
            agent.playbookToastLabel = "wegame.exe"
            agent.playbookToastRule = "桌面图标需双击打开"
            wait(20)
            verify(pbToast.visible)
            const undoBtn = findChild(win, "agentPlaybookUndoBtn")
            verify(undoBtn !== null)
            mouseClick(undoBtn)
            wait(20)
            compare(agent.undoPlaybookCalls, 1)
            verify(!pbToast.visible)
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
            compare(capPill.defaultBottomMargin, 92)
            const yWithoutGoal = capPill.targetY

            agent.captionRole = "user"
            agent.captionText = "开始排队"
            agent.goalBarShown = true
            compare(capLbl.text, "你说：开始排队")
            compare(capLbl.color, Qt.color("#FFFFFF"))
            compare(capPill.defaultBottomMargin, 138)
            verify(capPill.targetY < yWithoutGoal)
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

            // Verify DSH-style Fast/Slow Dual-Brain selector & Realtime auto-collapse!
            const slowSection = findChild(panel, "agentSlowBrainSection")
            const rtHint = findChild(panel, "agentRealtimeSingleBrainHint")
            verify(slowSection !== null && slowSection.visible, "Slow brain section must be visible in HTTP VLM mode")
            verify(rtHint !== null && !rtHint.visible)

            const slowCustomPill = findChild(panel, "slowPoolItem-ch_or/claude-sonnet-4")
            verify(slowCustomPill !== null)
            mouseClick(slowCustomPill)
            compare(agent.slowMode, "custom")
            compare(agent.slowProviderId, "ch_or")
            compare(agent.slowModel, "claude-sonnet-4")

            // Switching Fast Brain to Gemini Live channel automatically collapses Slow Brain section!
            const liveFastPill = findChild(panel, "fastPoolItem-ch_live/gemini-2.0-flash-live-001")
            verify(liveFastPill !== null)
            mouseClick(liveFastPill)
            wait(20)
            verify(agent.fastIsRealtime)
            verify(!slowSection.visible, "Slow brain section must auto-collapse when Fast Brain is Realtime/Live")
            verify(rtHint.visible, "Realtime single-brain hint must show when Fast Brain is Realtime/Live")

            // Switch back to HTTP VLM fast model and verify Playbook controls
            const vlmFastPill = findChild(panel, "fastPoolItem-ch_default/qwen-vl-fast")
            mouseClick(vlmFastPill)
            wait(20)
            verify(slowSection.visible)
            const pbClearBtn = findChild(panel, "agentPlaybookClearBtn")
            verify(pbClearBtn !== null)
            mouseClick(pbClearBtn)
            compare(agent.clearPlaybookCalls, 1)

            // Regression 1A: multi-model channel ("gpt-6", "qwen-vl-fast") with 2nd model selected as Fast Brain
            // must NOT reset fastModel back to models[0] ("gpt-6") when saving settings!
            compare(agent.fastProviderId, "ch_default")
            compare(agent.fastModel, "qwen-vl-fast")
            panel.loadChannelIntoEditor(agent.channels[0])
            panel.submitSave()
            compare(agent.lastSaved.model, "qwen-vl-fast")

            // Regression 1B: editing a non-primary Gemini Live channel tab must NOT lose its dialect on settingsChanged
            // and must NOT overwrite the active HTTP VLM Fast Brain channel on submitSave!
            panel.loadChannelIntoEditor(agent.channels[2])
            compare(panel.editChannelId, "ch_live")
            compare(panel.editDialect, "gemini_live")
            agent.settingsChanged()
            compare(panel.editDialect, "gemini_live")
            panel.submitSave()
            compare(agent.fastProviderId, "ch_default")
            compare(agent.lastSaved.dialect, "deepseek")
            compare(agent.lastSaved.model, "qwen-vl-fast")

            // Switching the active Fast Brain channel itself (`ch_default`) to openai_realtime updates it cleanly
            panel.loadChannelIntoEditor(agent.channels[0])
            panel.selectDialect("openai_realtime")
            compare(panel.editDialect, "openai_realtime")
            panel.submitSave()
            verify(agent.lastSaved !== null)
            compare(agent.lastSaved.dialect, "openai_realtime")
            compare(agent.lastSaved.quick, false)
        }

        function test_unifiedLocalAndRemoteTargetSwitch() {
            const agent = createTemporaryObject(mockAgentComponent, stage)
            const win = createTemporaryObject(floatingComponent, stage, {
                agent: agent,
                localDesktopMode: false,
                targetLabel: "X86",
                targetBounds: Qt.rect(0, 0, 1920, 1080)
            })
            verify(win !== null)
            let lastExcluded = null
            let restoredCount = 0
            win.captureExclusionSyncRequested.connect(function(_w, excluded) { lastExcluded = excluded })
            win.restorePreviousForegroundRequested.connect(function() { restoredCount += 1 })

            win.show()
            wait(40)
            verify((win.flags & Qt.WindowStaysOnTopHint) === 0, "Remote mode must not force global topmost")
            const badge = findChild(win, "agentTargetBadge")
            verify(badge !== null)
            verify(badge.children[0].text.indexOf("X86") >= 0)

            // Switch seamlessly to local desktop mode
            win.localDesktopMode = true
            wait(40)
            verify((win.flags & Qt.WindowStaysOnTopHint) !== 0, "Local desktop mode must stay on top")
            compare(badge.children[0].text, "本机")
            compare(lastExcluded, true)

            const draft = findChild(win, "agentDraftInput")
            draft.text = "打开计算器"
            win.submitText()
            wait(30)
            compare(restoredCount, 1)
            win.close()

            // Local overlay stays on top and requests capture exclusion
            const ov = createTemporaryObject(overlayComponent, stage, {
                agent: agent,
                localDesktopMode: true
            })
            verify(ov !== null)
            let ovExcluded = null
            ov.captureExclusionSyncRequested.connect(function(_w, excluded) { ovExcluded = excluded })
            ov.show()
            wait(40)
            verify((ov.flags & Qt.WindowStaysOnTopHint) !== 0, "Local overlay must stay on top")
            compare(ovExcluded, true)
            ov.close()

            // Settings panel global bar switch defaults OFF and toggles cleanly
            const theme = createTemporaryObject(mockThemeComponent, stage)
            const backend = Qt.createQmlObject(
                'import QtQuick; QtObject { property var agent: null; property bool agentSupported: true; property bool agentBarEnabled: false; property string agentHotkeyLabel: "Ctrl+Alt+Space"; function setAgentBarEnabled(v) { agentBarEnabled = v } }',
                stage
            )
            backend.agent = agent
            const panel = createTemporaryObject(settingsPanelComponent, stage, { theme: theme, backend: backend })
            verify(panel !== null)
            waitForRendering(panel)
            const sw = findChild(panel, "agentBarEnabledSwitch")
            verify(sw !== null)
            compare(sw.checked, false)
            mouseClick(sw)
            compare(backend.agentBarEnabled, true)
        }

        function test_persistentAnchorAndAutoUpDownLayout() {
            const agent = createTemporaryObject(mockAgentComponent, stage)
            agent.goalText = "持续刷图"
            agent.goalState = "running"
            agent.replyText = "正在执行中"
            agent.captionText = "点击确认按钮"

            const win = createTemporaryObject(floatingComponent, stage, {
                agent: agent,
                localDesktopMode: true,
                targetBounds: Qt.rect(0, 0, 1920, 1080),
                hasSavedPos: true,
                savedPillX: 300,
                savedPillY: 820
            })
            verify(win !== null)
            win.show()
            wait(40)

            const pill = findChild(win, "agentPillBar")
            const goal = findChild(win, "agentGoalBar")
            const reply = findChild(win, "agentReplyCard")
            verify(pill !== null && goal !== null && reply !== null)

            // 1. Bottom half: expands UPWARD, input pill stays anchored at (300, 820)
            compare(win.pillX, 300)
            compare(win.pillY, 820)
            compare(win.expandUpward, true)
            compare(win.y + pill.y, 820)
            verify(goal.y + goal.height < pill.y, "Goal bar must sit above pillBar in lower half")
            verify(reply.y + reply.height < goal.y, "Reply card must sit above goalBar in lower half")

            // Switching Local <-> Remote keeps exact saved position (Scheme A: zero jump)
            win.localDesktopMode = false
            wait(30)
            compare(win.pillX, 300)
            compare(win.pillY, 820)
            win.localDesktopMode = true
            wait(30)
            compare(win.pillX, 300)
            compare(win.pillY, 820)

            // Overlay caption auto-places ABOVE floating bar stack when expanding upward
            const ov = createTemporaryObject(overlayComponent, stage, {
                agent: agent,
                localDesktopMode: true,
                x: 0,
                y: 0,
                width: 1920,
                height: 1080,
                floatingBarVisible: true,
                floatingBarRect: win.floatingScreenRect,
                floatingPillRect: win.pillScreenRect,
                floatingExpandUpward: win.expandUpward
            })
            verify(ov !== null)
            const cap = findChild(ov, "agentCaptionPill")
            verify(cap !== null)
            verify(cap.targetY + cap.height <= win.floatingScreenRect.y, "Caption must auto-place above upward floating stack")

            // 2. Dragged into top half: flips DOWNWARD, input pill stays anchored at (300, 80)
            win.applyClampedPillPos(300, 80)
            wait(30)
            compare(win.pillX, 300)
            compare(win.pillY, 80)
            compare(win.expandUpward, false)
            compare(win.y + pill.y, 80)
            compare(pill.y, 0)
            verify(goal.y > pill.y + pill.height, "Goal bar must flip below pillBar in upper half")
            verify(reply.y > goal.y + goal.height, "Reply card must flip below goalBar in upper half")

            ov.floatingBarRect = win.floatingScreenRect
            ov.floatingPillRect = win.pillScreenRect
            ov.floatingExpandUpward = win.expandUpward
            wait(20)
            verify(cap.targetY >= win.floatingScreenRect.y + win.floatingScreenRect.height,
                   "Caption must auto-place below downward floating stack")

            ov.close()
            win.close()
        }

        function test_secondaryChannelDialectAndFloatingFastPoolSync() {
            const agent = createTemporaryObject(mockAgentComponent, stage)
            const theme = createTemporaryObject(mockThemeComponent, stage)
            const backend = Qt.createQmlObject('import QtQuick; QtObject { property var agent: null }', stage)
            backend.agent = agent

            // 1. Secondary channel editDialect must not be overwritten by top-level fast brain dialect on settingsChanged
            const panel = createTemporaryObject(settingsPanelComponent, stage, { theme: theme, backend: backend })
            verify(panel !== null)
            waitForRendering(panel)
            compare(agent.dialect, "deepseek")
            panel.loadChannelIntoEditor(agent.channels[2])
            compare(panel.editChannelId, "ch_live")
            compare(panel.editDialect, "gemini_live")
            agent.settingsChanged()
            compare(panel.editDialect, "gemini_live")

            // 2. Clicking a fast-brain pool item in AgentFloatingWindow API quick drawer must sync quick form fields
            const win = createTemporaryObject(floatingComponent, stage, {
                agent: agent,
                targetBounds: Qt.rect(0, 0, 1920, 1080)
            })
            verify(win !== null)
            win.show()
            wait(40)

            win.toggleDrawer("api")
            wait(30)
            compare(win.activeDrawer, "api")

            const quickUrl = findChild(win, "agentQuickUrlField")
            const quickModel = findChild(win, "agentQuickModelField")
            verify(quickUrl !== null && quickModel !== null)
            compare(win.quickDialect, "deepseek")
            compare(quickUrl.text, "https://api.example.invalid/v1")
            compare(quickModel.text, "gpt-6")

            const orBtn = findChild(win.contentItem, "floatingFastPoolItem-ch_or/claude-sonnet-4")
            const liveBtn = findChild(win.contentItem, "floatingFastPoolItem-ch_live/gemini-2.0-flash-live-001")
            verify(orBtn !== null && liveBtn !== null)

            mouseClick(orBtn)
            wait(20)
            compare(agent.fastProviderId, "ch_or")
            compare(win.quickDialect, "deepseek")
            compare(quickUrl.text, "https://openrouter.ai/api/v1")
            compare(quickModel.text, "claude-sonnet-4")

            mouseClick(liveBtn)
            wait(20)
            compare(agent.fastProviderId, "ch_live")
            compare(win.quickDialect, "gemini_live")
            compare(quickUrl.text, "wss://live.example/ws")
            compare(quickModel.text, "gemini-2.0-flash-live-001")

            win.close()
        }
    }
}
