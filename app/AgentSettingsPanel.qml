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

    property string editDialect: "deepseek"
    property string editAsrMode: "local"
    property string editAsrProfile: "sensevoice-small"
    property bool clearApiKeyRequested: false
    property bool clearAsrKeyRequested: false

    function syncFromBackend() {
        if (!agent) return
        editDialect = agent.dialect || "deepseek"
        urlField.text = agent.url || ""
        modelField.text = agent.model || ""
        apiKeyField.text = ""
        clearApiKeyRequested = false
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
        }
    }

    function submitSave() {
        if (!agent) return
        const edge = parseInt(maxEdgeField.text.trim(), 10)
        const qual = parseInt(jpegQualityField.text.trim(), 10)
        agent.saveConfig(
            editDialect,
            urlField.text,
            modelField.text,
            apiKeyField.text,
            clearApiKeyRequested,
            editAsrMode,
            editAsrProfile,
            asrEndpointField.text,
            asrModelField.text,
            asrKeyField.text,
            clearAsrKeyRequested,
            isNaN(edge) ? -1 : edge,
            isNaN(qual) ? -1 : qual,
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
            if (!urlField.activeFocus && !modelField.activeFocus && !apiKeyField.activeFocus) {
                if (!panel.agent.saving) {
                    panel.editDialect = panel.agent.dialect || "deepseek"
                    panel.editAsrMode = panel.agent.asrMode || "local"
                    panel.editAsrProfile = panel.agent.asrProfile || "sensevoice-small"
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

    // 1. Vision model & realtime API
    SectionLabel { text: qsTr("视觉模型与实时接口") }
    CardBox {
        implicitHeight: llmCol.implicitHeight + 24
        ColumnLayout {
            id: llmCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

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
                Label { text: qsTr("模型名称"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: modelField
                    objectName: "agentModelField"
                    placeholderText: qsTr("输入模型 ID")
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("API 密钥"); color: panel.cInk; font.pixelSize: 13; Layout.preferredWidth: 88 }
                InputBox {
                    id: apiKeyField
                    objectName: "agentKeyField"
                    echoMode: TextInput.Password
                    placeholderText: (panel.agent && panel.agent.hasApiKey && !panel.clearApiKeyRequested)
                        ? qsTr("已保存，留空可保留原密钥")
                        : qsTr("输入密钥")
                    onTextChanged: if (text.length > 0) panel.clearApiKeyRequested = false
                }
                GhostBtn {
                    visible: Boolean(panel.agent && panel.agent.hasApiKey && !panel.clearApiKeyRequested)
                    labelText: qsTr("清除")
                    onTriggered: {
                        panel.clearApiKeyRequested = true
                        apiKeyField.text = ""
                    }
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
                                    if (panel.agent && typeof panel.agent.setMaxStepsPerTask === "function") {
                                        panel.agent.setMaxStepsPerTask(modelData)
                                    }
                                    customStepsField.text = String(modelData)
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
                    text: String((panel.agent && panel.agent.maxStepsPerTask !== undefined) ? panel.agent.maxStepsPerTask : 160)
                    placeholderText: "160"
                    onEditingFinished: {
                        const n = parseInt(text.trim(), 10)
                        if (!isNaN(n) && panel.agent && typeof panel.agent.setMaxStepsPerTask === "function") {
                            panel.agent.setMaxStepsPerTask(n)
                            text = String(panel.agent.maxStepsPerTask)
                        }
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
                    { label: qsTr("打开 / 聚焦悬浮条"), key: "Ctrl + Alt + A" },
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
