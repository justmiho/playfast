import QtQuick
import QtQuick.Layouts
import QtQuick.Effects

FocusScope {
    id: root
    property bool darkMode: true
    property bool open: false
    property real dialogWidth: 420
    property string title: ""
    property string description: ""
    property bool showCloseButton: false
    property string closeButtonObjectName: "dialogCloseButton"
    property bool closeOnScrim: true
    property bool closeBlocked: false
    property string surfaceMode: "backdrop"
    property Item backdropSource: null

    default property alias bodyData: bodyCol.data
    property alias actionsData: actionsRow.data
    property bool hasActions: true

    signal closed()

    function requestClose() {
        if (closeBlocked)
            return
        open = false
        closed()
    }

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property bool hardwareGpu: GraphicsInfo.api !== GraphicsInfo.Software
        && Qt.platform.pluginName !== "offscreen"

    anchors.fill: parent
    visible: open
    focus: open
    z: 40

    Keys.onEscapePressed: (event) => {
        event.accepted = true
        requestClose()
    }

    onOpenChanged: {
        if (open) {
            cardWrap.scale = 0.94
            cardWrap.translateY = 8
            popAnim.restart()
            Qt.callLater(() => {
                if (root.open && !root.activeFocus)
                    root.forceActiveFocus()
            })
        }
    }

    ParallelAnimation {
        id: popAnim
        NumberAnimation {
            target: cardWrap
            property: "scale"
            from: 0.94; to: 1.0
            duration: theme.popMs
            easing.type: Easing.OutBack
            easing.overshoot: 1.15
        }
        NumberAnimation {
            target: cardWrap
            property: "translateY"
            from: 8; to: 0
            duration: theme.normalMs
            easing.type: Easing.OutCubic
        }
    }

    // Optional blurred backdrop behind scrim in "backdrop" mode
    Loader {
        anchors.fill: parent
        active: root.open && root.surfaceMode === "backdrop" && root.hardwareGpu && root.backdropSource !== null
        sourceComponent: Item {
            anchors.fill: parent
            ShaderEffectSource {
                id: scrimSrc
                anchors.fill: parent
                sourceItem: root.backdropSource
                live: true
                hideSource: false
                visible: false
            }
            MultiEffect {
                anchors.fill: parent
                source: scrimSrc
                autoPaddingEnabled: false
                blurEnabled: true
                blurMax: 24
                blur: 0.65
                saturation: 0.15
            }
        }
    }

    // Scrim dimmer
    Rectangle {
        anchors.fill: parent
        color: theme.scrim
    }

    // Scrim click catcher
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: (wheel) => { wheel.accepted = true }
        onClicked: {
            if (root.closeOnScrim)
                root.requestClose()
        }
    }

    // Dialog glass card (.glass.strong.dlg)
    Item {
        id: cardWrap
        property real translateY: 0
        width: Math.min(root.dialogWidth, Math.max(280, root.width - 36))
        height: innerCol.implicitHeight + 48
        anchors.centerIn: parent
        anchors.verticalCenterOffset: translateY

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onClicked: {}
        }

        PfGlass {
            anchors.fill: parent
            darkMode: root.darkMode
            mode: root.surfaceMode === "overlay" ? "overlay" : "backdrop"
            strong: true
            glassRadius: theme.rDlg
            shadowStrength: 0.72
        }

        PfIconButton {
            objectName: root.closeButtonObjectName
            visible: root.showCloseButton && !root.closeBlocked
            darkMode: root.darkMode
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.topMargin: 14
            anchors.rightMargin: 14
            size: "sm"
            iconSize: 16
            glyph: "x"
            tooltipText: qsTr("关闭")
            z: 2
            onClicked: root.requestClose()
        }

        ColumnLayout {
            id: innerCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 24
            spacing: 0

            Text {
                visible: root.title.length > 0
                text: root.title
                color: theme.ink
                font.family: theme.uiFont
                font.pixelSize: theme.sizeDlgTitle
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.rightMargin: root.showCloseButton ? 28 : 0
            }

            Text {
                visible: root.description.length > 0
                text: root.description
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 13
                lineHeight: 1.5
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.topMargin: 6
            }

            ColumnLayout {
                id: bodyCol
                Layout.fillWidth: true
                spacing: 0
            }

            RowLayout {
                id: actionsRow
                visible: root.hasActions && actionsRow.children.length > 0
                Layout.fillWidth: true
                Layout.topMargin: 22
                spacing: 10
            }
        }
    }
}
