import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property real size: 16
    property real strokeWidth: 2.0
    property color spinColor: "#FFFFFF"
    property bool running: true

    implicitWidth: size
    implicitHeight: size
    width: size
    height: size

    Shape {
        id: spinnerShape
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true

        NumberAnimation on rotation {
            running: root.running && root.visible
            from: 0
            to: 360
            duration: 800
            loops: Animation.Infinite
        }

        ShapePath {
            strokeColor: Qt.rgba(root.spinColor.r, root.spinColor.g, root.spinColor.b, 0.25)
            strokeWidth: root.strokeWidth
            fillColor: "transparent"
            PathAngleArc {
                centerX: root.width * 0.5
                centerY: root.height * 0.5
                radiusX: Math.max(1, (root.width - root.strokeWidth) * 0.5)
                radiusY: Math.max(1, (root.height - root.strokeWidth) * 0.5)
                startAngle: 0
                sweepAngle: 360
            }
        }

        ShapePath {
            strokeColor: root.spinColor
            strokeWidth: root.strokeWidth
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            PathAngleArc {
                centerX: root.width * 0.5
                centerY: root.height * 0.5
                radiusX: Math.max(1, (root.width - root.strokeWidth) * 0.5)
                radiusY: Math.max(1, (root.height - root.strokeWidth) * 0.5)
                startAngle: -90
                sweepAngle: 95
            }
        }
    }
}
