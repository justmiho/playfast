import QtQuick
import QtQuick.Controls

// Dedicated click-through Apple-style frosted glass subtitle window.
// Anchored to whichever display currently hosts AgentFloatingWindow (expanded bar or compact orb),
// so captions seamlessly follow across multi-monitor setups without clipping to the primary screen.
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

    flags: localDesktopMode
        ? (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus | Qt.WindowStaysOnTopHint)
        : (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus)
    color: "transparent"

    Component.onCompleted: Qt.callLater(() => captureExclusionSyncRequested(captionWin, captionWin.localDesktopMode))
    onVisibleChanged: if (visible) Qt.callLater(() => captureExclusionSyncRequested(captionWin, captionWin.localDesktopMode))
    onLocalDesktopModeChanged: {
        Qt.callLater(() => {
            captureExclusionSyncRequested(captionWin, captionWin.localDesktopMode)
            if (captionWin.localDesktopMode && captionWin.visible) {
                captionWin.raise()
            }
        })
    }

    readonly property int shadowPad: 14
    readonly property string capRole: (agent && agent.captionRole !== undefined && String(agent.captionRole).length > 0)
                                      ? String(agent.captionRole)
                                      : "ai"
    readonly property string rawText: (agent && agent.captionText !== undefined) ? String(agent.captionText) : ""
    readonly property bool hasCaption: rawText.length > 0

    readonly property rect anchorScreenRect: {
        if (floatingBarVisible && floatingScreenRect.width > 0 && floatingScreenRect.height > 0) {
            return floatingScreenRect
        }
        if (fallbackScreenRect.width > 0 && fallbackScreenRect.height > 0) {
            return fallbackScreenRect
        }
        return Qt.rect(0, 0, 1920, 1080)
    }

    readonly property int defaultBottomMargin: (agent && agent.goalBarShown) ? 128 : 84
    readonly property bool useAnchorLayout: floatingBarVisible && floatingBarRect.width > 0
    readonly property int maxPillWidth: Math.min(540, Math.max(180, anchorScreenRect.width - 48))
    readonly property int leadWidth: capRole === "user" ? 30 : 16
    readonly property int pillWidth: Math.min(maxPillWidth, Math.max(112, Math.ceil(capMetrics.advanceWidth) + leadWidth + 36))
    readonly property int pillHeight: Math.max(38, Math.ceil(capLabel.implicitHeight) + 18)

    readonly property real anchorCenterX: floatingPillRect.width > 0
        ? (floatingPillRect.x + floatingPillRect.width * 0.5)
        : (floatingBarRect.x + floatingBarRect.width * 0.5)

    readonly property real targetX: {
        const minX = anchorScreenRect.x + 20
        const maxX = Math.max(minX, anchorScreenRect.x + anchorScreenRect.width - pillWidth - 20)
        if (!useAnchorLayout) {
            return Math.round(anchorScreenRect.x + (anchorScreenRect.width - pillWidth) * 0.5)
        }
        return Math.max(minX, Math.min(maxX, Math.round(anchorCenterX - pillWidth * 0.5)))
    }

    readonly property real targetY: {
        const minY = anchorScreenRect.y + 16
        const maxY = Math.max(minY, anchorScreenRect.y + anchorScreenRect.height - pillHeight - 16)
        if (!useAnchorLayout) {
            return Math.max(minY, Math.round(anchorScreenRect.y + anchorScreenRect.height - pillHeight - defaultBottomMargin))
        }
        const aboveY = Math.round(floatingBarRect.y - pillHeight - 10)
        const belowY = Math.round(floatingBarRect.y + floatingBarRect.height + 10)
        if (floatingExpandUpward) {
            if (aboveY >= minY) return Math.min(maxY, aboveY)
            return Math.max(minY, Math.min(maxY, belowY))
        } else {
            if (belowY <= maxY) return Math.max(minY, belowY)
            return Math.max(minY, Math.min(maxY, aboveY))
        }
    }

    x: Math.round(targetX) - shadowPad
    y: Math.round(targetY) - shadowPad
    width: pillWidth + shadowPad * 2
    height: pillHeight + shadowPad * 2

    TextMetrics {
        id: capMetrics
        font: capLabel.font
        text: captionWin.rawText
    }

    Item {
        id: captionPill
        objectName: "agentCaptionPill"
        visible: captionWin.hasCaption
        x: captionWin.shadowPad
        y: captionWin.shadowPad
        width: captionWin.pillWidth
        height: captionWin.pillHeight

        readonly property int defaultBottomMargin: captionWin.defaultBottomMargin
        readonly property real targetX: captionWin.targetX
        readonly property real targetY: captionWin.targetY

        readonly property color glassFill: captionWin.darkMode ? "#D4161922" : "#E8FAFBFD"
        readonly property color glassBorder: captionWin.capRole === "warning"
            ? (captionWin.darkMode ? Qt.rgba(1.0, 0.84, 0.04, 0.45) : Qt.rgba(0.95, 0.60, 0.04, 0.45))
            : (captionWin.darkMode ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(0.06, 0.09, 0.16, 0.10))
        readonly property color textColor: captionWin.capRole === "warning"
            ? (captionWin.darkMode ? "#FFE58F" : "#9A5B00")
            : (captionWin.darkMode ? "#F5F5F7" : "#1D1D1F")
        readonly property color dotColor: captionWin.capRole === "warning"
            ? (captionWin.darkMode ? "#FFD60A" : "#FF9F0A")
            : (captionWin.darkMode ? "#64D2FF" : "#007AFF")

        transform: Translate { id: capSlide; y: 0 }

        property int seenSeq: -1
        readonly property int currentSeq: (captionWin.agent && captionWin.agent.captionSeq !== undefined) ? captionWin.agent.captionSeq : 0
        onCurrentSeqChanged: {
            if (visible && currentSeq !== seenSeq) {
                seenSeq = currentSeq
                capEnterAnim.restart()
            }
        }
        onVisibleChanged: if (visible) capEnterAnim.restart()

        ParallelAnimation {
            id: capEnterAnim
            NumberAnimation { target: captionPill; property: "opacity"; from: 0.25; to: 1.0; duration: 170; easing.type: Easing.OutCubic }
            NumberAnimation { target: capSlide; property: "y"; from: 5; to: 0; duration: 170; easing.type: Easing.OutCubic }
        }

        // Layered soft Apple ambient drop shadow
        Rectangle {
            anchors.fill: parent
            anchors.margins: -5
            anchors.topMargin: -2
            anchors.bottomMargin: -8
            radius: Math.min(24, parent.height * 0.5) + 5
            color: captionWin.darkMode ? Qt.rgba(0, 0, 0, 0.20) : Qt.rgba(0.06, 0.09, 0.16, 0.06)
        }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -2
            anchors.topMargin: 0
            anchors.bottomMargin: -4
            radius: Math.min(21, parent.height * 0.5) + 2
            color: captionWin.darkMode ? Qt.rgba(0, 0, 0, 0.28) : Qt.rgba(0.06, 0.09, 0.16, 0.08)
        }

        // Frosted glass body
        Rectangle {
            id: glassBody
            anchors.fill: parent
            radius: Math.min(19, height * 0.5)
            color: captionPill.glassFill
            border.width: 1
            border.color: captionPill.glassBorder
            clip: true

            // Top glass vibrancy sheen
            Rectangle {
                anchors.fill: parent
                anchors.margins: 1
                radius: Math.max(0, parent.radius - 1)
                gradient: Gradient {
                    GradientStop { position: 0.0; color: captionWin.darkMode ? Qt.rgba(1, 1, 1, 0.11) : Qt.rgba(1, 1, 1, 0.60) }
                    GradientStop { position: 0.42; color: captionWin.darkMode ? Qt.rgba(1, 1, 1, 0.02) : Qt.rgba(1, 1, 1, 0.12) }
                    GradientStop { position: 1.0; color: captionWin.darkMode ? Qt.rgba(0, 0, 0, 0.06) : Qt.rgba(0.92, 0.94, 0.98, 0.10) }
                }
            }
            // Crisp 1px top specular highlight
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: parent.radius * 0.6
                anchors.rightMargin: parent.radius * 0.6
                anchors.topMargin: 1
                height: 1
                color: captionWin.darkMode ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(1, 1, 1, 0.88)
            }
        }

        Row {
            id: contentRow
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 14
            anchors.rightMargin: 16
            spacing: 8

            // Role badge: subtle glowing dot for AI/Warning, minimalist pill for User
            Item {
                width: captionWin.capRole === "user" ? 22 : 10
                height: capLabel.implicitHeight
                anchors.verticalCenter: parent.verticalCenter

                Rectangle {
                    visible: captionWin.capRole !== "user"
                    width: 10; height: 10; radius: 5
                    anchors.centerIn: parent
                    color: Qt.alpha(captionPill.dotColor, 0.22)
                    Rectangle {
                        width: 6; height: 6; radius: 3
                        anchors.centerIn: parent
                        color: captionPill.dotColor
                    }
                }

                Rectangle {
                    visible: captionWin.capRole === "user"
                    width: 22; height: 18; radius: 9
                    anchors.centerIn: parent
                    color: captionWin.darkMode ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0.06, 0.09, 0.16, 0.08)
                    Label {
                        anchors.centerIn: parent
                        text: qsTr("你")
                        color: captionWin.darkMode ? "#D1D1D6" : "#48484A"
                        font.pixelSize: 10
                        font.weight: Font.Medium
                    }
                }
            }

            Label {
                id: capLabel
                objectName: "agentCaptionLabel"
                width: Math.max(40, captionPill.width - captionWin.leadWidth - 36)
                anchors.verticalCenter: parent.verticalCenter
                text: captionWin.rawText
                textFormat: Text.PlainText
                color: captionPill.textColor
                font.pixelSize: 14
                font.weight: Font.Normal
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
            }
        }
    }
}
