import QtQuick
import QtQuick.Layouts

FocusScope {
    id: root

    required property bool darkMode
    property color accent: "#3B8CFF"
    property string remoteLabel: ""
    property string remotePlatform: ""
    property string remoteStatus: ""
    property bool remoteConnected: false
    property bool cornerRounded: true

    signal cancelRequested()
    signal confirmRequested()

    Theme {
        id: theme
        dark: root.darkMode
    }

    function platformGlyph(platform) {
        const value = platform ? String(platform).trim().toLowerCase() : ""
        if (value === "windows" || value === "win" || value === "win32")
            return "windows"
        if (value === "macos" || value === "mac" || value === "osx" || value === "darwin" || value === "apple")
            return "macos"
        if (value === "android")
            return "android"
        if (value === "ios" || value === "ipados" || value === "iphoneos")
            return "ios"
        return "device"
    }

    function focusDefaultAction() {
        cancelButton.forceActiveFocus()
    }

    focus: true

    Keys.onEscapePressed: (event) => {
        event.accepted = true
        root.cancelRequested()
    }

    Rectangle {
        anchors.fill: parent
        radius: root.cornerRounded ? 12 : 0
        color: theme.scrim
    }

    MouseArea {
        objectName: "closeRemoteBackdropArea"
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onClicked: root.cancelRequested()
    }

    Item {
        id: dialogCard
        objectName: "closeRemoteConfirmCard"
        width: Math.min(420, Math.max(300, root.width - 36))
        height: contentCol.implicitHeight + 48
        anchors.centerIn: parent

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onClicked: {}
        }

        PfGlass {
            anchors.fill: parent
            darkMode: root.darkMode
            mode: "overlay"
            strong: true
            glassRadius: theme.rDlg
            shadowStrength: 0.72
        }

        ColumnLayout {
            id: contentCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 24
            spacing: 0

            Text {
                objectName: "closeRemoteConfirmTitle"
                text: qsTr("断开远程连接")
                color: theme.ink
                font.family: theme.uiFont
                font.pixelSize: theme.sizeDlgTitle
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            Text {
                objectName: "closeRemoteConfirmMessage"
                text: root.remoteConnected ? qsTr("确定断开当前连接？") : qsTr("确定取消当前连接？")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 13
                lineHeight: 1.55
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.topMargin: 6
            }

            // Inset device summary card
            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: 16
                implicitHeight: summaryRow.implicitHeight + 24
                radius: 16
                color: theme.field
                border.width: 1
                border.color: theme.hair

                RowLayout {
                    id: summaryRow
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    spacing: 12

                    Rectangle {
                        width: 40
                        height: 40
                        radius: theme.rGly
                        color: theme.field
                        border.width: 1
                        border.color: theme.hair

                        HomeIcon {
                            objectName: "closeRemoteConfirmDeviceIcon"
                            anchors.centerIn: parent
                            width: 18
                            height: 18
                            glyph: root.platformGlyph(root.remotePlatform)
                            ink: theme.ink
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        Text {
                            objectName: "closeRemoteConfirmLabel"
                            text: root.remoteLabel.length ? root.remoteLabel : qsTr("远程画面")
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }

                        Text {
                            objectName: "closeRemoteConfirmStatus"
                            text: root.remoteConnected
                                ? qsTr("已连接")
                                : (root.remoteStatus.length ? root.remoteStatus : qsTr("正在连接…"))
                            color: theme.muted
                            font.family: theme.uiFont
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 22
                spacing: 10

                Item { Layout.fillWidth: true }

                PfButton {
                    id: cancelButton
                    objectName: "cancelCloseRemoteButton"
                    darkMode: root.darkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("取消")
                    onClicked: root.cancelRequested()
                }

                PfButton {
                    id: confirmButton
                    objectName: "confirmCloseRemoteButton"
                    darkMode: root.darkMode
                    kind: "cta"
                    danger: true
                    size: "sm"
                    text: root.remoteConnected ? qsTr("断开连接") : qsTr("确认关闭")
                    onClicked: root.confirmRequested()
                }
            }
        }
    }
}
