import QtQuick
import QtQuick.Layouts

FocusScope {
    id: root
    property bool darkMode: true
    property bool open: false
    property real menuWidth: 220
    property real menuX: 0
    property real menuY: 0
    property real menuPadding: 6
    property real menuRadius: 18
    property string surfaceMode: "overlay"

    default property alias menuContent: contentCol.data

    signal closed()

    function popupAt(px, py) {
        menuX = px
        menuY = py
        open = true
    }

    function close() {
        if (!open)
            return
        open = false
        closed()
    }

    Theme {
        id: theme
        dark: root.darkMode
    }

    anchors.fill: parent
    visible: open
    focus: open
    z: 45

    Keys.onEscapePressed: (event) => {
        event.accepted = true
        close()
    }

    onOpenChanged: {
        if (open) {
            menuCard.scale = 0.94
            popAnim.restart()
            Qt.callLater(() => {
                if (root.open)
                    root.forceActiveFocus()
            })
        }
    }

    NumberAnimation {
        id: popAnim
        target: menuCard
        property: "scale"
        from: 0.94; to: 1.0
        duration: theme.normalMs
        easing.type: Easing.OutBack
        easing.overshoot: 1.1
    }

    // Outside click dismiss catcher
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onPressed: root.close()
    }

    Item {
        id: menuCard
        width: root.menuWidth
        height: contentCol.implicitHeight + root.menuPadding * 2
        x: Math.max(8, Math.min(root.width - width - 8, root.menuX))
        y: Math.max(8, Math.min(root.height - height - 8, root.menuY))
        transformOrigin: Item.Top

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onClicked: {}
        }

        PfGlass {
            anchors.fill: parent
            darkMode: root.darkMode
            mode: root.surfaceMode
            menuSurface: true
            glassRadius: root.menuRadius
            shadowStrength: 0.65
        }

        ColumnLayout {
            id: contentCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: root.menuPadding
            spacing: 2
        }
    }
}
