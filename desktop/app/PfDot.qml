import QtQuick

Item {
    id: root
    property bool darkMode: true
    // "neutral" | "ok" | "warn" | "err" | "acc"
    property string status: "neutral"
    property real dotSize: 7
    property bool halo: status !== "neutral"
    property bool pulse: false
    property color outlineColor: "transparent"
    property real outlineWidth: 0

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property color coreColor: {
        switch (status) {
        case "ok": return theme.ok
        case "warn": return theme.warn
        case "err": return theme.err
        case "acc": return theme.accent
        default: return theme.faint
        }
    }

    implicitWidth: dotSize
    implicitHeight: dotSize
    width: dotSize
    height: dotSize

    Rectangle {
        visible: root.halo && root.status !== "neutral"
        anchors.centerIn: parent
        width: root.dotSize + 6
        height: root.dotSize + 6
        radius: width * 0.5
        color: Qt.rgba(root.coreColor.r, root.coreColor.g, root.coreColor.b, root.status === "acc" ? 0.25 : 0.22)
        opacity: coreDot.opacity
    }

    Rectangle {
        visible: root.outlineWidth > 0
        anchors.centerIn: parent
        width: root.dotSize + root.outlineWidth * 2
        height: root.dotSize + root.outlineWidth * 2
        radius: width * 0.5
        color: root.outlineColor
    }

    Rectangle {
        id: coreDot
        anchors.centerIn: parent
        width: root.dotSize
        height: root.dotSize
        radius: width * 0.5
        color: root.coreColor

        SequentialAnimation on opacity {
            running: root.pulse && root.visible
            loops: Animation.Infinite
            NumberAnimation { from: 1.0; to: 0.35; duration: 700; easing.type: Easing.InOutSine }
            NumberAnimation { from: 0.35; to: 1.0; duration: 700; easing.type: Easing.InOutSine }
        }
    }
}
