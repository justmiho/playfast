import QtQuick

// Click-through target-display overlay for ink annotations, Crystal AI Cursor (.aicur), and click ripples (.ripple).
Window {
    id: overlay
    objectName: "agentOverlayWindow"
    required property var agent
    required property bool darkMode
    property bool localDesktopMode: false
    signal captureExclusionSyncRequested(var windowObj, bool excluded)

    flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowTransparentForInput | Qt.WindowDoesNotAcceptFocus | Qt.WindowStaysOnTopHint
    color: "transparent"

    Theme {
        id: theme
        dark: overlay.darkMode
    }

    Component.onCompleted: Qt.callLater(() => captureExclusionSyncRequested(overlay, true))
    onVisibleChanged: if (visible) Qt.callLater(() => captureExclusionSyncRequested(overlay, true))
    onLocalDesktopModeChanged: {
        Qt.callLater(() => {
            captureExclusionSyncRequested(overlay, true)
            if (overlay.visible)
                overlay.raise()
        })
    }

    readonly property bool hasVisuals: Boolean(
        agent && (
            agent.inkItems.length > 0
            || agent.cursorVisible
            || agent.ripples.length > 0
        )
    )

    // Ink & Ripple Canvas
    Canvas {
        id: inkCanvas
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!overlay.agent)
                return

            const now = Date.now()
            const items = overlay.agent.inkItems || []
            for (let i = 0; i < items.length; ++i) {
                const it = items[i]
                const rem = (it.expiresAt || 0) - now
                if (rem <= 0)
                    continue
                const alpha = Math.min(1.0, rem / 800.0)
                const shape = it.shape || "pen"
                const col = it.color || "#7CC8FF"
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
                    for (let j = 1; j < pts.length; ++j)
                        ctx.lineTo(pts[j].x * width, pts[j].y * height)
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
                    ctx.font = "600 14px 'Segoe UI Variable Display', 'Microsoft YaHei UI', sans-serif"
                    const tw = ctx.measureText(it.text).width
                    ctx.fillStyle = "rgba(14, 18, 28, 0.88)"
                    ctx.fillRect(lx - 8, ly - 18, tw + 16, 26)
                    ctx.fillStyle = col
                    ctx.fillText(it.text, lx, ly)
                }
                ctx.restore()
            }

            // Click ripples (.ripple: rgba(160, 210, 255, 0.8))
            const rips = overlay.agent.ripples || []
            for (let i = 0; i < rips.length; ++i) {
                const r = rips[i]
                const prog = Math.max(0, Math.min(1, (now - (r.startedAt || now)) / 650.0))
                const rx = (r.nx || 0.5) * width
                const ry = (r.ny || 0.5) * height
                ctx.save()
                ctx.globalAlpha = (1.0 - prog) * 0.85
                ctx.strokeStyle = "#A0D2FF"
                ctx.lineWidth = 2.2
                ctx.beginPath()
                ctx.arc(rx, ry, 9 + prog * 33, 0, Math.PI * 2)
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
        ignoreUnknownSignals: true
        function onOverlayChanged() { inkCanvas.requestPaint() }
    }

    // Crystal Virtual AI Cursor (.aicur: 26x26 #7CC8FF ring + 7x7 white core + white-blue .vb pill)
    Item {
        id: virtualCursorItem
        visible: Boolean(overlay.agent && overlay.agent.cursorVisible)
        x: (overlay.agent ? overlay.agent.cursorNx : 0.5) * overlay.width
        y: (overlay.agent ? overlay.agent.cursorNy : 0.5) * overlay.height
        Behavior on x { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
        Behavior on y { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }

        // Outer soft glow
        Rectangle {
            width: 34
            height: 34
            radius: 17
            x: -17
            y: -17
            color: Qt.rgba(0.486, 0.784, 1.0, 0.24)
        }

        // .aicur .rg (26x26 ring)
        Rectangle {
            width: 26
            height: 26
            radius: 13
            x: -13
            y: -13
            color: "transparent"
            border.width: 2.5
            border.color: "#7CC8FF"
        }

        // 7x7 white center dot
        Rectangle {
            width: 7
            height: 7
            radius: 3.5
            x: -3.5
            y: -3.5
            color: "#FFFFFF"
        }

        // .aicur .vb crisp white-blue verb pill
        Rectangle {
            visible: Boolean(overlay.agent && overlay.agent.cursorVerb.length > 0)
            x: 17
            y: -11
            height: 22
            width: verbText.implicitWidth + 18
            radius: 999
            gradient: Gradient {
                GradientStop { position: 0.0; color: "#F2FFFFFF" }
                GradientStop { position: 1.0; color: "#EBE1F0FF" }
            }
            border.width: 1
            border.color: "#99FFFFFF"

            Text {
                id: verbText
                anchors.centerIn: parent
                text: overlay.agent ? String(overlay.agent.cursorVerb) : ""
                color: "#0B2A4A"
                font.family: theme.uiFont
                font.pixelSize: 11
                font.weight: Font.Bold
            }
        }
    }
}
