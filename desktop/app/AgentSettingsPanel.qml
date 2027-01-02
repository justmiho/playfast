import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: panel
    property var theme: null
    required property var backend
    property bool darkMode: (theme && theme.darkMode !== undefined)
        ? Boolean(theme.darkMode)
        : ((theme && theme.dark !== undefined) ? Boolean(theme.dark) : true)
    property Item backdropSource: null
    property bool hostedInSettingsHeader: false

    readonly property var agent: backend
        ? (backend.localAgent !== undefined && backend.localAgent !== null ? backend.localAgent : backend.agent)
        : null
    readonly property var pkgs: backend && backend.packages ? backend.packages : null

    Theme {
        id: pfTheme
        dark: panel.darkMode
    }

    spacing: 0

    onVisibleChanged: {
        if (visible && agent && typeof agent.refreshLocalPlaybookCountFromDisk === "function")
            agent.refreshLocalPlaybookCountFromDisk()
    }

    readonly property var dialects: ({
        "deepseek": { url: "", model: "" },
        "openai_responses": { url: "", model: "" },
        "anthropic_messages": { url: "", model: "" },
        "openai_realtime": { url: "wss://api.openai.com/v1/realtime", model: "gpt-4o-realtime-preview" },
        "gemini_live": { url: "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent", model: "gemini-2.0-flash-live-001" }
    })

    readonly property var allEffortDefinitions: [
        { id: "disabled", label: qsTr("关闭") },
        { id: "default",  label: qsTr("默认") },
        { id: "minimal",  label: qsTr("极低") },
        { id: "low",      label: qsTr("低") },
        { id: "medium",   label: qsTr("中") },
        { id: "high",     label: qsTr("高") },
        { id: "max",      label: qsTr("最高") }
    ]

    property string editChannelId: ""
    property string editChannelName: ""
    property string editDialect: "deepseek"
    property string editThinkingFormat: "auto"
    property var editChannelModels: []
    property string editAsrMode: "local"
    property string editAsrProfile: "sensevoice-small"
    property bool clearApiKeyRequested: false
    property bool clearAsrKeyRequested: false
    property bool channelDraftDirty: false
    property bool asrDraftDirty: false
    property bool suppressDraftDirty: false
    property bool suppressFieldCommit: false
    property bool submittingSave: false
    property string localValidationNotice: ""

    readonly property bool isSaving: Boolean(agent && agent.saving) || submittingSave
    readonly property string activeSaveNoticeText: localValidationNotice.length > 0
        ? localValidationNotice
        : (agent && agent.saveNotice ? String(agent.saveNotice) : "")
    readonly property bool activeSaveNoticeIsError: localValidationNotice.length > 0
        || Boolean(agent && agent.saveNoticeOk === false)
    readonly property bool hasUnsavedChanges: channelDraftDirty
        || asrDraftDirty
        || clearApiKeyRequested
        || clearAsrKeyRequested
        || modelField.text.trim().length > 0
        || apiKeyField.text.length > 0
        || asrKeyField.text.length > 0

    function discardUnsavedChanges() {
        localValidationNotice = ""
        channelDraftDirty = false
        asrDraftDirty = false
        clearApiKeyRequested = false
        clearAsrKeyRequested = false
        syncFromBackend()
    }

    readonly property bool editChannelIsRealtime: editDialect === "openai_realtime" || editDialect === "gemini_live"
    readonly property bool activeFastIsRealtime: {
        if (panel.agent && panel.agent.fastIsRealtime !== undefined) {
            if (panel.agent.channels && panel.agent.channels.length > 0)
                return Boolean(panel.agent.fastIsRealtime)
        }
        return panel.editChannelIsRealtime
    }

    function cleanSourceLabel(preset) {
        const id = String(preset.id || "")
        if (id === "github") return "GitHub"
        if (id === "ghfast") return qsTr("ghfast 镜像")
        if (id === "ghproxy" || id === "gh-proxy") return qsTr("gh-proxy 镜像")
        if (id === "custom") return qsTr("自定义")
        return String(preset.label || id)
    }

    function filterEffortOptions(supportedList) {
        if (!supportedList || supportedList.length === undefined)
            return allEffortDefinitions
        const out = []
        for (let i = 0; i < allEffortDefinitions.length; ++i) {
            const item = allEffortDefinitions[i]
            for (let j = 0; j < supportedList.length; ++j) {
                if (String(supportedList[j]) === item.id) {
                    out.push(item)
                    break
                }
            }
        }
        return out.length > 0 ? out : allEffortDefinitions
    }

    function resolveHighlightedEffort(rawEffort, optionsList, isSlow, minEnabledEffort) {
        const eff = String(rawEffort || (isSlow ? "low" : "disabled"))
        if (!optionsList || !optionsList.length)
            return eff
        const ids = []
        for (let i = 0; i < optionsList.length; ++i)
            ids.push(String(optionsList[i].id))
        if (panel.agent && typeof panel.agent.snapEffort === "function")
            return String(panel.agent.snapEffort(eff, ids, String(minEnabledEffort || "low"), Boolean(isSlow)))
        for (let i = 0; i < ids.length; ++i) {
            if (ids[i] === eff)
                return eff
        }
        return ids[0]
    }

    function loadChannelIntoEditor(ch) {
        if (!ch)
            return
        suppressDraftDirty = true
        editChannelId = String(ch.id || "")
        editChannelName = String(ch.name || "")
        channelNameField.text = editChannelName
        editDialect = String(ch.dialect || "deepseek")
        editThinkingFormat = String(ch.thinkingFormat || "auto")
        urlField.text = String(ch.baseUrl || "")
        const mlist = []
        if (ch.models && ch.models.length !== undefined) {
            for (let i = 0; i < ch.models.length; ++i) {
                const m = String(ch.models[i] || "").trim()
                if (m.length > 0 && mlist.indexOf(m) < 0)
                    mlist.push(m)
            }
        }
        editChannelModels = mlist
        modelField.text = ""
        apiKeyField.text = ""
        clearApiKeyRequested = false
        suppressDraftDirty = false
        channelDraftDirty = false
    }

    function startNewChannelDraft() {
        suppressDraftDirty = true
        editChannelId = ""
        editChannelName = ""
        channelNameField.text = ""
        editDialect = "deepseek"
        editThinkingFormat = "auto"
        urlField.text = ""
        editChannelModels = []
        modelField.text = ""
        apiKeyField.text = ""
        clearApiKeyRequested = false
        suppressDraftDirty = false
        channelDraftDirty = false
    }

    function currentChannelHasSavedKey() {
        if (!agent)
            return false
        if (agent.channels && agent.channels.length > 0 && editChannelId.length > 0) {
            for (let i = 0; i < agent.channels.length; ++i) {
                if (String(agent.channels[i].id) === editChannelId)
                    return Boolean(agent.channels[i].hasApiKey)
            }
            return false
        }
        return Boolean(agent.hasApiKey)
    }

    function addModelToDraft(rawModel) {
        const cleaned = String(rawModel || "").trim()
        if (!cleaned.length)
            return
        const next = editChannelModels.slice()
        if (next.indexOf(cleaned) < 0) {
            next.push(cleaned)
            editChannelModels = next
            channelDraftDirty = true
        }
    }

    function removeModelFromDraft(rawModel) {
        const cleaned = String(rawModel || "").trim()
        const next = editChannelModels.slice()
        const idx = next.indexOf(cleaned)
        if (idx >= 0) {
            next.splice(idx, 1)
            editChannelModels = next
            channelDraftDirty = true
        }
    }

    function toggleModelInDraft(rawModel) {
        const cleaned = String(rawModel || "").trim()
        if (!cleaned.length)
            return
        const next = editChannelModels.slice()
        const idx = next.indexOf(cleaned)
        if (idx >= 0)
            next.splice(idx, 1)
        else
            next.push(cleaned)
        editChannelModels = next
        channelDraftDirty = true
    }

    function saveCurrentChannelDraft() {
        if (!agent)
            return ""
        const typedModel = modelField.text.trim()
        const merged = editChannelModels.slice()
        if (typedModel.length > 0 && merged.indexOf(typedModel) < 0)
            merged.push(typedModel)
        if (typeof agent.saveProviderChannel === "function") {
            const assigned = agent.saveProviderChannel(
                editChannelId,
                channelNameField.text.trim(),
                editDialect,
                urlField.text,
                merged,
                apiKeyField.text,
                clearApiKeyRequested,
                true,
                false,
                editThinkingFormat
            )
            if (String(assigned || "").length > 0) {
                suppressDraftDirty = true
                editChannelId = String(assigned)
                editChannelModels = merged
                modelField.text = ""
                apiKeyField.text = ""
                clearApiKeyRequested = false
                suppressDraftDirty = false
                channelDraftDirty = false
            }
            return editChannelId
        }
        return ""
    }

    function syncFromBackend() {
        if (!agent)
            return
        localValidationNotice = ""
        if (agent.channels && agent.channels.length > 0) {
            let picked = agent.channels[0]
            const targetId = editChannelId.length > 0 ? editChannelId : String(agent.fastProviderId || "")
            for (let i = 0; i < agent.channels.length; ++i) {
                if (String(agent.channels[i].id) === targetId) {
                    picked = agent.channels[i]
                    break
                }
            }
            loadChannelIntoEditor(picked)
        } else {
            suppressDraftDirty = true
            editChannelId = "ch_default"
            editChannelName = ""
            channelNameField.text = ""
            editDialect = agent.dialect || "deepseek"
            editThinkingFormat = "auto"
            urlField.text = agent.url || ""
            modelField.text = agent.model || ""
            editChannelModels = (agent.model && String(agent.model).trim().length > 0) ? [String(agent.model).trim()] : []
            apiKeyField.text = ""
            clearApiKeyRequested = false
            suppressDraftDirty = false
            channelDraftDirty = false
        }
        editAsrMode = agent.asrMode || "local"
        editAsrProfile = agent.asrProfile || "sensevoice-small"
        asrEndpointField.text = agent.asrEndpoint || ""
        asrModelField.text = agent.asrModel || ""
        asrKeyField.text = ""
        clearAsrKeyRequested = false
        asrDraftDirty = false
        maxEdgeField.text = String(agent.captureMaxEdge || 1280)
        jpegQualityField.text = String(agent.captureJpegQuality || 58)
    }

    function selectDialect(nextDialect) {
        const knownUrls = ["", "http://127.0.0.1:8000/v1", dialects.openai_realtime.url, dialects.gemini_live.url]
        const knownModels = ["", "your-vision-model", dialects.openai_realtime.model, dialects.gemini_live.model]
        editDialect = nextDialect
        if (!suppressDraftDirty)
            channelDraftDirty = true
        const def = dialects[nextDialect] || dialects.deepseek
        if (knownUrls.indexOf(urlField.text.trim()) >= 0)
            urlField.text = def.url
        if (knownModels.indexOf(modelField.text.trim()) >= 0) {
            modelField.text = def.model
            if (def.model.length > 0 && editChannelModels.length === 0)
                editChannelModels = [def.model]
        }
    }

    function submitSave() {
        if (!agent)
            return
        const ctxText = customContextKField.text.trim()
        const stepsText = customStepsField.text.trim()
        const ctxK = /^\d+$/.test(ctxText) ? parseInt(ctxText, 10) : -1
        const stepsN = /^\d+$/.test(stepsText) ? parseInt(stepsText, 10) : -1
        if (ctxK < 16 || ctxK > 1024 || stepsN < 10 || stepsN > 1000) {
            localValidationNotice = qsTr("请输入有效整数：上下文窗口 16–1024K，单次步数上限 10–1000。")
            return
        }
        const edgeText = maxEdgeField.text.trim()
        const qualText = jpegQualityField.text.trim()
        const edge = /^\d+$/.test(edgeText) ? parseInt(edgeText, 10) : -1
        const qual = /^\d+$/.test(qualText) ? parseInt(qualText, 10) : -1
        if (edge < 640 || edge > 3840 || qual < 30 || qual > 95) {
            localValidationNotice = ""
            agent.saveConfig(
                String((panel.agent && panel.agent.dialect) || editDialect),
                String((panel.agent && panel.agent.url) || urlField.text),
                String((panel.agent && (panel.agent.fastModel || panel.agent.model)) || ""),
                "",
                false,
                editAsrMode,
                editAsrProfile,
                asrEndpointField.text,
                asrModelField.text,
                "",
                false,
                edge,
                qual,
                false
            )
            return
        }

        localValidationNotice = ""
        const typedModel = modelField.text.trim()
        const mergedModels = editChannelModels.slice()
        if (typedModel.length > 0 && mergedModels.indexOf(typedModel) < 0)
            mergedModels.push(typedModel)

        let hasExistingChannel = false
        if (panel.agent && panel.agent.channels && panel.editChannelId.length > 0) {
            for (let i = 0; i < panel.agent.channels.length; ++i) {
                if (String(panel.agent.channels[i].id) === panel.editChannelId) {
                    hasExistingChannel = true
                    break
                }
            }
        }
        const hasChannelDraft = (hasExistingChannel || panel.channelDraftDirty
            || urlField.text.trim().length > 0 || mergedModels.length > 0
            || apiKeyField.text.trim().length > 0 || clearApiKeyRequested || editDialect !== "deepseek"
            || editThinkingFormat !== "auto")

        submittingSave = true
        suppressFieldCommit = true
        try {
            if (customContextKField.inputActiveFocus)
                customContextKField.inputItem.focus = false
            if (customStepsField.inputActiveFocus)
                customStepsField.inputItem.focus = false
            if (typeof agent.saveProviderChannel === "function" && hasChannelDraft) {
                const assigned = agent.saveProviderChannel(
                    editChannelId,
                    channelNameField.text.trim(),
                    editDialect,
                    urlField.text,
                    mergedModels,
                    apiKeyField.text,
                    clearApiKeyRequested,
                    true,
                    true,
                    editThinkingFormat
                )
                if (String(assigned || "").length === 0)
                    return
                suppressDraftDirty = true
                editChannelId = String(assigned)
                editChannelModels = mergedModels
                modelField.text = ""
                suppressDraftDirty = false
            }
            if (typeof agent.stageTaskLimits === "function") {
                agent.stageTaskLimits(ctxK * 1024, stepsN)
            } else {
                if (typeof agent.setContextMaxTokens === "function" && agent.contextMaxTokens !== ctxK * 1024)
                    agent.setContextMaxTokens(ctxK * 1024)
                if (typeof agent.setMaxStepsPerTask === "function" && agent.maxStepsPerTask !== stepsN)
                    agent.setMaxStepsPerTask(stepsN)
            }
            const activeFastId = String((panel.agent && panel.agent.fastProviderId) || editChannelId)
            const editingFastChannel = (editChannelId === activeFastId)
            const curFastModel = String((panel.agent && (panel.agent.fastModel || panel.agent.model)) || "")
            let effFastModel = curFastModel
            if (editingFastChannel) {
                if (curFastModel.length > 0 && mergedModels.indexOf(curFastModel) >= 0)
                    effFastModel = curFastModel
                else if (typedModel.length > 0)
                    effFastModel = typedModel
                else
                    effFastModel = mergedModels.length > 0 ? mergedModels[0] : ""
            }
            agent.saveConfig(
                editingFastChannel ? editDialect : String((panel.agent && panel.agent.dialect) || editDialect),
                editingFastChannel ? urlField.text : String((panel.agent && panel.agent.url) || urlField.text),
                effFastModel,
                typeof agent.saveProviderChannel === "function" ? "" : apiKeyField.text,
                typeof agent.saveProviderChannel === "function" ? false : clearApiKeyRequested,
                editAsrMode,
                editAsrProfile,
                asrEndpointField.text,
                asrModelField.text,
                asrKeyField.text,
                clearAsrKeyRequested,
                edge,
                qual,
                false
            )
            if (!panel.agent || panel.agent.saveNoticeOk !== false) {
                suppressDraftDirty = true
                apiKeyField.text = ""
                asrKeyField.text = ""
                clearApiKeyRequested = false
                clearAsrKeyRequested = false
                suppressDraftDirty = false
                channelDraftDirty = false
                asrDraftDirty = false
            }
        } finally {
            suppressFieldCommit = false
            submittingSave = false
        }
    }

    onAgentChanged: {
        localValidationNotice = ""
        if (panel.agent && typeof panel.agent.clearSaveNotice === "function")
            panel.agent.clearSaveNotice()
        syncFromBackend()
    }

    Component.onCompleted: {
        if (panel.agent && typeof panel.agent.clearSaveNotice === "function")
            panel.agent.clearSaveNotice()
        syncFromBackend()
    }

    Connections {
        target: panel.agent ? panel.agent : null
        enabled: Boolean(panel.agent)
        ignoreUnknownSignals: true
        function onSettingsChanged() {
            if (!panel.agent || panel.agent.saving || panel.submittingSave)
                return
            if (!panel.asrDraftDirty) {
                panel.editAsrMode = panel.agent.asrMode || "local"
                panel.editAsrProfile = panel.agent.asrProfile || "sensevoice-small"
                if (!asrEndpointField.inputActiveFocus && !asrModelField.inputActiveFocus) {
                    asrEndpointField.text = panel.agent.asrEndpoint || ""
                    asrModelField.text = panel.agent.asrModel || ""
                }
            }
            if (!maxEdgeField.inputActiveFocus && !jpegQualityField.inputActiveFocus) {
                maxEdgeField.text = String(panel.agent.captureMaxEdge || 1280)
                jpegQualityField.text = String(panel.agent.captureJpegQuality || 58)
            }
            if (!channelNameField.inputActiveFocus && !urlField.inputActiveFocus
                    && !modelField.inputActiveFocus && !apiKeyField.inputActiveFocus) {
                if (panel.editChannelId.length > 0 && panel.agent.channels && panel.agent.channels.length > 0) {
                    let matched = null
                    for (let i = 0; i < panel.agent.channels.length; ++i) {
                        if (String(panel.agent.channels[i].id) === panel.editChannelId) {
                            matched = panel.agent.channels[i]
                            break
                        }
                    }
                    if (matched) {
                        if (!panel.channelDraftDirty)
                            panel.loadChannelIntoEditor(matched)
                    } else {
                        panel.syncFromBackend()
                    }
                } else if ((!panel.agent.channels || panel.agent.channels.length === 0) && !panel.channelDraftDirty) {
                    panel.editDialect = panel.agent.dialect || "deepseek"
                }
            }
        }
    }

    // Helper: Section Header (.sc-t)
    component GroupHeader: Text {
        Layout.fillWidth: true
        Layout.leftMargin: 6
        Layout.topMargin: 20
        Layout.bottomMargin: 8
        color: pfTheme.faint
        font.family: pfTheme.uiFont
        font.pixelSize: 12
        font.weight: Font.DemiBold
        font.letterSpacing: 0.7
    }

    // Helper: Glass Card (.glass.sc)
    component GlassCard: Item {
        default property alias cardBody: innerCardCol.data
        Layout.fillWidth: true
        Layout.bottomMargin: 14
        implicitHeight: innerCardCol.implicitHeight + 12

        PfGlass {
            anchors.fill: parent
            darkMode: panel.darkMode
            mode: "backdrop"
            backdropSource: panel.backdropSource
            glassRadius: pfTheme.rSc
        }

        ColumnLayout {
            id: innerCardCol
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

    // ═════════════════════════════════════════════════════════════
    // 1. 本机 AI 组件 (SET.ai1 card 1)
    // ═════════════════════════════════════════════════════════════
    GroupHeader {
        visible: Boolean(panel.pkgs && panel.pkgs.supported)
        Layout.topMargin: 0
        text: qsTr("本机 AI 组件")
    }

    GlassCard {
        id: packagesCard
        objectName: "agentPackagesCard"
        visible: Boolean(panel.pkgs && panel.pkgs.supported)

        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 4
            spacing: 8

            Text {
                text: qsTr("下载源")
                color: pfTheme.muted
                font.family: pfTheme.uiFont
                font.pixelSize: 12
            }

            PfOptionGroup {
                objectName: "pkgSourceSelector"
                Layout.fillWidth: true
                darkMode: panel.darkMode
                dropdown: true
                currentValue: panel.pkgs ? String(panel.pkgs.sourceId || "github") : "github"
                options: {
                    if (!panel.pkgs || !panel.pkgs.sourcePresets)
                        return []
                    const list = []
                    for (let i = 0; i < panel.pkgs.sourcePresets.length; ++i) {
                        const p = panel.pkgs.sourcePresets[i]
                        list.push({
                            value: String(p.id),
                            label: panel.cleanSourceLabel(p),
                            objectName: "pkgSource-" + String(p.id)
                        })
                    }
                    return list
                }
                onActivated: (val) => {
                    if (panel.pkgs)
                        panel.pkgs.setDownloadSource(String(val), customPkgUrlField.text.trim())
                }
            }

            RowLayout {
                visible: Boolean(panel.pkgs && String(panel.pkgs.sourceId) === "custom")
                Layout.fillWidth: true
                Layout.topMargin: 2
                spacing: 8

                PfTextField {
                    id: customPkgUrlField
                    objectName: "pkgCustomSourceInput"
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    iconGlyph: "globe"
                    iconSize: 16
                    placeholderText: "https://mirror.example.com"
                    text: panel.pkgs ? String(panel.pkgs.customSourceUrl || "") : ""
                    onAccepted: saveCustomPkgBtn.clicked()
                }

                PfButton {
                    id: saveCustomPkgBtn
                    objectName: "pkgSaveCustomSourceBtn"
                    darkMode: panel.darkMode
                    kind: "glass"
                    size: "sm"
                    implicitHeight: 46
                    text: qsTr("保存")
                    onClicked: {
                        if (panel.pkgs)
                            panel.pkgs.setDownloadSource("custom", customPkgUrlField.text.trim())
                    }
                }
            }
        }

        // AI Core package row (.pkg)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 12
            Layout.bottomMargin: 14
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 14

                Rectangle {
                    width: 42
                    height: 42
                    radius: pfTheme.rGly
                    color: pfTheme.field
                    border.width: 1
                    border.color: pfTheme.hair

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 20
                        height: 20
                        glyph: "chip"
                        ink: pfTheme.ink
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    RowLayout {
                        spacing: 8

                        Text {
                            text: "AI Core"
                            color: pfTheme.ink
                            font.family: pfTheme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        PfChip {
                            objectName: "pkgAiCoreState"
                            darkMode: panel.darkMode
                            small: true
                            variant: {
                                if (!panel.pkgs) return "neutral"
                                if (panel.pkgs.aiCoreError) return "err"
                                if (panel.pkgs.aiCoreInstalled) return "ok"
                                return "neutral"
                            }
                            text: {
                                if (!panel.pkgs) return qsTr("未安装")
                                if (panel.pkgs.aiCoreBusy)
                                    return Math.round((panel.pkgs.aiCoreProgress || 0) * 100) + "%"
                                if (panel.pkgs.aiCoreError)
                                    return qsTr("校验失败")
                                if (panel.pkgs.aiCoreInstalled)
                                    return "v" + String(panel.pkgs.aiCoreVersion || "0.1.1")
                                return qsTr("未安装")
                            }
                        }

                        Text {
                            objectName: "pkgAiCoreStatus"
                            visible: Boolean(panel.pkgs && (panel.pkgs.aiCoreBusy || panel.pkgs.aiCoreError) && String(panel.pkgs.aiCoreStatus || "").length > 0)
                            text: panel.pkgs ? String(panel.pkgs.aiCoreStatus || "") : ""
                            color: (panel.pkgs && panel.pkgs.aiCoreError) ? pfTheme.err : pfTheme.faint
                            font.family: pfTheme.uiFont
                            font.pixelSize: 12
                            font.features: ({ "tnum": 1 })
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }

                    PfProgressBar {
                        visible: Boolean(panel.pkgs && panel.pkgs.aiCoreBusy)
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        value: panel.pkgs ? Number(panel.pkgs.aiCoreProgress || 0) : 0
                    }
                }

                PfButton {
                    objectName: "pkgAiCoreRemoveBtn"
                    visible: Boolean(panel.pkgs && panel.pkgs.aiCoreInstalled && !panel.pkgs.aiCoreBusy)
                    darkMode: panel.darkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("移除")
                    onClicked: if (panel.pkgs) panel.pkgs.removePackage("ai-core")
                }

                PfButton {
                    objectName: "pkgAiCoreActionBtn"
                    darkMode: panel.darkMode
                    kind: (panel.pkgs && !panel.pkgs.aiCoreInstalled && !panel.pkgs.aiCoreBusy && !panel.pkgs.aiCoreError) ? "cta" : "glass"
                    size: "sm"
                    text: {
                        if (!panel.pkgs) return qsTr("下载")
                        if (panel.pkgs.aiCoreBusy) return qsTr("取消")
                        if (panel.pkgs.aiCoreError) return qsTr("重试")
                        if (panel.pkgs.aiCoreInstalled) return qsTr("重新下载")
                        return qsTr("下载")
                    }
                    onClicked: {
                        if (!panel.pkgs) return
                        if (panel.pkgs.aiCoreBusy)
                            panel.pkgs.cancelDownload("ai-core")
                        else
                            panel.pkgs.installPackage("ai-core")
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // Voice Pack row (.pkg)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 10
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 14

                Rectangle {
                    width: 42
                    height: 42
                    radius: pfTheme.rGly
                    color: pfTheme.field
                    border.width: 1
                    border.color: pfTheme.hair

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 20
                        height: 20
                        glyph: "mic"
                        ink: pfTheme.ink
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    RowLayout {
                        spacing: 8

                        Text {
                            text: qsTr("离线语音")
                            color: pfTheme.ink
                            font.family: pfTheme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        PfChip {
                            objectName: "pkgVoicePackState"
                            darkMode: panel.darkMode
                            small: true
                            variant: {
                                if (!panel.pkgs) return "neutral"
                                if (panel.pkgs.voicePackError) return "err"
                                if (panel.pkgs.voicePackInstalled) return "ok"
                                return "neutral"
                            }
                            text: {
                                if (!panel.pkgs) return qsTr("未安装")
                                if (panel.pkgs.voicePackBusy)
                                    return Math.round((panel.pkgs.voicePackProgress || 0) * 100) + "%"
                                if (panel.pkgs.voicePackError)
                                    return qsTr("校验失败")
                                if (panel.pkgs.voicePackInstalled)
                                    return "v" + String(panel.pkgs.voicePackVersion || "0.1.1")
                                return qsTr("未安装")
                            }
                        }

                        Text {
                            objectName: "pkgVoicePackStatus"
                            visible: Boolean(panel.pkgs && (panel.pkgs.voicePackBusy || panel.pkgs.voicePackError) && String(panel.pkgs.voicePackStatus || "").length > 0)
                            text: panel.pkgs ? String(panel.pkgs.voicePackStatus || "") : ""
                            color: (panel.pkgs && panel.pkgs.voicePackError) ? pfTheme.err : pfTheme.faint
                            font.family: pfTheme.uiFont
                            font.pixelSize: 12
                            font.features: ({ "tnum": 1 })
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }

                    PfProgressBar {
                        visible: Boolean(panel.pkgs && panel.pkgs.voicePackBusy)
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        value: panel.pkgs ? Number(panel.pkgs.voicePackProgress || 0) : 0
                    }
                }

                PfButton {
                    objectName: "pkgVoicePackRemoveBtn"
                    visible: Boolean(panel.pkgs && panel.pkgs.voicePackInstalled && !panel.pkgs.voicePackBusy)
                    darkMode: panel.darkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("移除")
                    onClicked: if (panel.pkgs) panel.pkgs.removePackage("voice-pack")
                }

                PfButton {
                    objectName: "pkgVoicePackActionBtn"
                    darkMode: panel.darkMode
                    kind: (panel.pkgs && !panel.pkgs.voicePackInstalled && !panel.pkgs.voicePackBusy && !panel.pkgs.voicePackError) ? "cta" : "glass"
                    size: "sm"
                    text: {
                        if (!panel.pkgs) return qsTr("下载")
                        if (panel.pkgs.voicePackBusy) return qsTr("取消")
                        if (panel.pkgs.voicePackError) return qsTr("重试")
                        if (panel.pkgs.voicePackInstalled) return qsTr("重新下载")
                        return qsTr("下载")
                    }
                    onClicked: {
                        if (!panel.pkgs) return
                        if (panel.pkgs.voicePackBusy)
                            panel.pkgs.cancelDownload("voice-pack")
                        else
                            panel.pkgs.installPackage("voice-pack")
                    }
                }
            }
        }

        Text {
            visible: Boolean(panel.pkgs && String(panel.pkgs.packagesDir || "").length > 0)
            text: panel.pkgs ? String(panel.pkgs.packagesDir || "") : ""
            color: pfTheme.faint
            font.family: pfTheme.uiFont
            font.pixelSize: 12
            elide: Text.ElideMiddle
            Layout.fillWidth: true
            Layout.bottomMargin: 8
        }
    }

    // ═════════════════════════════════════════════════════════════
    // 2. 模型渠道 (SET.ai1 card 2)
    // ═════════════════════════════════════════════════════════════
    GroupHeader {
        Layout.topMargin: (panel.pkgs && panel.pkgs.supported) ? 6 : 0
        text: qsTr("模型渠道")
    }

    GlassCard {
        id: agentSettingsCard
        objectName: "agentSettingsCard"

        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 14

            // Channel selector row + "+ 新增" (+ delete when >1)
            Flow {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: (panel.agent && panel.agent.channels) ? panel.agent.channels : []
                    delegate: Item {
                        required property var modelData
                        readonly property bool isCur: String(modelData.id) === panel.editChannelId
                        objectName: "agentChannelTab-" + String(modelData.id)
                        implicitWidth: chTabLbl.implicitWidth + 28
                        implicitHeight: 34

                        Rectangle {
                            anchors.fill: parent
                            radius: pfTheme.rOpt
                            color: parent.isCur
                                ? Qt.rgba(pfTheme.accent.r, pfTheme.accent.g, pfTheme.accent.b, 0.16)
                                : pfTheme.field
                            border.width: parent.isCur ? 1.5 : 1.0
                            border.color: parent.isCur
                                ? Qt.rgba(pfTheme.accent.r, pfTheme.accent.g, pfTheme.accent.b, 0.62)
                                : pfTheme.hair
                        }

                        Text {
                            id: chTabLbl
                            anchors.centerIn: parent
                            text: String(modelData.name || modelData.id || qsTr("渠道"))
                            color: parent.isCur ? pfTheme.accent : pfTheme.ink
                            font.family: pfTheme.uiFont
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.loadChannelIntoEditor(modelData)
                        }
                    }
                }

                Item {
                    implicitWidth: addChLink.implicitWidth + 8
                    implicitHeight: 34

                    PfButton {
                        id: addChLink
                        objectName: "agentAddChannelBtn"
                        anchors.centerIn: parent
                        darkMode: panel.darkMode
                        kind: "link"
                        text: qsTr("＋ 新增")
                        onClicked: panel.startNewChannelDraft()
                    }
                }
            }

            // Channel Name
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7

                RowLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: 4
                    Text {
                        text: qsTr("名称")
                        color: pfTheme.muted
                        font.family: pfTheme.uiFont
                        font.pixelSize: 12
                    }
                    Item { Layout.fillWidth: true }
                    PfButton {
                        objectName: "agentDeleteChannelBtn"
                        visible: Boolean(panel.agent && panel.agent.channels && panel.agent.channels.length > 1 && panel.editChannelId.length > 0)
                        darkMode: panel.darkMode
                        kind: "link"
                        danger: true
                        text: qsTr("删除渠道")
                        onClicked: {
                            if (panel.agent && typeof panel.agent.removeProviderChannel === "function") {
                                panel.agent.removeProviderChannel(panel.editChannelId)
                                panel.editChannelId = ""
                                panel.syncFromBackend()
                            }
                        }
                    }
                }

                PfTextField {
                    id: channelNameField
                    objectName: "agentChannelNameField"
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    placeholderText: qsTr("默认渠道")
                    onTextEdited: {
                        panel.editChannelName = text
                        if (!panel.suppressDraftDirty)
                            panel.channelDraftDirty = true
                    }
                }
            }

            // Protocol (协议)
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7

                Text {
                    text: qsTr("协议")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                PfOptionGroup {
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    currentValue: panel.editDialect
                    options: [
                        { value: "deepseek",           label: qsTr("OpenAI 补全") },
                        { value: "openai_responses",   label: "OpenAI Responses" },
                        { value: "anthropic_messages", label: "Anthropic" },
                        { value: "openai_realtime",    label: "OpenAI Realtime" },
                        { value: "gemini_live",        label: "Gemini Live" }
                    ]
                    onActivated: val => panel.selectDialect(String(val))
                }
            }

            // Thinking Dialect (思考方言)
            ColumnLayout {
                visible: !panel.editChannelIsRealtime
                Layout.fillWidth: true
                spacing: 7

                Text {
                    text: qsTr("思考方言")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                PfOptionGroup {
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    currentValue: panel.editThinkingFormat
                    options: [
                        { value: "auto",       label: qsTr("自动") },
                        { value: "openai",     label: "OpenAI" },
                        { value: "deepseek",   label: "DeepSeek" },
                        { value: "qwen",       label: qsTr("千问") },
                        { value: "zai",        label: qsTr("智谱 GLM") },
                        { value: "volcengine", label: qsTr("火山方舟") },
                        { value: "vllm",       label: "vLLM" },
                        { value: "none",       label: qsTr("不思考") }
                    ]
                    onActivated: val => {
                        panel.editThinkingFormat = String(val)
                        if (!panel.suppressDraftDirty)
                            panel.channelDraftDirty = true
                    }
                }
            }

            // Endpoint URL (接口地址)
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7

                Text {
                    text: qsTr("接口地址")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                PfTextField {
                    id: urlField
                    objectName: "agentEndpointField"
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    placeholderText: "https://api.example.com/v1"
                    onTextEdited: {
                        if (!panel.suppressDraftDirty)
                            panel.channelDraftDirty = true
                    }
                }
            }

            // API Key (API 密钥)
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7

                Text {
                    text: qsTr("API 密钥")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    PfTextField {
                        id: apiKeyField
                        objectName: "agentKeyField"
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        iconGlyph: "key"
                        passwordField: true
                        placeholderText: (panel.currentChannelHasSavedKey() && !panel.clearApiKeyRequested)
                            ? qsTr("已保存")
                            : "sk-..."
                        onTextEdited: {
                            if (text.length > 0)
                                panel.clearApiKeyRequested = false
                            if (!panel.suppressDraftDirty)
                                panel.channelDraftDirty = true
                        }
                    }

                    PfButton {
                        visible: panel.currentChannelHasSavedKey() && !panel.clearApiKeyRequested
                        darkMode: panel.darkMode
                        kind: "glass"
                        size: "sm"
                        implicitHeight: 46
                        text: qsTr("清除")
                        onClicked: {
                            apiKeyField.text = ""
                            panel.clearApiKeyRequested = true
                            panel.channelDraftDirty = true
                        }
                    }
                }
            }

            // Models (模型)
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: qsTr("模型")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    PfTextField {
                        id: modelField
                        objectName: "agentModelField"
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        placeholderText: qsTr("模型 ID")
                        onAccepted: {
                            if (text.trim().length > 0) {
                                panel.addModelToDraft(text)
                                text = ""
                            }
                        }
                    }

                    PfButton {
                        objectName: "agentAddModelBtn"
                        darkMode: panel.darkMode
                        kind: "glass"
                        size: "sm"
                        implicitHeight: 46
                        text: qsTr("添加")
                        onClicked: {
                            if (modelField.text.trim().length > 0) {
                                panel.addModelToDraft(modelField.text)
                                modelField.text = ""
                            }
                        }
                    }

                    PfButton {
                        objectName: "agentFetchModelsBtn"
                        visible: !panel.editChannelIsRealtime
                        darkMode: panel.darkMode
                        kind: "glass"
                        size: "sm"
                        implicitHeight: 46
                        enabled: !Boolean(panel.agent && panel.agent.fetchingModels)
                        busy: Boolean(panel.agent && panel.agent.fetchingModels)
                        text: Boolean(panel.agent && panel.agent.fetchingModels) ? qsTr("拉取中…") : qsTr("拉取")
                        onClicked: {
                            if (panel.agent && typeof panel.agent.fetchProviderModels === "function") {
                                panel.agent.fetchProviderModels(
                                    panel.editChannelId,
                                    urlField.text,
                                    apiKeyField.text,
                                    panel.clearApiKeyRequested,
                                    panel.editDialect
                                )
                            }
                        }
                    }
                }

                // Fetch status & candidate chips
                Text {
                    visible: Boolean(panel.agent && String(panel.agent.modelsFetchStatus || "").length > 0
                        && (!panel.agent.fetchedModels || panel.agent.fetchedModels.length === 0))
                    text: panel.agent ? String(panel.agent.modelsFetchStatus || "") : ""
                    color: (panel.agent && panel.agent.modelsFetchOk) ? pfTheme.ok : pfTheme.err
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    Layout.leftMargin: 4
                }

                // 1:1 复刻原型 `.fetch-box` + `.fetch-list`（内凹纵向滚动列表，完整显示长模型 ID 与勾选态）
                Rectangle {
                    visible: Boolean(panel.agent && panel.agent.fetchedModels && panel.agent.fetchedModels.length > 0)
                    Layout.fillWidth: true
                    implicitHeight: fetchInnerCol.implicitHeight + 16
                    radius: pfTheme.rInput
                    color: pfTheme.field
                    border.width: 1
                    border.color: pfTheme.hair

                    ColumnLayout {
                        id: fetchInnerCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 8
                        spacing: 6

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 6
                            Layout.rightMargin: 6
                            Text {
                                text: panel.agent && String(panel.agent.modelsFetchStatus || "").length > 0
                                    ? String(panel.agent.modelsFetchStatus)
                                    : qsTr("已拉取 %1 个模型").arg(panel.agent && panel.agent.fetchedModels ? panel.agent.fetchedModels.length : 0)
                                color: pfTheme.muted
                                font.family: pfTheme.uiFont
                                font.pixelSize: 12
                                font.features: ({ "tnum": 1 })
                            }
                            Item { Layout.fillWidth: true }
                        }

                        Flickable {
                            id: fetchScroll
                            Layout.fillWidth: true
                            readonly property int maxH: 188
                            implicitHeight: Math.min(maxH, fetchItemsCol.implicitHeight)
                            contentWidth: width
                            contentHeight: fetchItemsCol.implicitHeight
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds

                            Column {
                                id: fetchItemsCol
                                width: fetchScroll.width
                                spacing: 3

                                Repeater {
                                    model: (panel.agent && panel.agent.fetchedModels) ? panel.agent.fetchedModels : []
                                    delegate: Rectangle {
                                        id: fetchRowItem
                                        required property var modelData
                                        readonly property string mid: String(modelData)
                                        readonly property bool isPicked: panel.editChannelModels.indexOf(mid) >= 0
                                        width: fetchItemsCol.width
                                        height: Math.max(34, midLabel.implicitHeight + 14)
                                        radius: 10
                                        color: isPicked
                                            ? Qt.rgba(pfTheme.accent.r, pfTheme.accent.g, pfTheme.accent.b, 0.14)
                                            : (fetchRowHover.hovered ? pfTheme.g1 : "transparent")

                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 10
                                            anchors.rightMargin: 10
                                            spacing: 10

                                            Rectangle {
                                                width: 17
                                                height: 17
                                                radius: 5
                                                color: fetchRowItem.isPicked ? pfTheme.accent : pfTheme.field
                                                border.width: fetchRowItem.isPicked ? 0 : 1
                                                border.color: pfTheme.hair
                                                Layout.alignment: Qt.AlignVCenter

                                                HomeIcon {
                                                    visible: fetchRowItem.isPicked
                                                    anchors.centerIn: parent
                                                    width: 11
                                                    height: 11
                                                    glyph: "check"
                                                    ink: pfTheme.accentInk
                                                }
                                            }

                                            Text {
                                                id: midLabel
                                                text: fetchRowItem.mid
                                                color: fetchRowItem.isPicked ? pfTheme.accent : pfTheme.ink
                                                font.family: pfTheme.monoFont
                                                font.pixelSize: 12
                                                font.weight: fetchRowItem.isPicked ? Font.DemiBold : Font.Medium
                                                wrapMode: Text.WrapAnywhere
                                                Layout.fillWidth: true
                                                Layout.alignment: Qt.AlignVCenter
                                            }
                                        }

                                        HoverHandler {
                                            id: fetchRowHover
                                            cursorShape: Qt.PointingHandCursor
                                        }

                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: panel.toggleModelInDraft(fetchRowItem.mid)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Active model tags (.tags / .tag)
                Flow {
                    visible: panel.editChannelModels.length > 0
                    Layout.fillWidth: true
                    spacing: 6

                    Repeater {
                        model: panel.editChannelModels
                        delegate: Rectangle {
                            required property string modelData
                            height: 28
                            width: tagInnerRow.implicitWidth + 17
                            radius: 999
                            color: pfTheme.field
                            border.width: 1
                            border.color: pfTheme.hair

                            RowLayout {
                                id: tagInnerRow
                                anchors.fill: parent
                                anchors.leftMargin: 11
                                anchors.rightMargin: 5
                                spacing: 6

                                Text {
                                    text: modelData
                                    color: pfTheme.ink
                                    font.family: pfTheme.monoFont
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    Layout.alignment: Qt.AlignVCenter
                                }

                                Rectangle {
                                    width: 18
                                    height: 18
                                    radius: 9
                                    color: tagDelHover.hovered ? pfTheme.gs1 : pfTheme.g1
                                    Layout.alignment: Qt.AlignVCenter

                                    HomeIcon {
                                        anchors.centerIn: parent
                                        width: 10
                                        height: 10
                                        glyph: "x"
                                        ink: pfTheme.muted
                                    }

                                    HoverHandler {
                                        id: tagDelHover
                                        cursorShape: Qt.PointingHandCursor
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: panel.removeModelFromDraft(modelData)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                PfButton {
                    objectName: "agentSaveChannelBtn"
                    darkMode: panel.darkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("保存渠道")
                    onClicked: panel.saveCurrentChannelDraft()
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // 3. 模型：执行模型 & 规划模型 (SET.ai2 card 1)
    // ═════════════════════════════════════════════════════════════
    GroupHeader {
        text: qsTr("模型")
    }

    GlassCard {
        id: dualBrainCard
        objectName: "agentDualBrainCard"

        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 12

            // Fast / Execution Model (执行模型)
            RowLayout {
                spacing: 8
                HomeIcon {
                    width: 16
                    height: 16
                    glyph: "bolt"
                    ink: pfTheme.accent
                }
                Text {
                    text: qsTr("执行模型")
                    color: pfTheme.ink
                    font.family: pfTheme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
            }

            PfOptionGroup {
                id: fastBrainSelector
                objectName: "agentFastBrainSelector"
                Layout.fillWidth: true
                darkMode: panel.darkMode
                dropdown: true
                readonly property var pool: (panel.agent && panel.agent.fastModelPool) ? panel.agent.fastModelPool : []
                currentValue: {
                    const pId = panel.agent ? String(panel.agent.fastProviderId || "") : ""
                    const mId = panel.agent ? String(panel.agent.fastModel || "") : ""
                    return pId + "::" + mId
                }
                options: {
                    const out = []
                    for (let i = 0; i < pool.length; ++i) {
                        const item = pool[i]
                        const key = String(item.key || (String(item.providerId) + "::" + String(item.model)))
                        out.push({
                            value: key,
                            label: String(item.model || item.label || ""),
                            sublabel: pool.length > 3 && item.providerName ? String(item.providerName) : "",
                            selected: Boolean(item.selected) || (String(item.providerId) === String(panel.agent ? panel.agent.fastProviderId : "")
                                && String(item.model) === String(panel.agent ? panel.agent.fastModel : "")),
                            objectName: "fastPoolItem-" + key
                        })
                    }
                    return out
                }
                onActivated: (val, idx) => {
                    if (panel.agent && idx >= 0 && idx < pool.length && typeof panel.agent.selectFastBrain === "function") {
                        const item = pool[idx]
                        panel.agent.selectFastBrain(String(item.providerId), String(item.model))
                    }
                }
            }

            ColumnLayout {
                objectName: "agentFastEffortRow"
                visible: !panel.activeFastIsRealtime && Boolean(!panel.agent || panel.agent.fastSupportsThinking !== false)
                Layout.fillWidth: true
                spacing: 8

                readonly property var fastEffOpts: panel.filterEffortOptions(panel.agent ? panel.agent.fastSupportedEfforts : null)
                readonly property string fastCurEffort: panel.resolveHighlightedEffort(
                    panel.agent ? panel.agent.fastReasoningEffort : "disabled",
                    fastEffOpts,
                    false,
                    panel.agent ? panel.agent.fastMinEnabledEffort : "low"
                )

                Text {
                    text: qsTr("思考")
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                }

                PfOptionGroup {
                    objectName: "agentFastEffortSelector"
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    dropdown: true
                    currentValue: parent.fastCurEffort
                    options: {
                        const out = []
                        const src = parent.fastEffOpts
                        for (let i = 0; i < src.length; ++i) {
                            out.push({
                                value: src[i].id,
                                label: src[i].label,
                                objectName: "fastEffortItem-" + src[i].id
                            })
                        }
                        return out
                    }
                    onActivated: val => {
                        if (panel.agent && typeof panel.agent.setFastReasoningEffort === "function")
                            panel.agent.setFastReasoningEffort(String(val))
                    }
                }
            }

            Text {
                objectName: "agentRealtimeSingleBrainHint"
                visible: panel.activeFastIsRealtime
                text: qsTr("实时流模型采用单模型直连。")
                color: pfTheme.muted
                font.family: pfTheme.uiFont
                font.pixelSize: 12
            }

            Rectangle {
                visible: !panel.activeFastIsRealtime
                Layout.fillWidth: true
                Layout.topMargin: 4
                Layout.bottomMargin: 4
                height: 1
                color: pfTheme.hair
            }

            // Slow / Planning Model (规划模型)
            ColumnLayout {
                id: slowBrainSection
                objectName: "agentSlowBrainSection"
                visible: !panel.activeFastIsRealtime
                Layout.fillWidth: true
                spacing: 12

                RowLayout {
                    spacing: 8
                    HomeIcon {
                        width: 16
                        height: 16
                        glyph: "brain"
                        ink: pfTheme.brainPurple
                    }
                    Text {
                        text: qsTr("规划模型")
                        color: pfTheme.ink
                        font.family: pfTheme.uiFont
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }
                }

                PfOptionGroup {
                    id: slowBrainSelector
                    objectName: "agentSlowBrainSelector"
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    dropdown: true
                    readonly property var pool: (panel.agent && panel.agent.slowModelPool) ? panel.agent.slowModelPool : []
                    readonly property bool followFast: !panel.agent || String(panel.agent.slowMode || "follow_fast") === "follow_fast"
                    currentValue: followFast
                        ? "__follow_fast__"
                        : (String(panel.agent.slowProviderId || "") + "::" + String(panel.agent.slowModel || ""))
                    options: {
                        const out = [{
                            value: "__follow_fast__",
                            label: qsTr("同执行模型"),
                            selected: followFast,
                            objectName: "slowPoolItem-follow_fast"
                        }]
                        for (let i = 0; i < pool.length; ++i) {
                            const item = pool[i]
                            const key = String(item.key || (String(item.providerId) + "::" + String(item.model)))
                            if (key === "follow_fast")
                                continue
                            out.push({
                                value: key,
                                label: String(item.model || item.label || ""),
                                sublabel: pool.length > 3 && item.providerName ? String(item.providerName) : "",
                                selected: !followFast && (Boolean(item.selected)
                                    || (String(item.providerId) === String(panel.agent ? panel.agent.slowProviderId : "")
                                        && String(item.model) === String(panel.agent ? panel.agent.slowModel : ""))),
                                objectName: "slowPoolItem-" + key
                            })
                        }
                        return out
                    }
                    onActivated: (val) => {
                        if (!panel.agent || typeof panel.agent.selectSlowBrain !== "function")
                            return
                        const curEff = String(panel.agent.slowReasoningEffort || "low")
                        if (val === "__follow_fast__") {
                            panel.agent.selectSlowBrain("follow_fast", "", "", curEff)
                            return
                        }
                        for (let i = 0; i < pool.length; ++i) {
                            const item = pool[i]
                            const key = String(item.key || (String(item.providerId) + "::" + String(item.model)))
                            if (key === val) {
                                panel.agent.selectSlowBrain("custom", String(item.providerId), String(item.model), curEff)
                                break
                            }
                        }
                    }
                }

                ColumnLayout {
                    objectName: "agentSlowEffortRow"
                    visible: Boolean(!panel.agent || panel.agent.slowSupportsThinking !== false)
                    Layout.fillWidth: true
                    spacing: 8

                    readonly property var slowEffOpts: panel.filterEffortOptions(panel.agent ? panel.agent.slowSupportedEfforts : null)
                    readonly property string slowCurEffort: panel.resolveHighlightedEffort(
                        panel.agent ? panel.agent.slowReasoningEffort : "low",
                        slowEffOpts,
                        true,
                        panel.agent ? panel.agent.slowMinEnabledEffort : "low"
                    )

                    Text {
                        text: qsTr("思考")
                        color: pfTheme.muted
                        font.family: pfTheme.uiFont
                        font.pixelSize: 12
                    }

                    PfOptionGroup {
                        objectName: "agentSlowEffortSelector"
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        dropdown: true
                        currentValue: parent.slowCurEffort
                        options: {
                            const out = []
                            const src = parent.slowEffOpts
                            for (let i = 0; i < src.length; ++i) {
                                out.push({
                                    value: src[i].id,
                                    label: src[i].label,
                                    objectName: "slowEffortItem-" + src[i].id
                                })
                            }
                            return out
                        }
                        onActivated: val => {
                            if (panel.agent && typeof panel.agent.setSlowReasoningEffort === "function")
                                panel.agent.setSlowReasoningEffort(String(val))
                        }
                    }
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // 4. 语音识别 (SET.ai2 card 2)
    // ═════════════════════════════════════════════════════════════
    GroupHeader {
        text: qsTr("语音识别")
    }

    GlassCard {
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("识别方式")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSegmented {
                darkMode: panel.darkMode
                currentValue: panel.editAsrMode === "openai" ? "openai" : "local"
                options: [
                    { value: "local",  label: qsTr("本地") },
                    { value: "openai", label: qsTr("远程") }
                ]
                onActivated: val => {
                    panel.editAsrMode = String(val)
                    panel.asrDraftDirty = true
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // Local ASR models
        ColumnLayout {
            visible: panel.editAsrMode !== "openai"
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 10

            Text {
                text: qsTr("模型")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }

            PfOptionGroup {
                Layout.fillWidth: true
                darkMode: panel.darkMode
                currentValue: panel.editAsrProfile
                options: [
                    { value: "sensevoice-small", label: "SenseVoice" },
                    { value: "paraformer-zh",    label: "Paraformer" },
                    { value: "whisper-small",    label: "Whisper" }
                ]
                onActivated: val => {
                    panel.editAsrProfile = String(val)
                    panel.asrDraftDirty = true
                }
            }
        }

        // Remote OpenAI-compatible ASR
        ColumnLayout {
            visible: panel.editAsrMode === "openai"
            Layout.fillWidth: true
            Layout.topMargin: 12
            Layout.bottomMargin: 14
            spacing: 12

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7
                Text { text: qsTr("接口地址"); color: pfTheme.muted; font.family: pfTheme.uiFont; font.pixelSize: 12; Layout.leftMargin: 4 }
                PfTextField {
                    id: asrEndpointField
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    placeholderText: "https://api.example.com/v1/audio/transcriptions"
                    onTextEdited: panel.asrDraftDirty = true
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7
                Text { text: qsTr("模型"); color: pfTheme.muted; font.family: pfTheme.uiFont; font.pixelSize: 12; Layout.leftMargin: 4 }
                PfTextField {
                    id: asrModelField
                    Layout.fillWidth: true
                    darkMode: panel.darkMode
                    placeholderText: "whisper-1"
                    onTextEdited: panel.asrDraftDirty = true
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 7
                Text { text: qsTr("API 密钥"); color: pfTheme.muted; font.family: pfTheme.uiFont; font.pixelSize: 12; Layout.leftMargin: 4 }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    PfTextField {
                        id: asrKeyField
                        Layout.fillWidth: true
                        darkMode: panel.darkMode
                        iconGlyph: "key"
                        passwordField: true
                        placeholderText: (panel.agent && panel.agent.hasAsrApiKey && !panel.clearAsrKeyRequested)
                            ? qsTr("已保存")
                            : "sk-..."
                        onTextEdited: {
                            if (text.length > 0)
                                panel.clearAsrKeyRequested = false
                            panel.asrDraftDirty = true
                        }
                    }
                    PfButton {
                        visible: Boolean(panel.agent && panel.agent.hasAsrApiKey && !panel.clearAsrKeyRequested)
                        darkMode: panel.darkMode
                        kind: "glass"
                        size: "sm"
                        implicitHeight: 46
                        text: qsTr("清除")
                        onClicked: {
                            asrKeyField.text = ""
                            panel.clearAsrKeyRequested = true
                            panel.asrDraftDirty = true
                        }
                    }
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // 5. 行为 (SET.ai2 card 3)
    // ═════════════════════════════════════════════════════════════
    GroupHeader {
        text: qsTr("行为")
    }

    GlassCard {
        // 控制目标
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("控制目标")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSegmented {
                darkMode: panel.darkMode
                currentValue: (panel.agent && String(panel.agent.deviceTarget) === "android") ? "android" : "desktop"
                options: [
                    { value: "desktop", label: "Windows" },
                    { value: "android", label: "Android" }
                ]
                onActivated: val => {
                    if (panel.agent && typeof panel.agent.setDeviceTarget === "function")
                        panel.agent.setDeviceTarget(String(val))
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 显示器
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("显示器")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSegmented {
                darkMode: panel.darkMode
                minSegmentWidth: 56
                currentValue: panel.agent && String(panel.agent.displayTarget || "auto").length > 0
                    ? String(panel.agent.displayTarget)
                    : "auto"
                options: {
                    const out = [{ value: "auto", label: qsTr("自动") }]
                    const displays = (panel.agent && panel.agent.remoteDisplays) ? panel.agent.remoteDisplays : []
                    if (displays.length > 0) {
                        for (let i = 0; i < displays.length; ++i) {
                            const d = displays[i]
                            const idx = d.index !== undefined ? String(d.index) : String(i)
                            out.push({ value: idx, label: "#" + (Number(idx) + 1) })
                        }
                    } else {
                        out.push({ value: "0", label: "#1" })
                    }
                    return out
                }
                onActivated: val => {
                    if (panel.agent && typeof panel.agent.setDisplayTarget === "function")
                        panel.agent.setDisplayTarget(String(val))
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 上下文上限
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 10

            Text {
                text: qsTr("上下文上限")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                PfSegmented {
                    darkMode: panel.darkMode
                    minSegmentWidth: 62
                    currentValue: Math.round(((panel.agent && panel.agent.contextMaxTokens !== undefined)
                        ? panel.agent.contextMaxTokens : 131072) / 1024)
                    options: [
                        { value: 64,  label: "64K" },
                        { value: 128, label: "128K" },
                        { value: 200, label: "200K" },
                        { value: 256, label: "256K" }
                    ]
                    onAboutToActivate: panel.suppressFieldCommit = true
                    onActivated: val => {
                        const k = Number(val)
                        panel.localValidationNotice = ""
                        customContextKField.text = String(k)
                        if (panel.agent && typeof panel.agent.setContextMaxTokens === "function")
                            panel.agent.setContextMaxTokens(k * 1024)
                        Qt.callLater(() => { panel.suppressFieldCommit = false })
                    }
                }

                PfTextField {
                    id: customContextKField
                    objectName: "agentContextWindowKInput"
                    Layout.preferredWidth: 96
                    darkMode: panel.darkMode
                    fieldHeight: 36
                    fieldRadius: 12
                    fontPixelSize: 13
                    tabularNums: true
                    placeholderText: "128"
                    validator: RegularExpressionValidator { regularExpression: /^\d{0,4}$/ }
                    Binding {
                        target: customContextKField
                        property: "text"
                        value: String(Math.round(((panel.agent && panel.agent.contextMaxTokens !== undefined)
                            ? panel.agent.contextMaxTokens : 131072) / 1024))
                        when: !customContextKField.inputActiveFocus
                        restoreMode: Binding.RestoreBindingOrValue
                    }
                    onEditingFinished: {
                        if (panel.suppressFieldCommit || panel.submittingSave)
                            return
                        const trimmed = text.trim()
                        if (/^\d+$/.test(trimmed)) {
                            const k = parseInt(trimmed, 10)
                            if (k >= 16 && k <= 1024) {
                                panel.localValidationNotice = ""
                                if (panel.agent && typeof panel.agent.setContextMaxTokens === "function")
                                    panel.agent.setContextMaxTokens(k * 1024)
                                text = String(k)
                            } else {
                                panel.localValidationNotice = qsTr("请输入有效整数：上下文窗口 16–1024K，单次步数上限 10–1000。")
                            }
                        }
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 单次任务步数上限
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 10

            Text {
                text: qsTr("单次任务步数上限")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                PfSegmented {
                    darkMode: panel.darkMode
                    minSegmentWidth: 64
                    currentValue: (panel.agent && panel.agent.maxStepsPerTask !== undefined) ? panel.agent.maxStepsPerTask : 160
                    options: [
                        { value: 36,  label: "36" },
                        { value: 160, label: "160" },
                        { value: 300, label: "300" }
                    ]
                    onAboutToActivate: panel.suppressFieldCommit = true
                    onActivated: val => {
                        const n = Number(val)
                        panel.localValidationNotice = ""
                        customStepsField.text = String(n)
                        if (panel.agent && typeof panel.agent.setMaxStepsPerTask === "function")
                            panel.agent.setMaxStepsPerTask(n)
                        Qt.callLater(() => { panel.suppressFieldCommit = false })
                    }
                }

                PfTextField {
                    id: customStepsField
                    objectName: "agentMaxStepsInput"
                    Layout.preferredWidth: 96
                    darkMode: panel.darkMode
                    fieldHeight: 36
                    fieldRadius: 12
                    fontPixelSize: 13
                    tabularNums: true
                    placeholderText: "160"
                    validator: RegularExpressionValidator { regularExpression: /^\d{0,4}$/ }
                    Binding {
                        target: customStepsField
                        property: "text"
                        value: String((panel.agent && panel.agent.maxStepsPerTask !== undefined) ? panel.agent.maxStepsPerTask : 160)
                        when: !customStepsField.inputActiveFocus
                        restoreMode: Binding.RestoreBindingOrValue
                    }
                    onEditingFinished: {
                        if (panel.suppressFieldCommit || panel.submittingSave)
                            return
                        const trimmed = text.trim()
                        if (/^\d+$/.test(trimmed)) {
                            const n = parseInt(trimmed, 10)
                            if (n >= 10 && n <= 1000) {
                                panel.localValidationNotice = ""
                                if (panel.agent && typeof panel.agent.setMaxStepsPerTask === "function")
                                    panel.agent.setMaxStepsPerTask(n)
                                text = String(n)
                            } else {
                                panel.localValidationNotice = qsTr("请输入有效整数：上下文窗口 16–1024K，单次步数上限 10–1000。")
                            }
                        }
                    }
                }
            }
        }

        // Hidden/backing capture fields preserved for saveConfig compatibility
        Item {
            visible: false
            width: 0
            height: 0
            PfTextField { id: maxEdgeField; text: "1280" }
            PfTextField { id: jpegQualityField; text: "58" }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 被控端 Esc 停止 AI
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("被控端 Esc 停止 AI")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSwitch {
                objectName: "agentRemoteEscSwitch"
                darkMode: panel.darkMode
                checked: Boolean(panel.agent && panel.agent.remoteEscStop)
                accessibleLabel: qsTr("被控端 Esc 停止 AI")
                onToggled: val => {
                    if (panel.agent && typeof panel.agent.setRemoteEscStop === "function")
                        panel.agent.setRemoteEscStop(val)
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 经验手册
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Text {
                    text: qsTr("经验手册")
                    color: pfTheme.ink
                    font.family: pfTheme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }

                Text {
                    visible: Boolean(panel.agent && panel.agent.playbookCount > 0)
                    text: qsTr("已记住 %1 条").arg(panel.agent ? panel.agent.playbookCount : 0)
                    color: pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                    font.features: ({ "tnum": 1 })
                }
            }

            PfButton {
                objectName: "agentPlaybookOpenFileBtn"
                visible: Boolean(panel.backend && typeof panel.backend.openLocalPlaybookFile === "function")
                darkMode: panel.darkMode
                kind: "glass"
                size: "mini"
                text: qsTr("打开记忆文件")
                onClicked: panel.backend.openLocalPlaybookFile()
            }

            PfButton {
                objectName: "agentPlaybookClearBtn"
                visible: Boolean(panel.agent && panel.agent.playbookCount > 0)
                darkMode: panel.darkMode
                kind: "glass"
                size: "mini"
                text: qsTr("清空")
                onClicked: {
                    if (panel.agent && typeof panel.agent.clearPlaybook === "function")
                        panel.agent.clearPlaybook()
                }
            }

            PfSwitch {
                objectName: "agentPlaybookSwitch"
                darkMode: panel.darkMode
                checked: (panel.agent && panel.agent.playbookEnabled !== undefined) ? Boolean(panel.agent.playbookEnabled) : true
                accessibleLabel: qsTr("经验手册")
                onToggled: val => {
                    if (panel.agent && typeof panel.agent.setPlaybookEnabled === "function")
                        panel.agent.setPlaybookEnabled(val)
                }
            }
        }

        Rectangle {
            visible: Boolean(panel.backend && panel.backend.agentSupported)
            Layout.fillWidth: true
            height: 1
            color: pfTheme.hair
        }

        // 全局 AI 悬浮条
        RowLayout {
            visible: Boolean(panel.backend && panel.backend.agentSupported)
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Text {
                    text: qsTr("全局 AI 悬浮条")
                    color: pfTheme.ink
                    font.family: pfTheme.uiFont
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }

                Text {
                    objectName: "agentBarHintLabel"
                    text: Boolean(panel.backend && panel.backend.agentSuppressedByRemoteControl)
                        ? qsTr("本机正在被控，悬浮条已暂时隐藏")
                        : "Ctrl + Alt + Space"
                    color: Boolean(panel.backend && panel.backend.agentSuppressedByRemoteControl) ? pfTheme.warn : pfTheme.muted
                    font.family: pfTheme.uiFont
                    font.pixelSize: 12
                }
            }

            PfSwitch {
                objectName: "agentBarEnabledSwitch"
                darkMode: panel.darkMode
                enabled: !Boolean(panel.backend && panel.backend.agentSuppressedByRemoteControl)
                checked: Boolean(panel.backend && panel.backend.agentBarEnabled)
                accessibleLabel: qsTr("全局 AI 悬浮条")
                onToggled: val => {
                    if (panel.backend && typeof panel.backend.setAgentBarEnabled === "function")
                        panel.backend.setAgentBarEnabled(val)
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 显示 AI 光标
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("显示 AI 光标")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSwitch {
                darkMode: panel.darkMode
                checked: (panel.agent && panel.agent.virtualCursor !== undefined) ? Boolean(panel.agent.virtualCursor) : true
                accessibleLabel: qsTr("显示 AI 光标")
                onToggled: val => {
                    if (panel.agent && typeof panel.agent.setVirtualCursor === "function")
                        panel.agent.setVirtualCursor(val)
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 显示字幕
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("显示字幕")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSwitch {
                darkMode: panel.darkMode
                checked: (panel.agent && panel.agent.routeRepliesToCaptions !== undefined) ? Boolean(panel.agent.routeRepliesToCaptions) : true
                accessibleLabel: qsTr("显示字幕")
                onToggled: val => {
                    if (panel.agent && typeof panel.agent.setRouteRepliesToCaptions === "function")
                        panel.agent.setRouteRepliesToCaptions(val)
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: pfTheme.hair }

        // 朗读回复
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 16

            Text {
                text: qsTr("朗读回复")
                color: pfTheme.ink
                font.family: pfTheme.uiFont
                font.pixelSize: 14
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            PfSwitch {
                darkMode: panel.darkMode
                checked: Boolean(panel.agent && panel.agent.ttsEnabled)
                accessibleLabel: qsTr("朗读回复")
                onToggled: val => {
                    if (panel.agent && typeof panel.agent.setTtsEnabled === "function")
                        panel.agent.setTtsEnabled(val)
                }
            }
        }
    }

    // ═════════════════════════════════════════════════════════════
    // 6. Pill Savebar (仅独立托管时可见；嵌入 SettingsPage 时统一由顶栏平级保存按钮接管)
    // ═════════════════════════════════════════════════════════════
    Item {
        visible: !panel.hostedInSettingsHeader
        Layout.fillWidth: true
        Layout.topMargin: 6
        implicitHeight: 54

        readonly property bool isSaving: Boolean(panel.agent && panel.agent.saving) || panel.submittingSave
        readonly property string noticeText: panel.localValidationNotice.length > 0
            ? panel.localValidationNotice
            : (panel.agent && panel.agent.saveNotice ? String(panel.agent.saveNotice) : "")
        readonly property bool noticeIsErr: panel.localValidationNotice.length > 0
            || Boolean(panel.agent && panel.agent.saveNoticeOk === false)

        PfGlass {
            anchors.fill: parent
            darkMode: panel.darkMode
            mode: "backdrop"
            strong: true
            backdropSource: panel.backdropSource
            glassRadius: 999
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 20
            anchors.rightMargin: 10
            spacing: 10

            PfSpinner {
                visible: parent.parent.isSaving
                size: 15
                strokeWidth: 1.8
                spinColor: pfTheme.muted
            }

            HomeIcon {
                visible: !parent.parent.isSaving && parent.parent.noticeText.length > 0 && !parent.parent.noticeIsErr
                width: 15
                height: 15
                glyph: "check"
                ink: pfTheme.ok
            }

            Text {
                objectName: "agentSaveNoticeLabel"
                text: parent.parent.isSaving
                    ? qsTr("正在保存…")
                    : (parent.parent.noticeText.length > 0
                        ? parent.parent.noticeText
                        : (panel.channelDraftDirty || panel.asrDraftDirty ? qsTr("有未保存的更改") : ""))
                color: parent.parent.isSaving
                    ? pfTheme.muted
                    : (parent.parent.noticeIsErr ? pfTheme.err : (parent.parent.noticeText.length > 0 ? pfTheme.ok : pfTheme.muted))
                font.family: pfTheme.uiFont
                font.pixelSize: 12
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            PfButton {
                objectName: "agentSaveButton"
                darkMode: panel.darkMode
                kind: "cta"
                size: "sm"
                enabled: !parent.parent.isSaving
                text: qsTr("保存")
                onClicked: panel.submitSave()
            }
        }
    }
}
