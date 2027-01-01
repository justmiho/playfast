import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property bool darkMode: true
    property real blobScale: 1.0
    property bool animated: true

    Theme {
        id: theme
        dark: root.darkMode
    }

    clip: true

    Rectangle {
        anchors.fill: parent
        color: theme.wall
        Behavior on color {
            ColorAnimation { duration: theme.normalMs }
        }
    }

    Repeater {
        model: theme.blobs
        delegate: Item {
            id: blobHolder
            required property var modelData
            required property int index

            readonly property real baseDiameter: (modelData.size || 520) * root.blobScale * 1.48
            readonly property color blobColor: modelData.color || "#1A3270"
            readonly property int cycleMs: modelData.duration_ms || 20000

            x: root.width * (modelData.x !== undefined ? modelData.x : 0.5) - width * 0.5 + driftX
            y: root.height * (modelData.y !== undefined ? modelData.y : 0.5) - height * 0.5 + driftY
            width: baseDiameter
            height: baseDiameter
            scale: driftScale
            opacity: theme.blobOpacity

            property real driftX: 0
            property real driftY: 0
            property real driftScale: 1.0

            SequentialAnimation {
                running: root.animated && root.visible && Qt.platform.pluginName !== "offscreen"
                loops: Animation.Infinite
                ParallelAnimation {
                    NumberAnimation {
                        target: blobHolder; property: "driftX"
                        from: 0; to: blobHolder.baseDiameter * 0.045
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftY"
                        from: 0; to: blobHolder.baseDiameter * 0.038
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftScale"
                        from: 1.0; to: 1.08
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                }
                ParallelAnimation {
                    NumberAnimation {
                        target: blobHolder; property: "driftX"
                        to: -blobHolder.baseDiameter * 0.038
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftY"
                        to: blobHolder.baseDiameter * 0.05
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftScale"
                        to: 0.96
                        duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                }
                ParallelAnimation {
                    NumberAnimation {
                        target: blobHolder; property: "driftX"
                        to: 0; duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftY"
                        to: 0; duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        target: blobHolder; property: "driftScale"
                        to: 1.0; duration: blobHolder.cycleMs; easing.type: Easing.InOutSine
                    }
                }
            }

            Shape {
                anchors.fill: parent
                preferredRendererType: Shape.CurveRenderer
                ShapePath {
                    strokeWidth: 0
                    strokeColor: "transparent"
                    fillGradient: RadialGradient {
                        centerX: blobHolder.width * 0.5
                        centerY: blobHolder.height * 0.5
                        focalX: centerX
                        focalY: centerY
                        centerRadius: blobHolder.width * 0.5
                        GradientStop { position: 0.00; color: Qt.rgba(blobHolder.blobColor.r, blobHolder.blobColor.g, blobHolder.blobColor.b, 0.92) }
                        GradientStop { position: 0.24; color: Qt.rgba(blobHolder.blobColor.r, blobHolder.blobColor.g, blobHolder.blobColor.b, 0.72) }
                        GradientStop { position: 0.50; color: Qt.rgba(blobHolder.blobColor.r, blobHolder.blobColor.g, blobHolder.blobColor.b, 0.36) }
                        GradientStop { position: 0.76; color: Qt.rgba(blobHolder.blobColor.r, blobHolder.blobColor.g, blobHolder.blobColor.b, 0.11) }
                        GradientStop { position: 1.00; color: Qt.rgba(blobHolder.blobColor.r, blobHolder.blobColor.g, blobHolder.blobColor.b, 0.00) }
                    }
                    PathAngleArc {
                        centerX: blobHolder.width * 0.5
                        centerY: blobHolder.height * 0.5
                        radiusX: blobHolder.width * 0.5
                        radiusY: blobHolder.height * 0.5
                        startAngle: 0
                        sweepAngle: 360
                    }
                }
            }
        }
    }

    Repeater {
        model: theme.rings
        delegate: Rectangle {
            required property var modelData
            readonly property real ringDiameter: (modelData.size || 180) * root.blobScale
            width: ringDiameter
            height: ringDiameter
            radius: ringDiameter * 0.5
            x: root.width * (modelData.x !== undefined ? modelData.x : 0.7) - width * 0.5
            y: root.height * (modelData.y !== undefined ? modelData.y : 0.5) - height * 0.5
            color: "transparent"
            border.width: 1.5
            border.color: theme.ring
        }
    }
}
