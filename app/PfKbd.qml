import QtQuick

Row {
    id: root
    property bool darkMode: true
    // e.g. "Ctrl + Alt + Enter"
    property string keysText: ""

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property var keyParts: {
        if (!keysText || keysText.trim().length === 0)
            return []
        return keysText.split("+").map(s => s.trim()).filter(s => s.length > 0)
    }

    spacing: 4

    Repeater {
        model: root.keyParts
        delegate: Row {
            required property string modelData
            required property int index
            spacing: 4

            Text {
                visible: index > 0
                text: "+"
                color: theme.faint
                font.family: theme.uiFont
                font.pixelSize: theme.sizeSm
                anchors.verticalCenter: parent.verticalCenter
            }

            Rectangle {
                height: 24
                width: Math.max(24, capText.implicitWidth + 16)
                radius: theme.rXs
                color: theme.field
                border.width: 1
                border.color: theme.hair

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 1
                    height: 1.5
                    radius: 1
                    color: theme.hair
                }

                Text {
                    id: capText
                    anchors.centerIn: parent
                    text: modelData
                    color: theme.ink
                    font.family: theme.monoFont
                    font.pixelSize: theme.sizeCaption
                    font.weight: Font.DemiBold
                }
            }
        }
    }
}
