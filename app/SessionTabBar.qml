import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: tabBar

    required property bool darkMode
    required property color accent
    property bool windowActive: true
    property bool useWindowPopup: false
    property string activeTab: "home"
    property bool settingsOpen: false
    property string remoteLabel: ""
    property string remotePlatform: ""
    property bool remoteConnected: false
    property bool remoteFrameReady: false
    property string remoteStatus: ""
    property string remoteStats: ""

    signal homeTabClicked()
    signal remoteTabClicked()
    signal closeRemoteRequested()

    readonly property bool homeActive: !settingsOpen && activeTab === "home"
    readonly property bool remoteActive: !settingsOpen && activeTab === "remote"
    readonly property color activeBg: darkMode ? "#1c1c20" : "#ffffff"
    readonly property color activeBorder: darkMode ? "#303036" : "#d8dce3"
    readonly property color hoverBg: darkMode ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.06)
    readonly property color pressBg: darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.11)
    readonly property color activeInk: darkMode
        ? (windowActive ? "#f2f3f6" : "#a8a9b2")
        : (windowActive ? "#181c22" : "#6c737f")
    readonly property color inactiveInk: darkMode
        ? (windowActive ? "#a7a9b4" : "#6f717c")
        : (windowActive ? "#5a6270" : "#8b929e")
    readonly property color dividerColor: darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.12)
    readonly property color connectedDot: darkMode ? "#67da96" : "#167642"
    readonly property color connectingDot: darkMode ? "#f5c542" : "#b47800"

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

    spacing: 4

    AppToolTipStyle { darkMode: tabBar.darkMode }

    // 品牌字标与标签页之间的柔和分隔线
    Rectangle {
        Layout.alignment: Qt.AlignVCenter
        Layout.leftMargin: 2
        Layout.rightMargin: 4
        implicitWidth: 1
        implicitHeight: 14
        color: tabBar.dividerColor
    }

    // Tab 1：房子图标 + 首页
    Rectangle {
        id: homeTab
        objectName: "titleBarHomeTab"
        property bool hitTestInteractive: true
        Layout.alignment: Qt.AlignVCenter
        implicitWidth: homeRow.implicitWidth + 20
        implicitHeight: 28
        radius: 7
        color: homeArea.pressed
            ? tabBar.pressBg
            : (tabBar.homeActive
                ? tabBar.activeBg
                : (homeArea.containsMouse ? tabBar.hoverBg : "transparent"))
        border.width: tabBar.homeActive ? 1 : 0
        border.color: tabBar.activeBorder

        Behavior on color { ColorAnimation { duration: 90 } }

        RowLayout {
            id: homeRow
            anchors.centerIn: parent
            spacing: 6

            HomeIcon {
                objectName: "titleBarHomeTabIcon"
                Layout.alignment: Qt.AlignVCenter
                width: 14
                height: 14
                glyph: "home"
                ink: tabBar.homeActive ? tabBar.activeInk : tabBar.inactiveInk
            }

            Text {
                objectName: "titleBarHomeTabLabel"
                Layout.alignment: Qt.AlignVCenter
                text: qsTr("首页")
                font.pixelSize: 12
                font.weight: tabBar.homeActive ? Font.DemiBold : Font.Normal
                color: tabBar.homeActive ? tabBar.activeInk : tabBar.inactiveInk
            }
        }

        Rectangle {
            visible: tabBar.homeActive
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 1
            width: 16
            height: 2
            radius: 1
            color: tabBar.accent
        }

        MouseArea {
            id: homeArea
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.PointingHandCursor
            onClicked: tabBar.homeTabClicked()
        }
    }

    // Tab 2：当前远程画面
    Rectangle {
        id: remoteTab
        objectName: "titleBarRemoteTab"
        property bool hitTestInteractive: true
        Layout.alignment: Qt.AlignVCenter
        implicitWidth: Math.min(240, Math.max(118, remoteRow.implicitWidth + 16))
        implicitHeight: 28
        radius: 7
        color: remoteArea.pressed && !closeArea.containsMouse
            ? tabBar.pressBg
            : (tabBar.remoteActive
                ? tabBar.activeBg
                : ((remoteArea.containsMouse || closeArea.containsMouse) ? tabBar.hoverBg : "transparent"))
        border.width: tabBar.remoteActive ? 1 : 0
        border.color: tabBar.activeBorder

        Behavior on color { ColorAnimation { duration: 90 } }

        MouseArea {
            id: remoteArea
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.PointingHandCursor
            onClicked: tabBar.remoteTabClicked()
        }

        RowLayout {
            id: remoteRow
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 6
            spacing: 6

            HomeIcon {
                objectName: "titleBarRemoteTabIcon"
                Layout.alignment: Qt.AlignVCenter
                width: 14
                height: 14
                glyph: tabBar.platformGlyph(tabBar.remotePlatform)
                ink: tabBar.remoteActive ? tabBar.activeInk : tabBar.inactiveInk
            }

            Text {
                objectName: "titleBarRemoteTabLabel"
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                text: tabBar.remoteLabel.length ? tabBar.remoteLabel : qsTr("远程画面")
                elide: Text.ElideRight
                font.pixelSize: 12
                font.weight: tabBar.remoteActive ? Font.DemiBold : Font.Normal
                color: tabBar.remoteActive ? tabBar.activeInk : tabBar.inactiveInk
            }

            Rectangle {
                id: closeTabButton
                objectName: "closeRemoteTabButton"
                property bool hitTestInteractive: true
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: 20
                implicitHeight: 20
                radius: 5
                color: closeArea.pressed
                    ? tabBar.pressBg
                    : (closeArea.containsMouse ? tabBar.hoverBg : "transparent")

                HomeIcon {
                    anchors.centerIn: parent
                    width: 11
                    height: 11
                    glyph: "close"
                    ink: closeArea.containsMouse ? tabBar.activeInk : tabBar.inactiveInk
                }

                MouseArea {
                    id: closeArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    cursorShape: Qt.PointingHandCursor
                    onClicked: tabBar.closeRemoteRequested()
                }

                AppToolTip {
                    objectName: "closeRemoteTabToolTip"
                    darkMode: tabBar.darkMode
                    useWindowPopup: tabBar.useWindowPopup
                    visible: closeArea.containsMouse
                    delay: 450
                    text: qsTr("断开远程连接")
                    y: parent.height + 6
                }
            }
        }

        Rectangle {
            visible: tabBar.remoteActive
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 1
            width: 18
            height: 2
            radius: 1
            color: tabBar.accent
        }

        AppToolTip {
            objectName: "remoteTabToolTip"
            darkMode: tabBar.darkMode
            useWindowPopup: tabBar.useWindowPopup
            visible: remoteArea.containsMouse && !closeArea.containsMouse
            delay: 500
            y: parent.height + 6
            text: tabBar.remoteStats.length
                ? ((tabBar.remoteLabel.length ? tabBar.remoteLabel + "\n" : "") + tabBar.remoteStats)
                : (tabBar.remoteStatus.length ? tabBar.remoteStatus : (tabBar.remoteLabel || qsTr("远程画面")))
        }
    }
}
