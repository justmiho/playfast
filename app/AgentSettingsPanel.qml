import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: panel
    required property var theme
    required property var backend
    readonly property var agent: backend ? backend.agent : null
    readonly property var pkgs: backend && backend.packages ? backend.packages : null

    readonly property bool isDark: Boolean(panel.theme && panel.theme.darkMode !== undefined ? panel.theme.darkMode : true)
    readonly property color cSurface: (panel.theme && panel.theme.panel !== undefined) ? panel.theme.panel : (isDark ? "#19191c" : "#ffffff")
    readonly property color cInset: (panel.theme && panel.theme.inset !== undefined) ? panel.theme.inset : (isDark ? "#202024" : "#f6f7fa")
    readonly property color cInputBg: (panel.theme && panel.theme.well !== undefined) ? panel.theme.well : (isDark ? "#131315" : "#f1f3f7")
    readonly property color cBorder: (panel.theme && panel.theme.line !== undefined) ? panel.theme.line : (isDark ? "#26262b" : "#dce0e6")
    readonly property color cHover: (panel.theme && panel.theme.hoverFill !== undefined) ? panel.theme.hoverFill : (isDark ? Qt.rgba(1, 1, 1, 0.06) : Qt.rgba(0, 0, 0, 0.05))
    readonly property color cInk: (panel.theme && panel.theme.ink !== undefined) ? panel.theme.ink : (isDark ? "#f2f3f6" : "#20252d")
    readonly property color cMuted: (panel.theme && panel.theme.muted !== undefined) ? panel.theme.muted : (isDark ? "#a7a9b4" : "#5d6572")
    readonly property color cAccent: (panel.theme && panel.theme.accent !== undefined) ? panel.theme.accent : "#0a84ff"
    readonly property color cSuccess: (panel.theme && panel.theme.success !== undefined) ? panel.theme.success : (isDark ? "#67da96" : "#167642")
    readonly property color cWarning: (panel.theme && panel.theme.warning !== undefined) ? panel.theme.warning : (isDark ? "#ffab9b" : "#ac392d")

    spacing: 14

    readonly property var dialects: ({
        "deepseek": { url: "", model: "" },
        "openai_realtime": { url: "wss://api.openai.com/v1/realtime", model: "gpt-4o-realtime-preview" },
        "gemini_live": { url: "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent", model: "gemini-2.0-flash-live-001" }
    })

    property string editChannelId: ""
    property string editChannelName: ""
    property string editDialect: "deepseek"
    property var editChannelModels: []
    property string editAsrMode: "local"
    property string editAsrProfile: "sensevoice-small"
    property bool clearApiKeyRequested: false
    property bool clearAsrKeyRequested: false

    readonly property bool activeFastIsRealtime: {
        if (panel.agent && panel.agent.fastIsRealtime !== undefined) {
            if (panel.agent.channels && panel.agent.channels.length > 0) {
                return Boolean(panel.agent.fastIsRealtime)
            }
        }
        return panel.editDialect === "openai_realtime" || panel.editDialect === "gemini_live"
    }

    function loadChannelIntoEditor(ch) {
        if (!ch) return
        editChannelId = String(ch.id || "")
        editChannelName = String(ch.name || "")
        editDialect = String(ch.dialect || "deepseek")
        urlField.text = String(ch.baseUrl || "")
        const mlist = []
        if (ch.models && ch.models.length !== undefined) {
            for (let i = 0; i < ch.models.length; ++i) {
                const m = String(ch.models[i] || "").trim()
                if (m.length > 0 && mlist.indexOf(m) < 0) mlist.push(m)
            }
        }
        editChannelModels = mlist
        modelField.text = ""
        apiKeyField.text = ""
        clearApiKeyRequested = false
    }

    function startNewChannelDraft() {
        editChannelId = ""
        editChannelName = ""
        editDialect = "deepseek"
        urlField.text = ""
        editChannelModels = []
        modelField.text = ""
        apiKeyField.text = ""
        clearApiKeyRequested = false
    }

    function currentChannelHasSavedKey() {
        if (!agent) return false
        if (agent.channels && agent.channels.length > 0 && editChannelId.length > 0) {
            for (let i = 0; i < agent.channels.length; ++i) {
                if (String(agent.channels[i].id) === editChannelId) {
                    return Boolean(agent.channels[i].hasApiKey)
                }
            }
            return false
        }
        return Boolean(agent.hasApiKey)
    }

    function addModelToDraft(rawModel) {
        const cleaned = String(rawModel || "").trim()
        if (!cleaned.length) return
        const next = editChannelModels.slice()
        if (next.indexOf(cleaned) < 0) {
            next.push(cleaned)
            editChannelModels = next
        }
    }

    function toggleModelInDraft(rawModel) {
        const cleaned = String(rawModel || "").trim()
        if (!cleaned.length) return
        const next = editChannelModels.slice()
        const idx = next.indexOf(cleaned)
        if (idx >= 0) next.splice(idx, 1)
        else next.push(cleaned)
        editChannelModels = next
    }

    function saveCurrentChannelDraft() {
        if (!agent) return ""
        const typedModel = modelField.text.trim()
        const merged = editChannelModels.slice()
        if (typedModel.length > 0 && merged.indexOf(typedModel) < 0) {
            merged.push(typedModel)
        }
        if (typeof agent.saveProviderChannel === "function") {
            const assigned = agent.saveProviderChannel(
                editChannelId,
                channelNameField.text.trim(),
                editDialect,
                urlField.text,
                merged,
                apiKeyField.text,
                clearApiKeyRequested,
                true
            )
            if (String(assigned || "").length > 0) {
                editChannelId = String(assigned)
                editChannelModels = merged
                apiKeyField.text = ""
                clearApiKeyRequested = false
            }
            return editChannelId
        }
        return ""
    }

    function syncFromBackend() {
        if (!agent) return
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
            editChannelId = "ch_default"
            editChannelName = ""
            editDialect = agent.dialect || "deepseek"
            urlField.text = agent.url || ""
            modelField.text = agent.model || ""
            editChannelModels = (agent.model && String(agent.model).trim().length > 0) ? [String(agent.model).trim()] : []
            apiKeyField.text = ""
            clearApiKeyRequested = false
        }
        editAsrMode = agent.asrMode || "local"
        editAsrProfile = agent.asrProfile || "sensevoice-small"
        asrEndpointField.text = agent.asrEndpoint || ""
        asrModelField.text = agent.asrModel || ""
        asrKeyField.text = ""
        clearAsrKeyRequested = false
        maxEdgeField.text = String(agent.captureMaxEdge || 1280)
        jpegQualityField.text = String(agent.captureJpegQuality || 58)
    }

    function selectDialect(nextDialect) {
        const knownUrls = ["", "http://127.0.0.1:8000/v1", dialects.openai_realtime.url, dialects.gemini_live.url]
        const knownModels = ["", "your-vision-model", dialects.openai_realtime.model, dialects.gemini_live.model]
        editDialect = nextDialect
        const def = dialects[nextDialect] || dialects.deepseek
        if (knownUrls.indexOf(urlField.text.trim()) >= 0) {
            urlField.text = def.url
        }
        if (knownModels.indexOf(modelField.text.trim()) >= 0) {
            modelField.text = def.model
            if (def.model.length > 0 && editChannelModels.length === 0) {
                editChannelModels = [def.model]
            }
        }
    }

    function submitSave() {
        if (!agent) return
        const edgeText = maxEdgeField.text.trim()
        const qualText = jpegQualityField.text.trim()
        const edge = /^\d+$/.test(edgeText) ? parseInt(edgeText, 10) : -1
        const qual = /^\d+$/.test(qualText) ? parseInt(qualText, 10) : -1
        if (edge < 640 || edge > 3840 || qual < 30 || qual > 95) {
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

        const typedModel = modelField.text.trim()
        const mergedModels = editChannelModels.slice()
        if (typedModel.length > 0 && mergedModels.indexOf(typedModel) < 0) {
            mergedModels.push(typedModel)
        }
        const hasChannelDraft = (urlField.text.trim().length > 0 || mergedModels.length > 0
            || apiKeyField.text.trim().length > 0 || clearApiKeyRequested || editDialect !== "deepseek")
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
                true
            )
            if (String(assigned || "").length === 0) {
                return
            }
            editChannelId = String(assigned)
            editChannelModels = mergedModels
            modelField.text = ""
        }
        const activeFastId = String((panel.agent && panel.agent.fastProviderId) || editChannelId)
        const editingFastChannel = (editChannelId === activeFastId)
        const curFastModel = String((panel.agent && (panel.agent.fastModel || panel.agent.model)) || "")
        let effFastModel = curFastModel
        if (editingFastChannel) {
            if (curFastModel.length > 0 && mergedModels.indexOf(curFastModel) >= 0) {
                effFastModel = curFastModel
            } else if (typedModel.length > 0) {
                effFastModel = typedModel
            } else {
                effFastModel = mergedModels.length > 0 ? mergedModels[0] : ""
            }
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
        apiKeyField.text = ""
        asrKeyField.text = ""
        clearApiKeyRequested = false
        clearAsrKeyRequested = false
    }

    Component.onCompleted: syncFromBackend()

    Connections {
        target: panel.agent
        function onSettingsChanged() {
            if (!channelNameField.activeFocus && !urlField.activeFocus && !modelField.activeFocus && !apiKeyField.activeFocus) {
                if (!panel.agent.saving) {
                    panel.editAsrMode = panel.agent.asrMode || "local"
                    panel.editAsrProfile = panel.agent.asrProfile || "sensevoice-small"
                    if (panel.editChannelId.length > 0 && panel.agent.channels && panel.agent.channels.length > 0) {
                        let matched = null
                        for (let i = 0; i < panel.agent.channels.length; ++i) {
                            if (String(panel.agent.channels[i].id) === panel.editChannelId) {
                                matched = panel.agent.channels[i]
                                break
                            }
                        }
                        if (matched) {
                            panel.editDialect = String(matched.dialect || "deepseek")
                        } else {
                            panel.syncFromBackend()
                        }
                    } else if (!panel.agent.channels || panel.agent.channels.length === 0) {
                        panel.editDialect = panel.agent.dialect || "deepseek"
                    }
                }
            }
        }
    }

    component SectionLabel: Label {
        Layout.fillWidth: true
        color: panel.cMuted
        font.pixelSize: 12
        font.weight: Font.DemiBold
        Layout.topMargin: 4
    }

    component CardBox: Rectangle {
        objectName: "agentSettingsCard"
        Layout.fillWidth: true
        radius: 14
        color: panel.cSurface
        border.width: 1
        border.color: panel.cBorder
    }

    component SegmentedButton: Rectangle {
        property string labelText: ""
        property bool selected: false
        signal triggered()
        implicitHeight: 28
        implicitWidth: Math.max(76, lbl.implicitWidth + 22)
        radius: 14
        color: selected ? panel.cAccent : (mouse.containsMouse ? panel.cHover : "transparent")
        Label {
            id: lbl
            anchors.centerIn: parent
            text: parent.labelText
            color: parent.selected ? "#FFFFFF" : panel.cInk
            font.pixelSize: 12
            font.weight: parent.selected ? Font.DemiBold : Font.Normal
        }
        MouseArea {
            id: mouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: parent.triggered()
        }
    }

    component InputBox: TextField {
        Layout.fillWidth: true
        implicitHeight: 36
        font.pixelSize: 13
        color: panel.cInk
        selectionColor: panel.cAccent
        selectedTextColor: "#FFFFFF"
        placeholderTextColor: Qt.alpha(panel.cMuted, 0.72)
        leftPadding: 12
        rightPadding: 12
        selectByMouse: true
        background: Rectangle {
            radius: 9
            color: panel.cInputBg
            border.width: 1
            border.color: parent.activeFocus ? panel.cAccent : panel.cBorder
        }
    }

    component ActionSwitch: Switch {
        id: sw
        implicitWidth: 42
        implicitHeight: 24
        indicator: Rectangle {
            implicitWidth: 42
            implicitHeight: 24
            x: sw.leftPadding
            y: parent.height / 2 - height / 2
            radius: 12
            color: sw.checked ? panel.cAccent : panel.cInputBg
            border.width: 1
            border.color: sw.checked ? panel.cAccent : panel.cBorder
            Rectangle {
                x: sw.checked ? parent.width - width - 3 : 3
                anchors.verticalCenter: parent.verticalCenter
                width: 18; height: 18; radius: 9
                color: sw.checked ? "#FFFFFF" : panel.cMuted
                Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
            }
        }
    }

    component GhostBtn: Rectangle {
        property string labelText: ""
        signal triggered()
        implicitHeight: 32
        implicitWidth: gLbl.implicitWidth + 20
        radius: 8
        color: gMa.containsMouse ? panel.cHover : "transparent"
        border.width: 1
        border.color: panel.cBorder
        Label {
            id: gLbl
            anchors.centerIn: parent
            text: parent.labelText
            color: panel.cInk
            font.pixelSize: 12
        }
        MouseArea {
            id: gMa
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: parent.triggered()
        }
    }

    // Header + connection status
    RowLayout {
        Layout.fillWidth: true
        spacing: 10
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Label {
                text: qsTr("MiniSkydive 助手")
                color: panel.cInk
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }
            Label {
                text: qsTr("控制端配置 API 地址、模型与密钥（本机加密存储），连接后经 Playfast 加密通道安全下发至被控端原生 MiniSkydive 使用。")
                color: panel.cMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
        }
        Rectangle {
            radius: 12
            implicitHeight: 26
            implicitWidth: connRow.implicitWidth + 18
            color: panel.agent && panel.agent.hostAvailable ? Qt.alpha("#10B981", 0.14) : Qt.alpha("#F59E0B", 0.14)
            RowLayout {
                id: connRow
                anchors.centerIn: parent
                spacing: 6
                Rectangle {
                    implicitWidth: 7; implicitHeight: 7; radius: 4
                    color: panel.agent && panel.agent.hostAvailable ? "#10B981" : "#F59E0B"
                }
                Label {
                    text: panel.agent && panel.agent.hostAvailable ? qsTr("服务已连接") : qsTr("服务离线")
                    color: panel.agent && panel.agent.hostAvailable ? "#10B981" : "#D97706"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }
            }
        }
    }

    // 0. Local on-demand AI data packs (AI Core + Offline Voice Pack) with source selection
    SectionLabel {
        text: qsTr("本机 AI 运行时数据包（按需下载）")
        visible: Boolean(panel.pkgs && panel.pkgs.supported)
    }
    CardBox {
        objectName: "agentPackagesCard"
        visible: Boolean(panel.pkgs && panel.pkgs.supported)
        implicitHeight: pkgCol.implicitHeight + 24

        ColumnLayout {
            id: pkgCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 12

            // Source selector
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Label {
                        text: qsTr("下载源")
                        color: panel.cInk
                        font.pixelSize: 13
                        font.weight: Font.Medium
                    }
                    Label {
                        Layout.fillWidth: true
                        text: panel.pkgs ? panel.pkgs.effectiveSourceUrl : ""
                        color: panel.cMuted
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                    }
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: panel.pkgs ? panel.pkgs.sourcePresets : []
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool selected: Boolean(panel.pkgs && panel.pkgs.sourceId === modelData.id)
                            objectName: "pkgSource-" + modelData.id
                            implicitHeight: 28
                            implicitWidth: srcLbl.implicitWidth + 18
                            radius: 14
                            color: selected ? Qt.alpha(panel.cAccent, panel.isDark ? 0.24 : 0.14) : panel.cInputBg
                            border.width: 1
                            border.color: selected ? panel.cAccent : panel.cBorder
                            Label {
                                id: srcLbl
                                anchors.centerIn: parent
                                text: modelData.label
                                color: selected ? panel.cAccent : panel.cInk
                                font.pixelSize: 12
                                font.weight: selected ? Font.DemiBold : Font.Normal
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (!panel.pkgs) return
                                    const custom = customSourceInput ? customSourceInput.text : panel.pkgs.customSourceUrl
                                    panel.pkgs.setDownloadSource(modelData.id, custom)
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: Boolean(panel.pkgs && panel.pkgs.sourceId === "custom")

                    TextField {
                        id: customSourceInput
                        objectName: "pkgCustomSourceInput"
                        Layout.fillWidth: true
                        implicitHeight: 34
                        font.pixelSize: 12
                        color: panel.cInk
                        placeholderTextColor: panel.cMuted
                        placeholderText: qsTr("https://mirror.example.com/playfast/releases/latest/")
                        text: panel.pkgs ? panel.pkgs.customSourceUrl : ""
                        background: Rectangle {
                            radius: 8
                            color: panel.cInputBg
                            border.width: 1
                            border.color: customSourceInput.activeFocus ? panel.cAccent : panel.cBorder
                        }
                        onEditingFinished: {
                            if (panel.pkgs) panel.pkgs.setDownloadSource("custom", text)
                        }
                    }

                    GhostBtn {
                        objectName: "pkgSaveCustomSourceBtn"
                        labelText: qsTr("应用源")
                        onTriggered: {
                            if (panel.pkgs) panel.pkgs.setDownloadSource("custom", customSourceInput.text)
                        }
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: panel.cBorder }

            // AI Core row
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        RowLayout {
                            spacing: 8
                            Label {
                                text: qsTr("AI Core 数据包")
                                color: panel.cInk
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                radius: 9
                                implicitHeight: 20
                                implicitWidth: aiStateLbl.implicitWidth + 14
                                color: (panel.pkgs && panel.pkgs.aiCoreInstalled)
                                    ? Qt.alpha("#10B981", 0.16) : Qt.alpha("#F59E0B", 0.14)
                                Label {
                                    id: aiStateLbl
                                    objectName: "pkgAiCoreState"
                                    anchors.centerIn: parent
                                    text: (panel.pkgs && panel.pkgs.aiCoreInstalled)
                                        ? qsTr("已安装 (%1)").arg(panel.pkgs.aiCoreVersion)
                                        : qsTr("未安装")
                                    color: (panel.pkgs && panel.pkgs.aiCoreInstalled) ? "#10B981" : "#D97706"
                                    font.pixelSize: 11
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("被控端执行 AI 看屏与自动化操作所需的 Python 运行时与核心依赖（不含离线语音）。")
                            color: panel.cMuted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                        }
                    }

                    GhostBtn {
                        objectName: "pkgAiCoreRemoveBtn"
                        visible: Boolean(panel.pkgs && panel.pkgs.aiCoreInstalled && !panel.pkgs.aiCoreBusy)
                        labelText: qsTr("移除")
                        onTriggered: if (panel.pkgs) panel.pkgs.removePackage("ai-core")
                    }

                    GhostBtn {
                        objectName: "pkgAiCoreActionBtn"
                        labelText: (panel.pkgs && panel.pkgs.aiCoreBusy)
                            ? qsTr("取消")
                            : ((panel.pkgs && panel.pkgs.aiCoreInstalled) ? qsTr("重新下载") : qsTr("下载安装"))
                        onTriggered: {
                            if (!panel.pkgs) return
                            if (panel.pkgs.aiCoreBusy) panel.pkgs.cancelDownload("ai-core")
                            else panel.pkgs.installPackage("ai-core")
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 5
                    radius: 3
                    visible: Boolean(panel.pkgs && panel.pkgs.aiCoreBusy)
                    color: panel.cInputBg
                    Rectangle {
                        height: parent.height
                        radius: 3
                        width: Math.max(8, parent.width * (panel.pkgs ? panel.pkgs.aiCoreProgress : 0))
                        color: panel.cAccent
                    }
                }
                Label {
                    objectName: "pkgAiCoreStatus"
                    Layout.fillWidth: true
                    visible: Boolean(panel.pkgs && panel.pkgs.aiCoreStatus.length > 0)
                    text: panel.pkgs ? panel.pkgs.aiCoreStatus : ""
                    color: (text.indexOf("失败") >= 0 || text.indexOf("取消") >= 0) ? panel.cWarning : panel.cMuted
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: panel.cBorder }

            // Offline Voice Pack row
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        RowLayout {
                            spacing: 8
                            Label {
                                text: qsTr("离线语音包")
                                color: panel.cInk
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                radius: 9
                                implicitHeight: 20
                                implicitWidth: vpStateLbl.implicitWidth + 14
                                color: (panel.pkgs && panel.pkgs.voicePackInstalled)
                                    ? Qt.alpha("#10B981", 0.16) : Qt.alpha("#6B7280", 0.16)
                                Label {
                                    id: vpStateLbl
                                    objectName: "pkgVoicePackState"
                                    anchors.centerIn: parent
                                    text: (panel.pkgs && panel.pkgs.voicePackInstalled)
                                        ? qsTr("已安装 (%1)").arg(panel.pkgs.voicePackVersion)
                                        : qsTr("未安装")
                                    color: (panel.pkgs && panel.pkgs.voicePackInstalled) ? "#10B981" : panel.cMuted
                                    font.pixelSize: 11
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Sherpa-ONNX 推理引擎 + SenseVoice 离线语音模型（需配合 AI Core 使用，无需云端语音 API）。")
                            color: panel.cMuted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                        }
                    }

                    GhostBtn {
                        objectName: "pkgVoicePackRemoveBtn"
                        visible: Boolean(panel.pkgs && panel.pkgs.voicePackInstalled && !panel.pkgs.voicePackBusy)
                        labelText: qsTr("移除")
                        onTriggered: if (panel.pkgs) panel.pkgs.removePackage("voice-pack")
                    }

                    GhostBtn {
                        objectName: "pkgVoicePackActionBtn"
                        labelText: (panel.pkgs && panel.pkgs.voicePackBusy)
                            ? qsTr("取消")
                            : ((panel.pkgs && panel.pkgs.voicePackInstalled) ? qsTr("重新下载") : qsTr("下载安装"))
                        onTriggered: {
                            if (!panel.pkgs) return
                            if (panel.pkgs.voicePackBusy) panel.pkgs.cancelDownload("voice-pack")
                            else panel.pkgs.installPackage("voice-pack")
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 5
                    radius: 3
                    visible: Boolean(panel.pkgs && panel.pkgs.voicePackBusy)
                    color: panel.cInputBg
                    Rectangle {
                        height: parent.height
                        radius: 3
                        width: Math.max(8, parent.width * (panel.pkgs ? panel.pkgs.voicePackProgress : 0))
                        color: panel.cAccent
                    }
                }
                Label {
                    objectName: "pkgVoicePackStatus"
                    Layout.fillWidth: true
                    visible: Boolean(panel.pkgs && panel.pkgs.voicePackStatus.length > 0)
                    text: panel.pkgs ? panel.pkgs.voicePackStatus : ""
                    color: (text.indexOf("失败") >= 0 || text.indexOf("取消") >= 0) ? panel.cWarning : panel.cMuted
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: panel.pkgs && panel.pkgs.packagesDir.length
                    ? qsTr("数据目录：%1（主程序升级时自动保留，无需重下）").arg(panel.pkgs.packagesDir)
                    : ""
                visible: text.length > 0
                color: panel.cMuted
                font.pixelSize: 11
                elide: Text.ElideMiddle
            }
        }
    }

    // 1A. DSH-style Provider Channels & Model Pool
    SectionLabel { text: qsTr("模型渠道与模型库") }
    CardBox {
        implicitHeight: llmCol.implicitHeight + 24
        ColumnLayout {
            id: llmCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            // Saved provider channel tabs + "+ 新增渠道"
            Flow {
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: (panel.agent && panel.agent.channels) ? panel.agent.channels : []
                    delegate: Rectangle {
                        required property var modelData
                        readonly property bool activeTab: panel.editChannelId === String(modelData.id)
                        objectName: "agentChannelTab-" + String(modelData.id)
                        implicitHeight: 28
                        implicitWidth: chTabLbl.implicitWidth + 20
                        radius: 14
                        color: activeTab ? Qt.alpha(panel.cAccent, panel.isDark ? 0.24 : 0.14) : panel.cInputBg
                        border.width: 1
                        border.color: activeTab ? panel.cAccent : panel.cBorder
                        Label {
                            id: chTabLbl
                            anchors.centerIn: parent
                            text: String(modelData.name || modelData.id) + " (" + ((modelData.models && modelData.models.length) ? modelData.models.length : 0) + ")"
                            color: activeTab ? panel.cAccent : panel.cInk
                            font.pixelSize: 12
                            font.weight: activeTab ? Font.DemiBold : Font.Normal
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.loadChannelIntoEditor(modelData)
                        }
                    }
                }
                GhostBtn {
                    objectName: "agentAddChannelBtn"
                    implicitHeight: 28
                    labelText: qsTr("+ 新增渠道")
                    onTriggered: panel.startNewChannelDraft()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("渠道名称"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: channelNameField
                    objectName: "agentChannelNameField"
                    text: panel.editChannelName
                    placeholderText: qsTr("例如：OpenRouter / 硅基流动 / 本机 vLLM")
                    onTextChanged: panel.editChannelName = text
                }
                GhostBtn {
                    objectName: "agentDeleteChannelBtn"
                    visible: Boolean(panel.agent && panel.agent.channels && panel.agent.channels.length > 1 && panel.editChannelId.length > 0)
                    labelText: qsTr("删除渠道")
                    onTriggered: {
                        if (!panel.agent || typeof panel.agent.removeProviderChannel !== "function") return
                        const delId = panel.editChannelId
                        panel.editChannelId = ""
                        panel.agent.removeProviderChannel(delId)
                        panel.syncFromBackend()
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("协议"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: protoRow.implicitWidth + 6
                    RowLayout {
                        id: protoRow
                        anchors.centerIn: parent
                        spacing: 2
                        SegmentedButton {
                            labelText: "HTTP VLM"
                            selected: panel.editDialect === "deepseek"
                            onTriggered: panel.selectDialect("deepseek")
                        }
                        SegmentedButton {
                            labelText: "OpenAI Realtime"
                            selected: panel.editDialect === "openai_realtime"
                            onTriggered: panel.selectDialect("openai_realtime")
                        }
                        SegmentedButton {
                            labelText: "Gemini Live"
                            selected: panel.editDialect === "gemini_live"
                            onTriggered: panel.selectDialect("gemini_live")
                        }
                    }
                }
                Item { Layout.fillWidth: true }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("接口地址"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: urlField
                    objectName: "agentEndpointField"
                    placeholderText: panel.editDialect === "deepseek" ? "https://api.example.com/v1" : "wss://..."
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("API 密钥"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: apiKeyField
                    objectName: "agentKeyField"
                    echoMode: TextInput.Password
                    placeholderText: (panel.currentChannelHasSavedKey() && !panel.clearApiKeyRequested)
                        ? qsTr("该渠道已保存密钥，留空保留原密钥")
                        : qsTr("输入该渠道 API 密钥（本机加密存储）")
                    onTextChanged: if (text.length > 0) panel.clearApiKeyRequested = false
                }
                GhostBtn {
                    visible: Boolean(panel.currentChannelHasSavedKey() && !panel.clearApiKeyRequested)
                    labelText: qsTr("清除")
                    onTriggered: {
                        panel.clearApiKeyRequested = true
                        apiKeyField.text = ""
                    }
                }
            }

            // Dual-support model list: manual add + `/models` fetch & toggle
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("启用模型"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: modelField
                    objectName: "agentModelField"
                    placeholderText: qsTr("输入模型 ID（回车或点添加加入该渠道模型池）")
                    onAccepted: {
                        panel.addModelToDraft(text)
                        text = ""
                    }
                }
                GhostBtn {
                    objectName: "agentAddModelBtn"
                    labelText: qsTr("添加模型")
                    onTriggered: {
                        panel.addModelToDraft(modelField.text)
                        modelField.text = ""
                    }
                }
                GhostBtn {
                    objectName: "agentFetchModelsBtn"
                    visible: panel.editDialect === "deepseek"
                    labelText: (panel.agent && panel.agent.fetchingModels) ? qsTr("拉取中…") : qsTr("拉取模型")
                    onTriggered: {
                        if (panel.agent && typeof panel.agent.fetchProviderModels === "function" && !panel.agent.fetchingModels) {
                            panel.agent.fetchProviderModels(panel.editChannelId, urlField.text, apiKeyField.text, panel.clearApiKeyRequested)
                        }
                    }
                }
            }

            Flow {
                Layout.fillWidth: true
                Layout.leftMargin: 96
                spacing: 6
                visible: panel.editChannelModels.length > 0
                Repeater {
                    model: panel.editChannelModels
                    delegate: Rectangle {
                        required property var modelData
                        implicitHeight: 26
                        implicitWidth: chipRow.implicitWidth + 16
                        radius: 13
                        color: Qt.alpha(panel.cAccent, panel.isDark ? 0.20 : 0.12)
                        border.width: 1
                        border.color: panel.cAccent
                        RowLayout {
                            id: chipRow
                            anchors.centerIn: parent
                            spacing: 6
                            Label {
                                text: String(modelData)
                                color: panel.cInk
                                font.pixelSize: 12
                            }
                            Label {
                                text: "✕"
                                color: panel.cMuted
                                font.pixelSize: 11
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.toggleModelInDraft(modelData)
                                }
                            }
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                Layout.leftMargin: 96
                visible: Boolean(panel.agent && panel.agent.modelsFetchStatus && String(panel.agent.modelsFetchStatus).length > 0)
                text: panel.agent && panel.agent.modelsFetchStatus ? String(panel.agent.modelsFetchStatus) : ""
                color: (panel.agent && panel.agent.modelsFetchOk) ? panel.cSuccess : panel.cWarning
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            Flow {
                Layout.fillWidth: true
                Layout.leftMargin: 96
                spacing: 6
                visible: Boolean(panel.agent && panel.agent.fetchedModels && panel.agent.fetchedModels.length > 0)
                Repeater {
                    model: (panel.agent && panel.agent.fetchedModels) ? panel.agent.fetchedModels.slice(0, 48) : []
                    delegate: Rectangle {
                        required property var modelData
                        readonly property bool checkedModel: panel.editChannelModels.indexOf(String(modelData)) >= 0
                        implicitHeight: 25
                        implicitWidth: fmLbl.implicitWidth + 16
                        radius: 12
                        color: checkedModel ? Qt.alpha(panel.cSuccess, 0.20) : panel.cInputBg
                        border.width: 1
                        border.color: checkedModel ? panel.cSuccess : panel.cBorder
                        Label {
                            id: fmLbl
                            anchors.centerIn: parent
                            text: (checkedModel ? "✓ " : "+ ") + String(modelData)
                            color: checkedModel ? panel.cSuccess : panel.cInk
                            font.pixelSize: 11
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.toggleModelInDraft(modelData)
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                GhostBtn {
                    objectName: "agentSaveChannelBtn"
                    labelText: qsTr("保存当前渠道")
                    onTriggered: panel.saveCurrentChannelDraft()
                }
            }
        }
    }

    // 1B. Fast / Slow Dual-Brain Role Assignment (auto-collapses Slow Brain when Realtime/Live is active)
    SectionLabel { text: qsTr("快慢双脑角色分配") }
    CardBox {
        objectName: "agentDualBrainCard"
        implicitHeight: brainCol.implicitHeight + 24
        ColumnLayout {
            id: brainCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                Label {
                    text: qsTr("⚡ 快脑（高频执行 / 主模型）")
                    color: panel.cInk
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
                Label {
                    visible: !panel.agent || !panel.agent.fastModelPool || panel.agent.fastModelPool.length === 0
                    text: qsTr("请先在上方渠道中添加并保存至少一个可用模型。")
                    color: panel.cMuted
                    font.pixelSize: 12
                }
                Flow {
                    objectName: "agentFastBrainSelector"
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: (panel.agent && panel.agent.fastModelPool) ? panel.agent.fastModelPool : []
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool picked: Boolean(
                                panel.agent &&
                                String(panel.agent.fastProviderId) === String(modelData.providerId) &&
                                String(panel.agent.fastModel) === String(modelData.model)
                            )
                            objectName: "fastPoolItem-" + String(modelData.key)
                            implicitHeight: 28
                            implicitWidth: fbLbl.implicitWidth + 20
                            radius: 14
                            color: picked ? panel.cAccent : panel.cInputBg
                            border.width: 1
                            border.color: picked ? panel.cAccent : panel.cBorder
                            Label {
                                id: fbLbl
                                anchors.centerIn: parent
                                text: String(modelData.label) + (modelData.isRealtime ? (" · " + String(modelData.badge)) : "")
                                color: picked ? "#FFFFFF" : panel.cInk
                                font.pixelSize: 12
                                font.weight: picked ? Font.DemiBold : Font.Normal
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (panel.agent && typeof panel.agent.selectFastBrain === "function") {
                                        panel.agent.selectFastBrain(String(modelData.providerId), String(modelData.model))
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "agentRealtimeSingleBrainHint"
                visible: panel.activeFastIsRealtime
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("当前主模型为全双工实时语音流（单脑端到端直连，自动收起慢脑规划配置）。")
                color: panel.cMuted
                font.pixelSize: 12
            }

            ColumnLayout {
                id: slowBrainSection
                objectName: "agentSlowBrainSection"
                visible: !panel.activeFastIsRealtime
                Layout.fillWidth: true
                spacing: 8

                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: panel.cBorder }

                Label {
                    text: qsTr("🧠 慢脑（规划、质检与纠偏模型）")
                    color: panel.cInk
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }

                Flow {
                    objectName: "agentSlowBrainSelector"
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: (panel.agent && panel.agent.slowModelPool) ? panel.agent.slowModelPool : []
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool picked: {
                                if (!panel.agent) return String(modelData.mode) === "follow_fast"
                                const curMode = String(panel.agent.slowMode || "follow_fast")
                                if (String(modelData.mode) === "follow_fast") return curMode !== "custom"
                                return curMode === "custom" &&
                                    String(panel.agent.slowProviderId) === String(modelData.providerId) &&
                                    String(panel.agent.slowModel) === String(modelData.model)
                            }
                            objectName: "slowPoolItem-" + String(modelData.key)
                            implicitHeight: 28
                            implicitWidth: sbLbl.implicitWidth + 20
                            radius: 14
                            color: picked ? Qt.alpha(panel.cAccent, panel.isDark ? 0.28 : 0.16) : panel.cInputBg
                            border.width: 1
                            border.color: picked ? panel.cAccent : panel.cBorder
                            Label {
                                id: sbLbl
                                anchors.centerIn: parent
                                text: String(modelData.label)
                                color: picked ? panel.cAccent : panel.cInk
                                font.pixelSize: 12
                                font.weight: picked ? Font.DemiBold : Font.Normal
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (panel.agent && typeof panel.agent.selectSlowBrain === "function") {
                                        panel.agent.selectSlowBrain(
                                            String(modelData.mode),
                                            String(modelData.providerId || ""),
                                            String(modelData.model || ""),
                                            String(panel.agent.slowReasoningEffort || "low")
                                        )
                                    }
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    objectName: "agentSlowEffortRow"
                    Layout.fillWidth: true
                    spacing: 8
                    Label { text: qsTr("慢脑思考档位"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                    Rectangle {
                        radius: 16
                        color: panel.cInputBg
                        border.width: 1
                        border.color: panel.cBorder
                        implicitHeight: 30
                        implicitWidth: effRow.implicitWidth + 6
                        RowLayout {
                            id: effRow
                            anchors.centerIn: parent
                            spacing: 2
                            Repeater {
                                model: [
                                    { id: "low", label: qsTr("低（默认）") },
                                    { id: "medium", label: qsTr("中") },
                                    { id: "high", label: qsTr("高") },
                                    { id: "disabled", label: qsTr("关闭") }
                                ]
                                SegmentedButton {
                                    labelText: modelData.label
                                    selected: String((panel.agent && panel.agent.slowReasoningEffort) || "low") === modelData.id
                                    onTriggered: {
                                        if (panel.agent && typeof panel.agent.setSlowReasoningEffort === "function") {
                                            panel.agent.setSlowReasoningEffort(modelData.id)
                                        }
                                    }
                                }
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }
    }

    // 2. Speech recognition (ASR)
    SectionLabel { text: qsTr("语音识别") }
    CardBox {
        implicitHeight: asrCol.implicitHeight + 24
        ColumnLayout {
            id: asrCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("识别引擎"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: asrModeRow.implicitWidth + 6
                    RowLayout {
                        id: asrModeRow
                        anchors.centerIn: parent
                        spacing: 2
                        SegmentedButton {
                            labelText: qsTr("本地识别")
                            selected: panel.editAsrMode === "local"
                            onTriggered: panel.editAsrMode = "local"
                        }
                        SegmentedButton {
                            labelText: qsTr("远程接口")
                            selected: panel.editAsrMode === "http"
                            onTriggered: panel.editAsrMode = "http"
                        }
                    }
                }
                Item { Layout.fillWidth: true }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: panel.editAsrMode === "local"
                Label { text: qsTr("本地语音模型"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: asrProfRow.implicitWidth + 6
                    RowLayout {
                        id: asrProfRow
                        anchors.centerIn: parent
                        spacing: 2
                        SegmentedButton {
                            labelText: "SenseVoice"
                            selected: panel.editAsrProfile === "sensevoice-small"
                            onTriggered: panel.editAsrProfile = "sensevoice-small"
                        }
                        SegmentedButton {
                            labelText: "Paraformer"
                            selected: panel.editAsrProfile === "paraformer-zh"
                            onTriggered: panel.editAsrProfile = "paraformer-zh"
                        }
                        SegmentedButton {
                            labelText: "Whisper"
                            selected: panel.editAsrProfile === "whisper-small"
                            onTriggered: panel.editAsrProfile = "whisper-small"
                        }
                    }
                }
                Item { Layout.fillWidth: true }
            }

            Label {
                visible: panel.editAsrMode === "local"
                text: qsTr("在被控端本机离线识别语音，无需密钥。")
                color: panel.cMuted
                font.pixelSize: 12
            }

            RowLayout {
                Layout.fillWidth: true
                visible: panel.editAsrMode === "http"
                Label { text: qsTr("ASR 接口地址"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox { id: asrEndpointField; placeholderText: "https://..." }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: panel.editAsrMode === "http"
                Label { text: qsTr("ASR 模型"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox { id: asrModelField; placeholderText: "whisper-1" }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: panel.editAsrMode === "http"
                Label { text: qsTr("语音密钥"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: asrKeyField
                    echoMode: TextInput.Password
                    placeholderText: (panel.agent && panel.agent.hasAsrApiKey && !panel.clearAsrKeyRequested)
                        ? qsTr("已保存，留空可保留原密钥")
                        : qsTr("输入密钥")
                    onTextChanged: if (text.length > 0) panel.clearAsrKeyRequested = false
                }
                GhostBtn {
                    visible: Boolean(panel.agent && panel.agent.hasAsrApiKey && !panel.clearAsrKeyRequested)
                    labelText: qsTr("清除")
                    onTriggered: {
                        panel.clearAsrKeyRequested = true
                        asrKeyField.text = ""
                    }
                }
            }
        }
    }

    // 3. Screen capture
    SectionLabel { text: qsTr("屏幕采集") }
    CardBox {
        implicitHeight: capRow.implicitHeight + 24
        RowLayout {
            id: capRow
            anchors.fill: parent
            anchors.margins: 12
            spacing: 16
            RowLayout {
                spacing: 8
                Label { text: qsTr("最长边"); color: panel.cInk; font.pixelSize: 13 }
                InputBox { id: maxEdgeField; Layout.preferredWidth: 84; Layout.fillWidth: false; horizontalAlignment: Text.AlignRight }
                Label { text: "px"; color: panel.cMuted; font.pixelSize: 12 }
            }
            RowLayout {
                spacing: 8
                Label { text: qsTr("JPEG 质量"); color: panel.cInk; font.pixelSize: 13 }
                InputBox { id: jpegQualityField; Layout.preferredWidth: 72; Layout.fillWidth: false; horizontalAlignment: Text.AlignRight }
                Label { text: "%"; color: panel.cMuted; font.pixelSize: 12 }
            }
            Item { Layout.fillWidth: true }
        }
    }

    // Save bar
    RowLayout {
        Layout.fillWidth: true
        spacing: 10
        Label {
            Layout.fillWidth: true
            text: panel.agent ? panel.agent.saveNotice : ""
            color: (panel.agent && panel.agent.saveNoticeOk) ? "#10B981" : "#D97706"
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Rectangle {
            objectName: "agentSaveButton"
            readonly property bool canClick: !(panel.agent && panel.agent.saving)
            implicitHeight: 36
            implicitWidth: Math.max(108, saveLbl.implicitWidth + 32)
            radius: 10
            opacity: canClick ? 1.0 : 0.6
            color: saveMa.pressed ? Qt.darker(panel.cAccent, 1.12)
                 : (saveMa.containsMouse ? Qt.lighter(panel.cAccent, 1.08) : panel.cAccent)
            Label {
                id: saveLbl
                anchors.centerIn: parent
                text: (panel.agent && panel.agent.saving) ? qsTr("正在应用…") : qsTr("保存并应用")
                color: "#FFFFFF"
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            MouseArea {
                id: saveMa
                anchors.fill: parent
                enabled: parent.canClick
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: panel.submitSave()
            }
        }
    }

    // 4. Target & Behavior (immediate toggles matching upstream General tab)
    SectionLabel { text: qsTr("设备与行为") }
    CardBox {
        implicitHeight: behCol.implicitHeight + 24
        ColumnLayout {
            id: behCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("控制目标"); color: panel.cInk; font.pixelSize: 13 }
                Item { Layout.fillWidth: true }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: tgtRow.implicitWidth + 6
                    RowLayout {
                        id: tgtRow
                        anchors.centerIn: parent
                        spacing: 2
                        SegmentedButton {
                            labelText: "Windows"
                            selected: !panel.agent || panel.agent.deviceTarget === "windows"
                            onTriggered: if (panel.agent) panel.agent.setDeviceTarget("windows")
                        }
                        SegmentedButton {
                            labelText: "Android (ADB)"
                            selected: Boolean(panel.agent && panel.agent.deviceTarget === "android")
                            onTriggered: if (panel.agent) panel.agent.setDeviceTarget("android")
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: !panel.agent || panel.agent.deviceTarget === "windows"
                Label { text: qsTr("工作显示器"); color: panel.cInk; font.pixelSize: 13 }
                Item { Layout.fillWidth: true }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: dispRow.implicitWidth + 6
                    RowLayout {
                        id: dispRow
                        anchors.centerIn: parent
                        spacing: 2
                        SegmentedButton {
                            labelText: qsTr("自动")
                            selected: !panel.agent || panel.agent.displayTarget === "auto"
                            onTriggered: if (panel.agent) panel.agent.setDisplayTarget("auto")
                        }
                        Repeater {
                            model: panel.agent ? panel.agent.remoteDisplays.slice(0, 4) : []
                            SegmentedButton {
                                labelText: "#" + modelData.id
                                selected: Boolean(panel.agent && panel.agent.displayTarget === String(modelData.id))
                                onTriggered: if (panel.agent) panel.agent.setDisplayTarget(String(modelData.id))
                            }
                        }
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: panel.cBorder }

            RowLayout {
                Layout.fillWidth: true
                ColumnLayout {
                    spacing: 2
                    Label { text: qsTr("单次任务步数上限"); color: panel.cInk; font.pixelSize: 13 }
                    Label { text: qsTr("单次指令最大执行步数；目标模式下到达上限会自动续跑下一轮"); color: panel.cMuted; font.pixelSize: 11 }
                }
                Item { Layout.fillWidth: true }
                Rectangle {
                    radius: 16
                    color: panel.cInputBg
                    border.width: 1
                    border.color: panel.cBorder
                    implicitHeight: 32
                    implicitWidth: stepBudgetRow.implicitWidth + 6
                    RowLayout {
                        id: stepBudgetRow
                        anchors.centerIn: parent
                        spacing: 2
                        Repeater {
                            model: [36, 160, 300]
                            SegmentedButton {
                                labelText: String(modelData)
                                selected: Boolean((panel.agent ? panel.agent.maxStepsPerTask : 160) === modelData)
                                onTriggered: {
                                    if (customStepsField.activeFocus) {
                                        customStepsField.focus = false
                                    }
                                    if (panel.agent && typeof panel.agent.setMaxStepsPerTask === "function") {
                                        panel.agent.setMaxStepsPerTask(modelData)
                                    }
                                }
                            }
                        }
                    }
                }
                InputBox {
                    id: customStepsField
                    objectName: "agentMaxStepsInput"
                    Layout.fillWidth: false
                    Layout.preferredWidth: 72
                    placeholderText: "160"
                    Binding {
                        target: customStepsField
                        property: "text"
                        value: String((panel.agent && panel.agent.maxStepsPerTask !== undefined) ? panel.agent.maxStepsPerTask : 160)
                        when: !customStepsField.activeFocus
                        restoreMode: Binding.RestoreBindingOrValue
                    }
                    onEditingFinished: {
                        const n = parseInt(text.trim(), 10)
                        if (!isNaN(n) && panel.agent && typeof panel.agent.setMaxStepsPerTask === "function") {
                            panel.agent.setMaxStepsPerTask(n)
                        }
                        focus = false
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                ColumnLayout {
                    spacing: 2
                    Label { text: qsTr("被控端物理 Esc 急停"); color: panel.cInk; font.pixelSize: 13 }
                    Label { text: qsTr("默认关闭，避免远控游戏按 Esc 开关菜单时误停 AI（控制端 Esc 仍可随时停止）"); color: panel.cMuted; font.pixelSize: 11 }
                }
                Item { Layout.fillWidth: true }
                ActionSwitch {
                    objectName: "agentRemoteEscSwitch"
                    checked: (panel.agent && panel.agent.remoteEscStop !== undefined) ? panel.agent.remoteEscStop : false
                    onToggled: if (panel.agent && typeof panel.agent.setRemoteEscStop === "function") panel.agent.setRemoteEscStop(checked)
                }
            }

            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: panel.cBorder }

            RowLayout {
                Layout.fillWidth: true
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label {
                        text: qsTr("持久经验手册 (Playbook)") +
                            ((panel.agent && panel.agent.playbookCount > 0) ? qsTr(" · 已存 %1 条").arg(panel.agent.playbookCount) : "")
                        color: panel.cInk
                        font.pixelSize: 13
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("在运行端记录跨会话软件/网页避坑经验（仅在踩坑翻盘后由慢脑提炼或听从“记住：…”口令，按需唤醒，连续失灵自动淘汰）")
                        color: panel.cMuted
                        font.pixelSize: 11
                    }
                }
                GhostBtn {
                    objectName: "agentPlaybookClearBtn"
                    labelText: qsTr("清空经验")
                    onTriggered: if (panel.agent && typeof panel.agent.clearPlaybook === "function") panel.agent.clearPlaybook()
                }
                ActionSwitch {
                    objectName: "agentPlaybookSwitch"
                    checked: (panel.agent && panel.agent.playbookEnabled !== undefined) ? panel.agent.playbookEnabled : true
                    onToggled: if (panel.agent && typeof panel.agent.setPlaybookEnabled === "function") panel.agent.setPlaybookEnabled(checked)
                }
            }

            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: panel.cBorder }

            RowLayout {
                Layout.fillWidth: true
                visible: Boolean(panel.backend && panel.backend.agentSupported)
                ColumnLayout {
                    spacing: 2
                    Label { text: qsTr("启用全局 AI 悬浮条（本机 / 远端自动切换）"); color: panel.cInk; font.pixelSize: 13 }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("默认关闭；可按 %1 随时开关并持久化记住状态。未连远端或最小化远控窗口时操控本机（受自我保护不会触碰 Playfast），连接远端后自动切换为远端 AI。")
                            .arg(panel.backend && panel.backend.agentHotkeyLabel ? panel.backend.agentHotkeyLabel : "Ctrl+Alt+Space")
                        color: panel.cMuted
                        font.pixelSize: 11
                    }
                }
                Item { Layout.fillWidth: true }
                ActionSwitch {
                    objectName: "agentBarEnabledSwitch"
                    checked: Boolean(panel.backend && panel.backend.agentBarEnabled)
                    onToggled: if (panel.backend && typeof panel.backend.setAgentBarEnabled === "function") panel.backend.setAgentBarEnabled(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("显示虚拟 AI 光标"); color: panel.cInk; font.pixelSize: 13 }
                Item { Layout.fillWidth: true }
                ActionSwitch {
                    checked: panel.agent ? panel.agent.virtualCursor : true
                    onToggled: if (panel.agent) panel.agent.setVirtualCursor(checked)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("将简短回复与语音转写显示为字幕"); color: panel.cInk; font.pixelSize: 13 }
                Item { Layout.fillWidth: true }
                ActionSwitch {
                    checked: panel.agent ? panel.agent.routeRepliesToCaptions : true
                    onToggled: if (panel.agent) panel.agent.setRouteRepliesToCaptions(checked)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("朗读回复 (TTS)"); color: panel.cInk; font.pixelSize: 13 }
                Item { Layout.fillWidth: true }
                ActionSwitch {
                    checked: panel.agent ? panel.agent.ttsEnabled : false
                    onToggled: if (panel.agent) panel.agent.setTtsEnabled(checked)
                }
            }
        }
    }

    // 5. Shortcuts (matching upstream Shortcuts tab)
    SectionLabel { text: qsTr("快捷键") }
    CardBox {
        implicitHeight: hkCol.implicitHeight + 20
        ColumnLayout {
            id: hkCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8
            Repeater {
                model: [
                    { label: qsTr("全局开关 AI 悬浮条（记忆状态）"), key: "Ctrl + Alt + Space" },
                    { label: qsTr("远控会话内开关悬浮条"), key: "Ctrl + Alt + A" },
                    { label: qsTr("发送文字指令"), key: "Enter" },
                    { label: qsTr("开启 / 暂停实时语音"), key: "Ctrl + Space" },
                    { label: qsTr("停止当前任务"), key: "Esc" },
                    { label: qsTr("暂停实时监听"), key: "Esc × 2" },
                    { label: qsTr("打开设置"), key: "Ctrl + ," }
                ]
                RowLayout {
                    Layout.fillWidth: true
                    Label { text: modelData.label; color: panel.cInk; font.pixelSize: 12 }
                    Item { Layout.fillWidth: true }
                    Rectangle {
                        radius: 6
                        color: panel.cInputBg
                        border.width: 1
                        border.color: panel.cBorder
                        implicitHeight: 24
                        implicitWidth: kLbl.implicitWidth + 16
                        Label {
                            id: kLbl
                            anchors.centerIn: parent
                            text: modelData.key
                            color: panel.cInk
                            font.family: "Cascadia Mono, Consolas, monospace"
                            font.pixelSize: 11
                        }
                    }
                }
            }
        }
    }
}
