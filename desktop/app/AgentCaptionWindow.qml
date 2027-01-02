import QtQuick

// Frameless, borderless, click-through AI & Voice Subtitle Window (.cap).
// Design System §2: strictly NO background box, NO border, NO blur, click-through.
// High-contrast white/amber text with multi-layer dark soft shadow + glowing status dot,
// plus optional upper previous user prompt line (.sub-prev).
Window {
    id: captionWin
    objectName: "agentCaptionWindow"
    required property var agent
    required property bool darkMode
    property bool localDesktopMode: false
    property bool floatingBarVisible: false
    property rect floatingBarRect: Qt.rect(0, 0, 0, 0)
    property rect floatingPillRect: Qt.rect(0, 0, 0, 0)
    property rect floatingScreenRect: Qt.rect(0, 0, 0, 0)
    property rect fallbackScreenRect: Qt.rect(0, 0, 1920, 1080)
    property bool floatingExpandUpward: true
    signal captureExclusionSyncRequested(var windowObj, bool excluded)

    flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus | Qt.WindowStaysOnTopHint
    color: "transparent"

    Component.onCompleted: {
        syncUserHistory()
        Qt.callLater(() => captureExclusionSyncRequested(captionWin, true))
    }
    onVisibleChanged: if (visible) Qt.callLater(() => captureExclusionSyncRequested(captionWin, true))
    onLocalDesktopModeChanged: {
        Qt.callLater(() => {
            captureExclusionSyncRequested(captionWin, true)
            if (captionWin.visible)
                captionWin.raise()
        })
    }

    Theme {
        id: theme
        dark: captionWin.darkMode
    }

    property string lastUserText: ""

    readonly property int shadowPad: 18
    readonly property string capRole: (agent && agent.captionRole !== undefined && String(agent.captionRole).length > 0)
        ? String(agent.captionRole)
        : "ai"
    readonly property string rawText: (agent && agent.captionText !== undefined) ? String(agent.captionText) : ""
    readonly property bool hasCaption: rawText.length > 0
    readonly property bool showPrevUser: capRole !== "user"
        && lastUserText.length > 0
        && lastUserText !== rawText

    function syncUserHistory() {
        if (capRole === "user" && rawText.trim().length > 0)
            lastUserText = rawText.trim()
    }

    onRawTextChanged: syncUserHistory()
    onCapRoleChanged: syncUserHistory()

    readonly property rect anchorScreenRect: {
        if (floatingBarVisible && floatingScreenRect.width > 0 && floatingScreenRect.height > 0)
            return floatingScreenRect
        if (fallbackScreenRect.width > 0 && fallbackScreenRect.height > 0)
            return fallbackScreenRect
        return Qt.rect(0, 0, 1920, 1080)
    }

    readonly property int defaultBottomMargin: (agent && agent.goalBarShown) ? 132 : 86
    readonly property bool useAnchorLayout: floatingBarVisible && floatingBarRect.width > 0
    readonly property int maxCapWidth: Math.min(740, Math.max(220, anchorScreenRect.width - 48))

    readonly property int mainLineNaturalW: Math.ceil(mainMetrics.advanceWidth) + 20
    readonly property int prevLineNaturalW: showPrevUser ? (Math.ceil(prevMetrics.advanceWidth) + 12) : 0
    readonly property int pillWidth: Math.min(maxCapWidth, Math.max(120, Math.max(mainLineNaturalW, prevLineNaturalW) + 32))
    readonly property int pillHeight: Math.max(34, Math.ceil(captionCol.implicitHeight) + 10)

    readonly property real anchorCenterX: floatingPillRect.width > 0
        ? (floatingPillRect.x + floatingPillRect.width * 0.5)
        : (floatingBarRect.x + floatingBarRect.width * 0.5)

    readonly property real targetX: {
        const minX = anchorScreenRect.x + 16
        const maxX = Math.max(minX, anchorScreenRect.x + anchorScreenRect.width - pillWidth - 16)
        if (!useAnchorLayout)
            return Math.round(anchorScreenRect.x + (anchorScreenRect.width - pillWidth) * 0.5)
        return Math.max(minX, Math.min(maxX, Math.round(anchorCenterX - pillWidth * 0.5)))
    }

    readonly property real targetY: {
        const minY = anchorScreenRect.y + 16
        const maxY = Math.max(minY, anchorScreenRect.y + anchorScreenRect.height - pillHeight - 16)
        if (!useAnchorLayout)
            return Math.max(minY, Math.round(anchorScreenRect.y + anchorScreenRect.height - pillHeight - defaultBottomMargin))
        const aboveY = Math.round(floatingBarRect.y - pillHeight - 12)
        const belowY = Math.round(floatingBarRect.y + floatingBarRect.height + 12)
        if (floatingExpandUpward) {
            if (aboveY >= minY)
                return Math.min(maxY, aboveY)
            return Math.max(minY, Math.min(maxY, belowY))
        }
        if (belowY <= maxY)
            return Math.max(minY, belowY)
        return Math.max(minY, Math.min(maxY, aboveY))
    }

    x: Math.round(targetX) - shadowPad
    y: Math.round(targetY) - shadowPad
    width: pillWidth + shadowPad * 2
    height: pillHeight + shadowPad * 2

    TextMetrics {
        id: mainMetrics
        font.family: theme.uiFont
        font.pixelSize: 18
        font.weight: Font.DemiBold
        text: captionWin.rawText
    }

    TextMetrics {
        id: prevMetrics
        font.family: theme.uiFont
        font.pixelSize: 14
        font.weight: Font.Medium
        text: captionWin.lastUserText
    }

    // Frameless subtitle container (retains objectName "agentCaptionPill" for test lookup)
    Item {
        id: captionContainer
        objectName: "agentCaptionPill"
        visible: captionWin.hasCaption
        x: captionWin.shadowPad
        y: captionWin.shadowPad
        width: captionWin.pillWidth
        height: captionWin.pillHeight

        readonly property int defaultBottomMargin: captionWin.defaultBottomMargin
        readonly property real targetX: captionWin.targetX
        readonly property real targetY: captionWin.targetY

        readonly property color mainTextColor: captionWin.capRole === "warning"
            ? theme.captionWarnInk
            : (captionWin.capRole === "user" ? theme.captionUserInk : theme.captionAiInk)

        readonly property color dotColor: captionWin.capRole === "warning"
            ? theme.captionWarnDot
            : (captionWin.capRole === "user" ? theme.captionUserDot : theme.captionAiDot)

        transform: Translate { id: capSlide; y: 0 }

        property int seenSeq: -1
        readonly property int currentSeq: (captionWin.agent && captionWin.agent.captionSeq !== undefined)
            ? captionWin.agent.captionSeq : 0
        onCurrentSeqChanged: {
            if (visible && currentSeq !== seenSeq) {
                seenSeq = currentSeq
                capEnterAnim.restart()
            }
        }
        onVisibleChanged: if (visible) capEnterAnim.restart()

        ParallelAnimation {
            id: capEnterAnim
            NumberAnimation { target: captionContainer; property: "opacity"; from: 0.25; to: 1.0; duration: 170; easing.type: Easing.OutCubic }
            NumberAnimation { target: capSlide; property: "y"; from: 5; to: 0; duration: 170; easing.type: Easing.OutCubic }
        }

        // Helper for high-contrast multi-layer soft black drop-shadow text (zero background plate, works in GPU & software renderer)
        component ShadowedSubtitleText: Item {
            id: st
            property string content: ""
            property color fg: "#FFFFFF"
            property real pxSize: 18
            property int fontWeight: Font.DemiBold
            property int maxLines: 3
            property real maxWidth: 680

            implicitWidth: Math.min(maxWidth, fgText.implicitWidth)
            implicitHeight: fgText.implicitHeight

            // Wide ambient dark halo
            Repeater {
                model: [
                    { dx: -2, dy: 2, a: 0.34 },
                    { dx:  2, dy: 2, a: 0.34 },
                    { dx:  0, dy: 4, a: 0.44 },
                    { dx:  0, dy: 1.5, a: 0.88 }
                ]
                delegate: Text {
                    required property var modelData
                    x: modelData.dx
                    y: modelData.dy
                    width: st.width
                    text: st.content
                    textFormat: Text.PlainText
                    color: Qt.rgba(0, 0, 0, modelData.a)
                    font.family: theme.uiFont
                    font.pixelSize: st.pxSize
                    font.weight: st.fontWeight
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    maximumLineCount: st.maxLines
                    elide: Text.ElideRight
                }
            }

            Text {
                id: fgText
                width: st.maxWidth
                text: st.content
                textFormat: Text.PlainText
                color: st.fg
                font.family: theme.uiFont
                font.pixelSize: st.pxSize
                font.weight: st.fontWeight
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                maximumLineCount: st.maxLines
                elide: Text.ElideRight
            }
        }

        Column {
            id: captionCol
            anchors.centerIn: parent
            spacing: 4

            // Upper previous user utterance (.sub-prev)
            ShadowedSubtitleText {
                visible: captionWin.showPrevUser
                anchors.horizontalCenter: parent.horizontalCenter
                content: captionWin.lastUserText
                fg: theme.captionUserPrevInk
                pxSize: 13.5
                fontWeight: Font.Medium
                maxLines: 1
                maxWidth: captionContainer.width - 24
            }

            // Main active subtitle line (.sub-line: glowing 7x7 .sub-dot + 18px text)
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 9

                // Glowing .sub-dot
                Item {
                    width: 15
                    height: 15
                    anchors.verticalCenter: parent.verticalCenter

                    Rectangle {
                        anchors.centerIn: parent
                        width: 15
                        height: 15
                        radius: 7.5
                        color: Qt.rgba(captionContainer.dotColor.r, captionContainer.dotColor.g, captionContainer.dotColor.b, 0.36)
                    }

                    Rectangle {
                        x: 4; y: 5
                        width: 7; height: 7; radius: 3.5
                        color: Qt.rgba(0, 0, 0, 0.75)
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 7
                        height: 7
                        radius: 3.5
                        color: captionContainer.dotColor
                    }
                }

                Item {
                    width: Math.min(captionContainer.width - 36, capLabel.implicitWidth)
                    height: capLabel.implicitHeight
                    anchors.verticalCenter: parent.verticalCenter

                    // Multi-layer soft black drop shadows behind main caption text
                    Repeater {
                        model: [
                            { dx: -2, dy: 2.5, a: 0.38 },
                            { dx:  2, dy: 2.5, a: 0.38 },
                            { dx:  0, dy: 4.0, a: 0.48 },
                            { dx:  0, dy: 1.5, a: 0.92 }
                        ]
                        delegate: Text {
                            required property var modelData
                            x: modelData.dx
                            y: modelData.dy
                            width: parent.width
                            text: captionWin.rawText
                            textFormat: Text.PlainText
                            color: Qt.rgba(0, 0, 0, modelData.a)
                            font.family: theme.uiFont
                            font.pixelSize: 18
                            font.weight: Font.DemiBold
                            wrapMode: Text.Wrap
                            maximumLineCount: 4
                            elide: Text.ElideRight
                        }
                    }

                    Text {
                        id: capLabel
                        objectName: "agentCaptionLabel"
                        width: Math.min(captionContainer.width - 36, Math.max(48, Math.ceil(mainMetrics.advanceWidth) + 8))
                        text: captionWin.rawText
                        textFormat: Text.PlainText
                        color: captionContainer.mainTextColor
                        font.family: theme.uiFont
                        font.pixelSize: 18
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                        maximumLineCount: 4
                        elide: Text.ElideRight
                    }
                }
            }
        }
    }
}
