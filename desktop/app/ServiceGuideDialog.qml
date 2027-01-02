import QtQuick
import QtQuick.Layouts

FocusScope {
    id: root

    required property bool darkMode
    property color accent: "#3B8CFF"
    property string serviceInstallState: "not_installed"
    property bool serviceActionBusy: false
    property string serviceActionMessage: ""
    property bool cornerRounded: true

    signal acceptRequested()
    signal dismissRequested()

    Theme {
        id: theme
        dark: root.darkMode
    }

    function focusDefaultAction() {
        acceptButton.forceActiveFocus()
    }

    focus: true

    Keys.onEscapePressed: (event) => {
        event.accepted = true
        if (!root.serviceActionBusy)
            root.dismissRequested()
    }

    Rectangle {
        anchors.fill: parent
        radius: root.cornerRounded ? 12 : 0
        color: theme.scrim
    }

    MouseArea {
        objectName: "serviceGuideBackdropArea"
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onClicked: {
            if (!root.serviceActionBusy)
                root.dismissRequested()
        }
    }

    Item {
        id: guideCard
        objectName: "serviceGuideCard"
        width: Math.min(460, Math.max(320, root.width - 36))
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
            mode: "backdrop"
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
                objectName: "serviceGuideTitle"
                text: qsTr("启用系统服务")
                color: theme.ink
                font.family: theme.uiFont
                font.pixelSize: theme.sizeDlgTitle
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 18
                spacing: 10

                Repeater {
                    model: [
                        { icon: "shield", text: qsTr("可操作管理员窗口和锁屏") },
                        { icon: "power",  text: qsTr("只需授权一次，开机自动运行") },
                        { icon: "key",    text: qsTr("控制码和配对码保持不变") }
                    ]
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 12

                        Rectangle {
                            width: 32
                            height: 32
                            radius: 10
                            color: theme.field
                            border.width: 1
                            border.color: theme.hair
                            Layout.alignment: Qt.AlignTop

                            HomeIcon {
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                glyph: modelData.icon
                                ink: theme.ink
                            }
                        }

                        Text {
                            text: modelData.text
                            color: theme.ink
                            font.family: theme.uiFont
                            font.pixelSize: 13
                            lineHeight: 1.45
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                        }
                    }
                }
            }

            Text {
                objectName: "serviceGuideFeedback"
                visible: root.serviceActionBusy || root.serviceActionMessage.trim().length > 0
                text: root.serviceActionMessage.trim().length > 0
                    ? root.serviceActionMessage.trim()
                    : qsTr("正在请求管理员权限…")
                color: root.serviceActionBusy ? theme.faint : theme.err
                font.family: theme.uiFont
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.topMargin: 14
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 22
                spacing: 10

                Item { Layout.fillWidth: true }

                PfButton {
                    id: dismissButton
                    objectName: "dismissServiceGuideButton"
                    darkMode: root.darkMode
                    kind: "glass"
                    size: "sm"
                    enabled: !root.serviceActionBusy
                    text: qsTr("暂不")
                    onClicked: root.dismissRequested()
                }

                PfButton {
                    id: acceptButton
                    objectName: "acceptServiceGuideButton"
                    darkMode: root.darkMode
                    kind: "cta"
                    size: "sm"
                    enabled: !root.serviceActionBusy
                    busy: root.serviceActionBusy
                    text: root.serviceActionBusy
                        ? qsTr("正在启用…")
                        : (root.serviceInstallState === "stopped" ? qsTr("启动服务") : qsTr("启用"))
                    onClicked: root.acceptRequested()
                }
            }
        }
    }
}
