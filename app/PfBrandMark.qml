import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property bool darkMode: true
    property real markSize: 22
    property real markRadius: 7

    Theme {
        id: theme
        dark: root.darkMode
    }

    implicitWidth: markSize
    implicitHeight: markSize
    width: markSize
    height: markSize

    Rectangle {
        visible: root.markSize > 0
        x: 0
        y: 2
        width: root.width
        height: root.height
        radius: root.markRadius
        color: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.32)
    }

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true

        ShapePath {
            strokeWidth: 1
            strokeColor: Qt.rgba(1, 1, 1, 0.45)
            fillGradient: LinearGradient {
                x1: 0
                y1: 0
                x2: root.width
                y2: root.height
                GradientStop { position: 0.0; color: "#6CBCFF" }
                GradientStop { position: 0.45; color: theme.accent }
                GradientStop { position: 1.0; color: theme.accent2 }
            }
            PathRectangle {
                x: 0.5
                y: 0.5
                width: Math.max(0, root.width - 1)
                height: Math.max(0, root.height - 1)
                radius: Math.max(0, root.markRadius - 0.5)
            }
        }

        ShapePath {
            strokeWidth: 0
            strokeColor: "transparent"
            fillColor: "#FFFFFF"
            startX: root.width * (8.5 / 22.0)
            startY: root.height * (6.0 / 22.0)
            PathLine { x: root.width * (16.5 / 22.0); y: root.height * 0.5 }
            PathLine { x: root.width * (8.5 / 22.0); y: root.height * (16.0 / 22.0) }
            PathLine { x: root.width * (8.5 / 22.0); y: root.height * (6.0 / 22.0) }
        }
    }
}
