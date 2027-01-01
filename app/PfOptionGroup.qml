import QtQuick

Flow {
    id: root
    property bool darkMode: true
    // Array of strings OR { value, label, sublabel?, objectName?, enabled?, selected? }
    property var options: []
    property var currentValue: ""
    property real optionHeight: 34
    property real optionPadding: 14
    property real fontPixelSize: 12.5
    property bool tabularNums: false

    signal activated(var value, int index)

    Theme {
        id: theme
        dark: root.darkMode
    }

    spacing: 8

    Repeater {
        model: root.options
        delegate: Item {
            id: optItem
            required property var modelData
            required property int index

            readonly property var optVal: (typeof modelData === "object" && modelData !== null && modelData.value !== undefined)
                ? modelData.value
                : modelData
            readonly property string optLabel: (typeof modelData === "object" && modelData !== null && modelData.label !== undefined)
                ? String(modelData.label)
                : String(modelData)
            readonly property string optSub: (typeof modelData === "object" && modelData !== null && modelData.sublabel !== undefined)
                ? String(modelData.sublabel)
                : ""
            readonly property bool optEnabled: root.enabled && (
                typeof modelData !== "object" || modelData === null || modelData.enabled === undefined || modelData.enabled
            )
            readonly property bool isOn: (typeof modelData === "object" && modelData !== null && modelData.selected !== undefined)
                ? Boolean(modelData.selected)
                : (optVal === root.currentValue)

            objectName: (typeof modelData === "object" && modelData !== null && modelData.objectName)
                ? String(modelData.objectName)
                : ""
            implicitWidth: labelRow.implicitWidth + root.optionPadding * 2
            implicitHeight: root.optionHeight
            width: implicitWidth
            height: implicitHeight
            opacity: optEnabled ? 1.0 : 0.42

            Rectangle {
                anchors.fill: parent
                radius: theme.rOpt
                color: optItem.isOn
                    ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.16)
                    : (hoverHandler.hovered && optItem.optEnabled ? theme.g1 : theme.field)
                border.width: optItem.isOn ? 1.5 : 1.0
                border.color: optItem.isOn
                    ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.62)
                    : theme.hair

                Behavior on color { ColorAnimation { duration: 150 } }
            }

            Row {
                id: labelRow
                anchors.centerIn: parent
                spacing: 4

                Text {
                    text: optItem.optLabel
                    color: optItem.isOn ? theme.accent : theme.ink
                    font.family: theme.uiFont
                    font.pixelSize: root.fontPixelSize
                    font.weight: Font.DemiBold
                    font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    visible: optItem.optSub.length > 0
                    text: optItem.optSub
                    color: optItem.isOn ? theme.accent : theme.muted
                    opacity: 0.72
                    font.family: theme.uiFont
                    font.pixelSize: root.fontPixelSize - 1
                    font.weight: Font.Medium
                    anchors.verticalCenter: parent.verticalCenter
                }
            }

            HoverHandler {
                id: hoverHandler
                cursorShape: optItem.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            }

            MouseArea {
                anchors.fill: parent
                enabled: optItem.optEnabled
                cursorShape: optItem.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: {
                    root.currentValue = optItem.optVal
                    root.activated(optItem.optVal, optItem.index)
                }
            }
        }
    }
}
