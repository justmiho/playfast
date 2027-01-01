import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property bool darkMode: true
    // "warn" | "err" | "info" | "ok"
    property string kind: "info"
    property string iconGlyph: ""
    property string text: ""
    property string actionText: ""
    property string actionKind: "glass"

    signal actionClicked()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property color toneColor: {
        switch (kind) {
        case "warn": return theme.warn
        case "err": return theme.err
        case "ok": return theme.ok
        default: return theme.info
        }
    }

    readonly property string resolvedGlyph: {
        if (iconGlyph.length > 0)
            return iconGlyph
        switch (kind) {
        case "warn": return "warn"
        case "err": return "alert"
        case "ok": return "check"
        default: return "info"
        }
    }

    implicitWidth: 320
    implicitHeight: Math.max(40, innerRow.implicitHeight + 20)

    Rectangle {
        anchors.fill: parent
        radius: theme.rBanner
        color: Qt.rgba(root.toneColor.r, root.toneColor.g, root.toneColor.b, 0.125)
        border.width: 1
        border.color: Qt.rgba(root.toneColor.r, root.toneColor.g, root.toneColor.b, 0.30)
    }

    RowLayout {
        id: innerRow
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 12
        anchors.topMargin: 10
        anchors.bottomMargin: 10
        spacing: 10

        HomeIcon {
            width: 17
            height: 17
            glyph: root.resolvedGlyph
            ink: root.toneColor
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            text: root.text
            color: theme.ink
            font.family: theme.uiFont
            font.pixelSize: 13
            lineHeight: 1.4
            wrapMode: Text.Wrap
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
        }

        PfButton {
            visible: root.actionText.length > 0
            darkMode: root.darkMode
            kind: root.actionKind
            size: "mini"
            text: root.actionText
            Layout.alignment: Qt.AlignVCenter
            onClicked: root.actionClicked()
        }
    }
}
