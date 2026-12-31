pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

FocusScope {
    id: dialog

    required property bool darkMode
    required property color accent
    property string serviceInstallState: "not_installed"
    property bool serviceActionBusy: false
    property string serviceActionMessage: ""
    property bool cornerRounded: true

    signal acceptRequested()
    signal dismissRequested()

    readonly property color panel: darkMode ? "#19191c" : "#ffffff"
    readonly property color inset: darkMode ? "#202024" : "#f6f7fa"
    readonly property color well: darkMode ? "#131315" : "#f1f3f7"
    readonly property color line: darkMode ? "#303036" : "#dce0e6"
    readonly property color ink: darkMode ? "#f2f3f6" : "#20252d"
    readonly property color muted: darkMode ? "#a7a9b4" : "#5d6572"
    readonly property color localButtonHover: darkMode ? "#2a2a30" : "#e7ebf1"
    readonly property color success: darkMode ? "#67da96" : "#167642"
    readonly property color warning: darkMode ? "#ffab9b" : "#ac392d"
    readonly property color backdropColor: darkMode ? Qt.rgba(0, 0, 0, 0.56) : Qt.rgba(0, 0, 0, 0.34)
    readonly property color accentInk: contrastingInk(accent)
    readonly property bool isStoppedService: serviceInstallState === "stopped"

    function contrastingInk(fill: color): color {
        const linear = value => value <= 0.04045 ? value / 12.92 : Math.pow((value + 0.055) / 1.055, 2.4)
        const luminance = 0.2126 * linear(fill.r) + 0.7152 * linear(fill.g) + 0.0722 * linear(fill.b)
        return luminance > 0.179 ? "black" : "white"
    }

    function focusDefaultAction() {
        acceptServiceGuideButton.forceActiveFocus(Qt.PopupFocusReason)
    }

    Keys.onEscapePressed: {
        if (!dialog.serviceActionBusy)
            dialog.dismissRequested()
    }

    Rectangle {
        id: backdrop
        objectName: "serviceGuideBackdrop"
        anchors.fill: parent
        radius: dialog.cornerRounded ? 8 : 0
        color: dialog.backdropColor

        MouseArea {
            objectName: "serviceGuideBackdropArea"
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: {
                if (!dialog.serviceActionBusy)
                    dialog.dismissRequested()
            }
        }
    }

    Rectangle {
        id: card
        objectName: "serviceGuideCard"
        anchors.centerIn: parent
        width: Math.min(448, Math.max(300, dialog.width - 36))
        height: dialogCol.implicitHeight + 44
        radius: 16
        color: dialog.panel
        border.width: 1
        border.color: dialog.line

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: (mouse) => { mouse.accepted = true }
        }

        ColumnLayout {
            id: dialogCol
            anchors.fill: parent
            anchors.margins: 22
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 38
                    implicitHeight: 38
                    radius: 10
                    color: Qt.alpha(dialog.accent, dialog.darkMode ? 0.18 : 0.12)

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 18
                        height: 18
                        glyph: "windows"
                        ink: dialog.accent
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        objectName: "serviceGuideTitle"
                        Layout.fillWidth: true
                        text: qsTr("开启管理员窗口与后台被控权限")
                        color: dialog.ink
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }

                    Text {
                        objectName: "serviceGuideBadge"
                        Layout.fillWidth: true
                        text: qsTr("绿色便携版 · 首次运行引导（后续持久化记忆）")
                        color: dialog.muted
                        font.pixelSize: 12
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: 16
                radius: 12
                color: dialog.inset
                border.width: 1
                border.color: dialog.line
                implicitHeight: bulletsCol.implicitHeight + 24

                ColumnLayout {
                    id: bulletsCol
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 8

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("• 解决 WeGame、任务管理器、安装程序及 UAC 弹窗的 Windows UIPI 拦截（含 AI 助手操作）")
                        color: dialog.ink
                        font.pixelSize: 13
                        lineHeight: 1.35
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("• 安装并启用 PlayfastService 系统后台服务，只需本次 UAC 授权，重启电脑后自动生效")
                        color: dialog.ink
                        font.pixelSize: 13
                        lineHeight: 1.35
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("• 保留当前控制码与配对码；选择“暂不启用”后续不再弹窗，随时可在「设置」中开启")
                        color: dialog.muted
                        font.pixelSize: 12
                        lineHeight: 1.35
                        wrapMode: Text.Wrap
                    }
                }
            }

            Text {
                id: feedbackText
                objectName: "serviceGuideFeedback"
                Layout.fillWidth: true
                Layout.topMargin: visible ? 12 : 0
                visible: dialog.serviceActionMessage.length > 0
                text: dialog.serviceActionMessage
                font.pixelSize: 12
                wrapMode: Text.Wrap
                color: (dialog.serviceActionMessage.indexOf("失败") >= 0
                        || dialog.serviceActionMessage.indexOf("取消") >= 0
                        || dialog.serviceActionMessage.indexOf("未成功") >= 0)
                    ? dialog.warning
                    : (dialog.serviceActionMessage.indexOf("完成") >= 0 ? dialog.success : dialog.muted)
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 18
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: dismissServiceGuideButton
                    objectName: "dismissServiceGuideButton"
                    enabled: !dialog.serviceActionBusy
                    implicitHeight: 36
                    leftPadding: 16
                    rightPadding: 16
                    hoverEnabled: true
                    text: qsTr("暂不启用")
                    contentItem: Text {
                        text: dismissServiceGuideButton.text
                        color: dismissServiceGuideButton.enabled ? dialog.ink : dialog.muted
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: !dismissServiceGuideButton.enabled
                            ? dialog.well
                            : (dismissServiceGuideButton.down
                                ? dialog.well
                                : (dismissServiceGuideButton.hovered ? dialog.localButtonHover : "transparent"))
                        border.width: 1
                        border.color: dismissServiceGuideButton.visualFocus ? dialog.accent : dialog.line
                    }
                    onClicked: dialog.dismissRequested()
                }

                Button {
                    id: acceptServiceGuideButton
                    objectName: "acceptServiceGuideButton"
                    enabled: !dialog.serviceActionBusy
                    implicitHeight: 36
                    leftPadding: 18
                    rightPadding: 18
                    hoverEnabled: true
                    text: dialog.serviceActionBusy
                        ? qsTr("授权并启用中…")
                        : (dialog.isStoppedService ? qsTr("立即启动服务") : qsTr("立即启用（推荐）"))
                    contentItem: Text {
                        text: acceptServiceGuideButton.text
                        color: acceptServiceGuideButton.enabled ? dialog.accentInk : dialog.muted
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: !acceptServiceGuideButton.enabled
                            ? dialog.well
                            : (acceptServiceGuideButton.down
                                ? Qt.darker(dialog.accent, 1.15)
                                : (acceptServiceGuideButton.hovered ? Qt.lighter(dialog.accent, 1.08) : dialog.accent))
                        border.width: acceptServiceGuideButton.visualFocus ? 1 : 0
                        border.color: dialog.ink
                    }
                    onClicked: dialog.acceptRequested()
                }
            }
        }
    }
}
