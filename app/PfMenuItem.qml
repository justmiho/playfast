import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property bool darkMode: true
    property string text: ""
    property string iconGlyph: ""
    property string shortcutText: ""
    property bool checked: false
    property bool checkableSlot: false
    property bool active: false
    property bool danger: false

    signal triggered()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property color fgColor: {
        if (!enabled)
            return theme.faint
        if (danger)
            return theme.err
        if (active || checked)
            return theme.accent
        return theme.ink
    }

    Layout.fillWidth: true
    implicitWidth: 196
    implicitHeight: 36
    height: 36
    opacity: enabled ? 1.0 : 0.48

    Rectangle {
        anchors.fill: parent
        radius: theme.rSm
        color: hoverHandler.hovered && root.enabled
            ? (root.danger
                ? Qt.rgba(theme.err.r, theme.err.g, theme.err.b, 0.14)
                : theme.g1)
            : "transparent"
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        spacing: 10

        Item {
            visible: root.checkableSlot
            width: 16
            height: 16
            Layout.alignment: Qt.AlignVCenter

            HomeIcon {
                visible: root.checked
                anchors.centerIn: parent
                width: 15
                height: 15
                glyph: "check"
                ink: theme.accent
            }
        }

        HomeIcon {
            visible: root.iconGlyph.length > 0
            width: 16
            height: 16
            glyph: root.iconGlyph
            ink: root.fgColor
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            text: root.text
            color: root.fgColor
            font.family: theme.uiFont
            font.pixelSize: 13
            font.weight: (root.active || root.checked) ? Font.DemiBold : Font.Medium
            elide: Text.ElideRight
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            visible: root.shortcutText.length > 0
            text: root.shortcutText
            color: theme.faint
            font.family: theme.uiFont
            font.pixelSize: 12
            font.features: ({ "tnum": 1 })
            Layout.alignment: Qt.AlignVCenter
        }
    }

    HoverHandler {
        id: hoverHandler
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    MouseArea {
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.triggered()
    }
}
