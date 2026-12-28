pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

FocusScope {
    id: dialog

    required property bool darkMode
    required property color accent
    property string remoteLabel: ""
    property string remotePlatform: ""
    property string remoteStatus: ""
    property bool remoteConnected: false
    property bool cornerRounded: true

    signal cancelRequested()
    signal confirmRequested()

    readonly property color panel: darkMode ? "#19191c" : "#ffffff"
    readonly property color inset: darkMode ? "#202024" : "#f6f7fa"
    readonly property color well: darkMode ? "#131315" : "#f1f3f7"
    readonly property color line: darkMode ? "#303036" : "#dce0e6"
    readonly property color ink: darkMode ? "#f2f3f6" : "#20252d"
    readonly property color muted: darkMode ? "#a7a9b4" : "#5d6572"
    readonly property color localButtonHover: darkMode ? "#2a2a30" : "#e7ebf1"
    readonly property color dangerInk: darkMode ? "#ff7b72" : "#c6372c"
    readonly property color dangerFill: darkMode ? "#cf3d32" : "#c9372c"
    readonly property color dangerHover: darkMode ? "#dc4b40" : "#d84439"
    readonly property color dangerDown: darkMode ? "#b53228" : "#b02d23"
    readonly property color backdropColor: darkMode ? Qt.rgba(0, 0, 0, 0.56) : Qt.rgba(0, 0, 0, 0.34)
    readonly property string displayLabel: remoteLabel.length ? remoteLabel : qsTr("远程画面")
    readonly property string displayStatus: remoteStatus.length
        ? remoteStatus
        : (remoteConnected ? qsTr("已连接") : qsTr("正在连接…"))

    function focusDefaultAction() {
        cancelCloseButton.forceActiveFocus(Qt.PopupFocusReason)
    }

    function platformGlyph(platform) {
        const value = platform ? String(platform).trim().toLowerCase() : ""
        if (value === "windows" || value === "win" || value === "win32")
            return "windows"
        if (value === "macos" || value === "mac" || value === "osx" || value === "darwin")
            return "macos"
        if (value === "android")
            return "android"
        if (value === "ios" || value === "ipados" || value === "iphoneos")
            return "ios"
        return "device"
    }

    Keys.onEscapePressed: dialog.cancelRequested()

    Rectangle {
        id: backdrop
        objectName: "closeRemoteConfirmBackdrop"
        anchors.fill: parent
        radius: dialog.cornerRounded ? 8 : 0
        color: dialog.backdropColor

        MouseArea {
            objectName: "closeRemoteConfirmBackdropArea"
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: dialog.cancelRequested()
        }
    }

    Rectangle {
        id: card
        objectName: "closeRemoteConfirmCard"
        anchors.centerIn: parent
        width: Math.min(380, Math.max(260, dialog.width - 36))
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
                    implicitWidth: 36
                    implicitHeight: 36
                    radius: 10
                    color: Qt.alpha(dialog.dangerFill, dialog.darkMode ? 0.16 : 0.11)

                    HomeIcon {
                        anchors.centerIn: parent
                        width: 17
                        height: 17
                        glyph: "close"
                        ink: dialog.dangerInk
                    }
                }

                Text {
                    objectName: "closeRemoteConfirmTitle"
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: qsTr("断开远程连接")
                    color: dialog.ink
                    font.pixelSize: 17
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
            }

            Text {
                objectName: "closeRemoteConfirmMessage"
                Layout.topMargin: 14
                Layout.fillWidth: true
                text: dialog.remoteConnected
                    ? qsTr("确定要关闭当前远程画面并断开连接吗？")
                    : qsTr("当前正在建立远程连接，确定要关闭并取消本次连接吗？")
                color: dialog.muted
                font.pixelSize: 13
                lineHeight: 1.4
                wrapMode: Text.Wrap
            }

            Rectangle {
                Layout.topMargin: 12
                Layout.fillWidth: true
                implicitHeight: summaryRow.implicitHeight + 20
                radius: 10
                color: dialog.inset
                border.width: 1
                border.color: dialog.line

                RowLayout {
                    id: summaryRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.topMargin: 10
                    anchors.bottomMargin: 10
                    spacing: 10

                    Rectangle {
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 32
                        implicitHeight: 32
                        radius: 8
                        color: dialog.well
                        border.color: dialog.line

                        HomeIcon {
                            objectName: "closeRemoteConfirmDeviceIcon"
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            glyph: dialog.platformGlyph(dialog.remotePlatform)
                            ink: dialog.ink
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 2

                        Text {
                            objectName: "closeRemoteConfirmLabel"
                            Layout.fillWidth: true
                            text: dialog.displayLabel
                            color: dialog.ink
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }

                        Text {
                            objectName: "closeRemoteConfirmStatus"
                            Layout.fillWidth: true
                            text: dialog.displayStatus
                            color: dialog.muted
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }
                }
            }

            RowLayout {
                Layout.topMargin: 18
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: cancelCloseButton
                    objectName: "cancelCloseRemoteButton"
                    implicitWidth: 84
                    implicitHeight: 36
                    hoverEnabled: true
                    focusPolicy: Qt.TabFocus
                    KeyNavigation.tab: confirmCloseButton
                    KeyNavigation.backtab: confirmCloseButton
                    text: qsTr("取消")
                    contentItem: Text {
                        text: cancelCloseButton.text
                        color: dialog.ink
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: cancelCloseButton.down
                               ? dialog.localButtonHover
                               : (cancelCloseButton.hovered ? dialog.inset : dialog.well)
                        border.width: 1
                        border.color: cancelCloseButton.visualFocus ? dialog.accent : dialog.line
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: dialog.cancelRequested()
                }

                Button {
                    id: confirmCloseButton
                    objectName: "confirmCloseRemoteButton"
                    readonly property color fill: down
                                                  ? dialog.dangerDown
                                                  : (hovered ? dialog.dangerHover : dialog.dangerFill)
                    implicitWidth: 92
                    implicitHeight: 36
                    hoverEnabled: true
                    focusPolicy: Qt.TabFocus
                    KeyNavigation.tab: cancelCloseButton
                    KeyNavigation.backtab: cancelCloseButton
                    text: dialog.remoteConnected ? qsTr("断开连接") : qsTr("确认关闭")
                    contentItem: Text {
                        text: confirmCloseButton.text
                        color: "#ffffff"
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 9
                        color: confirmCloseButton.fill
                        border.width: confirmCloseButton.visualFocus ? 1 : 0
                        border.color: dialog.ink
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: dialog.confirmRequested()
                }
            }
        }
    }
}
