import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property bool darkMode: true
    // "neutral" | "ok" | "warn" | "err" | "acc"
    property string variant: "neutral"
    property string text: ""
    property bool small: false
    property bool showDot: false
    property bool dotPulse: false

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property color fgColor: {
        switch (variant) {
        case "ok": return theme.ok
        case "warn": return theme.warn
        case "err": return theme.err
        case "acc": return theme.accent
        default: return theme.ink
        }
    }

    implicitHeight: small ? 22 : 28
    implicitWidth: chipRow.implicitWidth + (small ? 18 : 24)
    height: implicitHeight

    PfGlass {
        anchors.fill: parent
        darkMode: root.darkMode
        mode: "overlay"
        glassRadius: height * 0.5
        dropShadow: false
        sheenVisible: false
        hasCustomGradient: root.variant !== "neutral"
        customColorA: root.variant === "neutral"
            ? theme.g1
            : Qt.rgba(root.fgColor.r, root.fgColor.g, root.fgColor.b, 0.14)
        customColorB: root.variant === "neutral"
            ? theme.g2
            : Qt.rgba(root.fgColor.r, root.fgColor.g, root.fgColor.b, 0.12)
        customBorderWidth: root.variant !== "neutral" ? 1 : 0
        customBorderColor: Qt.rgba(root.fgColor.r, root.fgColor.g, root.fgColor.b, 0.28)
    }

    RowLayout {
        id: chipRow
        anchors.centerIn: parent
        spacing: root.small ? 5 : 7

        PfDot {
            visible: root.showDot
            darkMode: root.darkMode
            status: root.variant
            dotSize: root.small ? 6 : 7
            pulse: root.dotPulse
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            text: root.text
            color: root.fgColor
            font.family: theme.uiFont
            font.pixelSize: root.small ? theme.sizeXs : theme.sizeSm
            font.weight: Font.DemiBold
            Layout.alignment: Qt.AlignVCenter
        }
    }
}
