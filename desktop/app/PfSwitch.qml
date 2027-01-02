import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property bool darkMode: true
    property bool checked: false
    property string accessibleLabel: ""

    signal toggled(bool value)
    signal clicked()

    Theme {
        id: theme
        dark: root.darkMode
    }

    implicitWidth: 44
    implicitHeight: 26
    width: 44
    height: 26
    opacity: enabled ? 1.0 : 0.4
    activeFocusOnTab: enabled

    Accessible.role: Accessible.CheckBox
    Accessible.name: accessibleLabel
    Accessible.checked: checked

    function trigger() {
        if (!enabled)
            return
        const next = !checked
        checked = next
        toggled(next)
        clicked()
    }

    Keys.onSpacePressed: trigger()
    Keys.onReturnPressed: trigger()
    Keys.onEnterPressed: trigger()

    // Off track (.inset)
    Rectangle {
        visible: !root.checked
        anchors.fill: parent
        radius: height * 0.5
        color: theme.field
        border.width: 1
        border.color: theme.hair
    }

    // On track (accent gradient)
    Shape {
        visible: root.checked
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true

        ShapePath {
            strokeWidth: 1
            strokeColor: Qt.rgba(1, 1, 1, 0.32)
            fillGradient: LinearGradient {
                x1: 0
                y1: 0
                x2: 0
                y2: root.height
                GradientStop { position: 0.0; color: theme.accentTop }
                GradientStop { position: 1.0; color: theme.accent }
            }
            PathRectangle {
                x: 0.5
                y: 0.5
                width: root.width - 1
                height: root.height - 1
                radius: (root.height - 1) * 0.5
            }
        }
    }

    Rectangle {
        visible: root.activeFocus
        anchors.fill: parent
        anchors.margins: -2
        radius: height * 0.5
        color: "transparent"
        border.width: 1.5
        border.color: theme.accent
    }

    // Knob shadow + 20x20 white knob
    Rectangle {
        x: knob.x
        y: knob.y + 1.5
        width: 20
        height: 20
        radius: 10
        color: Qt.rgba(0, 0, 0, 0.28)
    }

    Rectangle {
        id: knob
        y: 3
        x: root.checked ? 21 : 3
        width: 20
        height: 20
        radius: 10
        color: "#FFFFFF"

        Behavior on x {
            NumberAnimation {
                duration: 320
                easing.type: Easing.OutBack
                easing.overshoot: 1.15
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.trigger()
    }
}
