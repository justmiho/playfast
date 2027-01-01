import QtQuick
import QtQuick.Controls

// Click-through full-viewport overlay for upstream MiniSkydive ink annotations,
// Virtual AI Cursor, click ripples, and bottom reply captions.
Window {
    id: overlay
    objectName: "agentOverlayWindow"
    required property var agent
    required property bool darkMode
    property bool localDesktopMode: false
    property bool floatingBarVisible: false
    property rect floatingBarRect: Qt.rect(0, 0, 0, 0)
    property rect floatingPillRect: Qt.rect(0, 0, 0, 0)
    property bool floatingExpandUpward: true
    signal captureExclusionSyncRequested(var windowObj, bool excluded)

    // Remote mode: owned by main window via transientParent.
    // Local mode: full-monitor topmost click-through overlay excluded from capture via WDA_EXCLUDEFROMCAPTURE.
    flags: localDesktopMode
        ? (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus | Qt.WindowStaysOnTopHint)
        : (Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus)
    color: "transparent"

    Component.onCompleted: Qt.callLater(() => captureExclusionSyncRequested(overlay, overlay.localDesktopMode))
    onVisibleChanged: if (visible) Qt.callLater(() => captureExclusionSyncRequested(overlay, overlay.localDesktopMode))
    onLocalDesktopModeChanged: {
        Qt.callLater(() => {
            captureExclusionSyncRequested(overlay, overlay.localDesktopMode)
            if (overlay.localDesktopMode && overlay.visible) {
                overlay.raise()
            }
        })
    }

    readonly property bool hasVisuals: Boolean(
        agent && (
            agent.inkItems.length > 0
            || agent.cursorVisible
            || agent.ripples.length > 0
            || agent.captionText.length > 0
        )
    )

    // Ink & Ripple Canvas
    Canvas {
        id: inkCanvas
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!overlay.agent) return

            const now = Date.now()
            const items = overlay.agent.inkItems || []
            for (let i = 0; i < items.length; ++i) {
                const it = items[i]
                const rem = (it.expiresAt || 0) - now
                if (rem <= 0) continue
                const alpha = Math.min(1.0, rem / 800.0)
                const shape = it.shape || "pen"
                const col = it.color || "#38BDF8"
                const pts = it.points || []

                ctx.save()
                ctx.globalAlpha = shape === "marker" ? alpha * 0.45 : alpha
                ctx.strokeStyle = col
                ctx.fillStyle = col
                ctx.lineCap = "round"
                ctx.lineJoin = "round"
                ctx.lineWidth = shape === "marker" ? Math.max(12, it.width || 16) : Math.max(3, it.width || 4)

                if ((shape === "pen" || shape === "marker" || shape === "stroke") && pts.length >= 2) {
                    ctx.beginPath()
                    ctx.moveTo(pts[0].x * width, pts[0].y * height)
                    for (let j = 1; j < pts.length; ++j) {
                        ctx.lineTo(pts[j].x * width, pts[j].y * height)
                    }
                    ctx.stroke()
                } else if ((shape === "rect" || shape === "box") && pts.length >= 2) {
                    const x0 = pts[0].x * width, y0 = pts[0].y * height
                    const x1 = pts[1].x * width, y1 = pts[1].y * height
                    ctx.strokeRect(Math.min(x0, x1), Math.min(y0, y1), Math.abs(x1 - x0), Math.abs(y1 - y0))
                } else if ((shape === "circle" || shape === "ellipse") && pts.length >= 2) {
                    const x0 = pts[0].x * width, y0 = pts[0].y * height
                    const x1 = pts[1].x * width, y1 = pts[1].y * height
                    const cx = (x0 + x1) / 2, cy = (y0 + y1) / 2
                    const rx = Math.max(4, Math.abs(x1 - x0) / 2), ry = Math.max(4, Math.abs(y1 - y0) / 2)
                    ctx.beginPath()
                    ctx.ellipse(cx - rx, cy - ry, rx * 2, ry * 2)
                    ctx.stroke()
                } else if (shape === "arrow" && pts.length >= 2) {
                    const x0 = pts[0].x * width, y0 = pts[0].y * height
                    const x1 = pts[pts.length - 1].x * width, y1 = pts[pts.length - 1].y * height
                    ctx.beginPath()
                    ctx.moveTo(x0, y0)
                    ctx.lineTo(x1, y1)
                    ctx.stroke()
                    const ang = Math.atan2(y1 - y0, x1 - x0)
                    const head = 14
                    ctx.beginPath()
                    ctx.moveTo(x1, y1)
                    ctx.lineTo(x1 - head * Math.cos(ang - 0.45), y1 - head * Math.sin(ang - 0.45))
                    ctx.moveTo(x1, y1)
                    ctx.lineTo(x1 - head * Math.cos(ang + 0.45), y1 - head * Math.sin(ang + 0.45))
                    ctx.stroke()
                } else if (shape === "label" && it.text) {
                    const lx = (it.nx !== undefined ? it.nx : 0.5) * width
                    const ly = (it.ny !== undefined ? it.ny : 0.5) * height
                    ctx.font = "600 14px 'Segoe UI', 'Microsoft YaHei UI', sans-serif"
                    const tw = ctx.measureText(it.text).width
                    ctx.fillStyle = "rgba(20, 24, 34, 0.86)"
                    ctx.fillRect(lx - 8, ly - 18, tw + 16, 26)
                    ctx.fillStyle = col
                    ctx.fillText(it.text, lx, ly)
                }
                ctx.restore()
            }

            // Click ripples
            const rips = overlay.agent.ripples || []
            for (let i = 0; i < rips.length; ++i) {
                const r = rips[i]
                const prog = Math.max(0, Math.min(1, (now - (r.startedAt || now)) / 650.0))
                const rx = (r.nx || 0.5) * width
                const ry = (r.ny || 0.5) * height
                ctx.save()
                ctx.globalAlpha = 1.0 - prog
                ctx.strokeStyle = "#38BDF8"
                ctx.lineWidth = 3
                ctx.beginPath()
                ctx.arc(rx, ry, 8 + prog * 30, 0, Math.PI * 2)
                ctx.stroke()
                ctx.restore()
            }
        }
    }

    Timer {
        interval: 33
        repeat: true
        running: overlay.visible && Boolean(overlay.agent && (overlay.agent.inkItems.length > 0 || overlay.agent.ripples.length > 0))
        onTriggered: inkCanvas.requestPaint()
    }

    Connections {
        target: overlay.agent
        function onOverlayChanged() { inkCanvas.requestPaint() }
    }

    // Virtual AI Cursor (smoothly animated)
    Item {
        id: virtualCursorItem
        visible: Boolean(overlay.agent && overlay.agent.cursorVisible)
        x: (overlay.agent ? overlay.agent.cursorNx : 0.5) * overlay.width
        y: (overlay.agent ? overlay.agent.cursorNy : 0.5) * overlay.height
        Behavior on x { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
        Behavior on y { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

        Rectangle {
            width: 24; height: 24; radius: 12
            x: -12; y: -12
            color: Qt.alpha("#38BDF8", 0.25)
            border.width: 2
            border.color: "#38BDF8"
        }
        Rectangle {
            width: 8; height: 8; radius: 4
            x: -4; y: -4
            color: "#FFFFFF"
        }
        Rectangle {
            visible: Boolean(overlay.agent && overlay.agent.cursorVerb.length > 0)
            x: 12; y: 10
            radius: 8
            implicitHeight: 20
            implicitWidth: verbLbl.implicitWidth + 12
            color: "#E0161B24"
            border.width: 1
            border.color: "#38BDF8"
            Label {
                id: verbLbl
                anchors.centerIn: parent
                text: overlay.agent ? overlay.agent.cursorVerb : ""
                color: "#E0F2FE"
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
        }
    }

    // Auto-positioned Frameless Subtitle ("你说：..." vs "✦ AI：..."), anchored relative to the floating input bar
    Item {
        id: captionPill
        objectName: "agentCaptionPill"
        visible: Boolean(overlay.agent && overlay.agent.captionText.length > 0)
        width: Math.min(720, Math.max(160, overlay.width - 56))
        height: capLabel.implicitHeight + 8

        readonly property int defaultBottomMargin: (overlay.agent && overlay.agent.goalBarShown) ? 138 : 92
        readonly property bool useAnchorLayout: overlay.floatingBarVisible && overlay.floatingBarRect.width > 0
        readonly property real barLocalTop: overlay.floatingBarRect.y - overlay.y
        readonly property real barLocalBottom: barLocalTop + overlay.floatingBarRect.height
        readonly property real pillLocalCenterX: (overlay.floatingPillRect.width > 0
            ? (overlay.floatingPillRect.x + overlay.floatingPillRect.width * 0.5)
            : (overlay.floatingBarRect.x + overlay.floatingBarRect.width * 0.5)) - overlay.x

        readonly property real targetX: {
            const minX = 24
            const maxX = Math.max(minX, overlay.width - width - 24)
            if (!useAnchorLayout) {
                return Math.round((overlay.width - width) * 0.5)
            }
            return Math.max(minX, Math.min(maxX, Math.round(pillLocalCenterX - width * 0.5)))
        }
        readonly property real targetY: {
            const minY = 16
            const maxY = Math.max(minY, overlay.height - height - 16)
            if (!useAnchorLayout) {
                return Math.max(minY, Math.round(overlay.height - height - defaultBottomMargin))
            }
            const aboveY = Math.round(barLocalTop - height - 14)
            const belowY = Math.round(barLocalBottom + 14)
            if (overlay.floatingExpandUpward) {
                if (aboveY >= minY) return Math.min(maxY, aboveY)
                return Math.max(minY, Math.min(maxY, belowY))
            } else {
                if (belowY + height <= overlay.height - 16) return Math.max(minY, belowY)
                return Math.max(minY, Math.min(maxY, aboveY))
            }
        }

        x: targetX
        y: targetY
        Behavior on y {
            NumberAnimation { duration: 150; easing.type: Easing.OutCubic }
        }

        readonly property string capRole: (overlay.agent && overlay.agent.captionRole !== undefined && String(overlay.agent.captionRole).length > 0)
                                          ? String(overlay.agent.captionRole)
                                          : "ai"
        readonly property color userInk: "#FFFFFF"
        readonly property color aiInk: "#67E8F9"
        readonly property color warnInk: "#FBBF24"
        readonly property color roleInk: capRole === "warning" ? warnInk : (capRole === "user" ? userInk : aiInk)
        readonly property string rolePrefix: capRole === "warning" ? "⚠ " : (capRole === "user" ? qsTr("你说：") : "✦ AI：")
        readonly property string fullText: (overlay.agent && overlay.agent.captionText.length > 0) ? (rolePrefix + overlay.agent.captionText) : ""

        transform: Translate { id: capSlide; y: 0 }

        property int seenSeq: -1
        readonly property int currentSeq: (overlay.agent && overlay.agent.captionSeq !== undefined) ? overlay.agent.captionSeq : 0
        onCurrentSeqChanged: {
            if (visible && currentSeq !== seenSeq) {
                seenSeq = currentSeq
                capEnterAnim.restart()
            }
        }
        onVisibleChanged: if (visible) capEnterAnim.restart()

        ParallelAnimation {
            id: capEnterAnim
            NumberAnimation { target: captionPill; property: "opacity"; from: 0.25; to: 1.0; duration: 160; easing.type: Easing.OutCubic }
            NumberAnimation { target: capSlide; property: "y"; from: 6; to: 0; duration: 160; easing.type: Easing.OutCubic }
        }

        // Soft drop-shadow pass for subtitle legibility over bright/white desktop content
        Label {
            x: capLabel.x
            y: capLabel.y + 1.5
            width: capLabel.width
            text: captionPill.fullText
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            color: "#AD000000"
            style: Text.Outline
            styleColor: "#AD000000"
            font.pixelSize: 16
            font.weight: Font.Medium
            wrapMode: Text.Wrap
            maximumLineCount: 6
            elide: Text.ElideRight
        }

        Label {
            id: capLabel
            objectName: "agentCaptionLabel"
            anchors.centerIn: parent
            width: parent.width
            text: captionPill.fullText
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            color: captionPill.roleInk
            style: Text.Outline
            styleColor: "#E607090D"
            font.pixelSize: 16
            font.weight: Font.Medium
            wrapMode: Text.Wrap
            maximumLineCount: 6
            elide: Text.ElideRight
        }
    }
}
