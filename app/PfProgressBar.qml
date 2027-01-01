import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property bool darkMode: true
    // 0.0 .. 1.0
    property real value: 0.0
    property bool animatedSheen: true

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property real clamped: Math.max(0, Math.min(1, value))

    implicitWidth: 200
    implicitHeight: 6
    height: 6

    Rectangle {
        anchors.fill: parent
        radius: 3
        color: theme.field
        border.width: 1
        border.color: theme.hair
        clip: true

        Item {
            id: fillWrap
            width: Math.max(0, parent.width * root.clamped)
            height: parent.height
            visible: width > 1
            clip: true

            Shape {
                anchors.fill: parent
                preferredRendererType: Shape.CurveRenderer
                antialiasing: true
                ShapePath {
                    strokeWidth: 0
                    strokeColor: "transparent"
                    fillGradient: LinearGradient {
                        x1: 0; y1: 0
                        x2: Math.max(1, fillWrap.width); y2: 0
                        GradientStop { position: 0.0; color: theme.accent2 }
                        GradientStop { position: 1.0; color: theme.accent }
                    }
                    PathRectangle {
                        x: 0; y: 0
                        width: fillWrap.width; height: fillWrap.height
                        radius: 3
                    }
                }
            }

            Rectangle {
                id: sheenSweep
                visible: root.animatedSheen && root.visible && Qt.platform.pluginName !== "offscreen"
                width: Math.max(36, fillWrap.width * 0.45)
                height: parent.height
                y: 0
                x: -width
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: "transparent" }
                    GradientStop { position: 0.5; color: Qt.rgba(1, 1, 1, 0.42) }
                    GradientStop { position: 1.0; color: "transparent" }
                }

                NumberAnimation on x {
                    running: sheenSweep.visible && fillWrap.width > 8
                    from: -sheenSweep.width
                    to: fillWrap.width + sheenSweep.width
                    duration: 1600
                    loops: Animation.Infinite
                }
            }
        }
    }
}
