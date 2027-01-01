import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property bool darkMode: true
    property real from: 0
    property real to: 100
    property real stepSize: 1
    property real value: 0
    property bool pressed: false

    signal moved()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property real clampedRatio: {
        const span = to - from
        if (span <= 0)
            return 0
        return Math.max(0, Math.min(1, (value - from) / span))
    }

    function setFromRatio(ratio) {
        const r = Math.max(0, Math.min(1, ratio))
        let raw = from + r * (to - from)
        if (stepSize > 0)
            raw = Math.round((raw - from) / stepSize) * stepSize + from
        raw = Math.max(from, Math.min(to, raw))
        if (raw !== value) {
            value = raw
            moved()
        }
    }

    implicitWidth: 200
    implicitHeight: 22
    height: 22
    opacity: enabled ? 1.0 : 0.42
    activeFocusOnTab: enabled

    Keys.onLeftPressed: if (enabled) setFromRatio(clampedRatio - (stepSize > 0 ? stepSize / Math.max(1, to - from) : 0.05))
    Keys.onRightPressed: if (enabled) setFromRatio(clampedRatio + (stepSize > 0 ? stepSize / Math.max(1, to - from) : 0.05))

    // 6px inset track
    Rectangle {
        id: track
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        height: 6
        radius: 3
        color: theme.field
        border.width: 1
        border.color: theme.hair

        // Gradient fill bar (accent2 -> accent)
        Shape {
            width: Math.max(6, track.width * root.clampedRatio)
            height: track.height
            visible: root.clampedRatio > 0
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true

            ShapePath {
                strokeWidth: 0
                strokeColor: "transparent"
                fillGradient: LinearGradient {
                    x1: 0
                    y1: 0
                    x2: Math.max(1, track.width * root.clampedRatio)
                    y2: 0
                    GradientStop { position: 0.0; color: theme.accent2 }
                    GradientStop { position: 1.0; color: theme.accent }
                }
                PathRectangle {
                    x: 0
                    y: 0
                    width: Math.max(6, track.width * root.clampedRatio)
                    height: 6
                    radius: 3
                }
            }
        }
    }

    // Thumb shadow + 20x20 white knob
    Rectangle {
        x: thumb.x
        y: thumb.y + 2
        width: 20
        height: 20
        radius: 10
        color: Qt.rgba(0, 0, 0, 0.30)
    }

    Rectangle {
        id: thumb
        width: 20
        height: 20
        radius: 10
        y: (root.height - height) * 0.5
        x: Math.max(0, Math.min(root.width - width, root.width * root.clampedRatio - width * 0.5))
        color: "#FFFFFF"
        border.width: root.activeFocus ? 2 : 0
        border.color: theme.accent
        scale: dragArea.pressed ? 1.08 : 1.0
        Behavior on scale { NumberAnimation { duration: 100 } }
    }

    MouseArea {
        id: dragArea
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onPressedChanged: root.pressed = pressed
        onPressed: (mouse) => {
            if (root.width > 0)
                root.setFromRatio(mouse.x / root.width)
        }
        onPositionChanged: (mouse) => {
            if (pressed && root.width > 0)
                root.setFromRatio(mouse.x / root.width)
        }
    }
}
