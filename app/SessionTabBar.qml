import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: tabBar

    required property bool darkMode
    property color accent: "#3B8CFF"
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

    Theme {
        id: theme
        dark: tabBar.darkMode
    }

    readonly property bool homeActive: !settingsOpen && activeTab === "home"
    readonly property bool remoteActive: !settingsOpen && activeTab === "remote"
    readonly property color activeInk: windowActive ? theme.ink : theme.muted
    readonly property color inactiveInk: windowActive ? theme.muted : theme.faint
    readonly property color hoverBg: darkMode ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.05)
    readonly property color pressBg: darkMode ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(0, 0, 0, 0.09)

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

    implicitWidth: tabsTrack.implicitWidth + 4
    implicitHeight: 34

    // .tabs pill container (padding: 3px, radius: 999px, rgba(127,127,127,0.12))
    Rectangle {
        id: tabsTrack
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 4
        implicitWidth: tabsRow.implicitWidth + 6
        implicitHeight: 34
        width: implicitWidth
        height: 34
        radius: 999
        color: Qt.rgba(0.5, 0.5, 0.5, 0.14)

        RowLayout {
            id: tabsRow
            anchors.centerIn: parent
            spacing: 4

            // Tab 1: Home (.tab)
            Item {
                id: homeTab
                objectName: "titleBarHomeTab"
                property bool hitTestInteractive: true
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: homeRow.implicitWidth + 22
                implicitHeight: 28

                PfGlass {
                    visible: tabBar.homeActive
                    anchors.fill: parent
                    darkMode: tabBar.darkMode
                    mode: "overlay"
                    strong: true
                    glassRadius: 999
                    dropShadow: !tabBar.darkMode
                    shadowStrength: 0.2
                    hasCustomGradient: !tabBar.darkMode
                    customColorA: "#FFFFFFFF"
                    customColorB: "#F8FFFFFF"
                }

                Rectangle {
                    visible: !tabBar.homeActive && (homeArea.containsMouse || homeArea.pressed)
                    anchors.fill: parent
                    radius: 999
                    color: homeArea.pressed ? tabBar.pressBg : tabBar.hoverBg
                }

                RowLayout {
                    id: homeRow
                    anchors.centerIn: parent
                    spacing: 7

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
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        color: tabBar.homeActive ? tabBar.activeInk : tabBar.inactiveInk
                    }
                }

                MouseArea {
                    id: homeArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        tabBar.settingsOpen = false
                        tabBar.homeTabClicked()
                    }
                }
            }

            // Tab 2: Remote Session (.tab)
            Item {
                id: remoteTab
                objectName: "titleBarRemoteTab"
                property bool hitTestInteractive: true
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: Math.min(240, Math.max(114, remoteRow.implicitWidth + 22))
                implicitHeight: 28

                PfGlass {
                    visible: tabBar.remoteActive
                    anchors.fill: parent
                    darkMode: tabBar.darkMode
                    mode: "overlay"
                    strong: true
                    glassRadius: 999
                    dropShadow: !tabBar.darkMode
                    shadowStrength: 0.2
                    hasCustomGradient: !tabBar.darkMode
                    customColorA: "#FFFFFFFF"
                    customColorB: "#F8FFFFFF"
                }

                Rectangle {
                    visible: !tabBar.remoteActive && (remoteArea.containsMouse || closeArea.containsMouse || remoteArea.pressed)
                    anchors.fill: parent
                    radius: 999
                    color: (remoteArea.pressed && !closeArea.containsMouse) ? tabBar.pressBg : tabBar.hoverBg
                }

                MouseArea {
                    id: remoteArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        tabBar.settingsOpen = false
                        tabBar.remoteTabClicked()
                    }
                }

                RowLayout {
                    id: remoteRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 7

                    HomeIcon {
                        objectName: "titleBarRemoteTabIcon"
                        Layout.alignment: Qt.AlignVCenter
                        width: 13
                        height: 13
                        glyph: tabBar.platformGlyph(tabBar.remotePlatform)
                        ink: tabBar.remoteActive ? tabBar.activeInk : tabBar.inactiveInk
                    }

                    Text {
                        objectName: "titleBarRemoteTabLabel"
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        text: tabBar.remoteLabel.length ? tabBar.remoteLabel : qsTr("远程画面")
                        elide: Text.ElideRight
                        font.family: theme.uiFont
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        color: tabBar.remoteActive ? tabBar.activeInk : tabBar.inactiveInk
                    }

                    PfSpinner {
                        visible: !tabBar.remoteFrameReady
                        size: 13
                        strokeWidth: 1.8
                        spinColor: tabBar.remoteActive ? tabBar.activeInk : tabBar.inactiveInk
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Rectangle {
                        id: closeTabButton
                        objectName: "closeRemoteTabButton"
                        property bool hitTestInteractive: true
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 18
                        implicitHeight: 18
                        radius: 9
                        color: closeArea.pressed
                            ? Qt.rgba(1, 0.31, 0.24, 0.42)
                            : (closeArea.containsMouse ? Qt.rgba(1, 0.31, 0.24, 0.28) : "transparent")

                        HomeIcon {
                            anchors.centerIn: parent
                            width: 10
                            height: 10
                            glyph: "close"
                            ink: closeArea.containsMouse ? tabBar.activeInk : tabBar.inactiveInk
                            opacity: closeArea.containsMouse ? 1.0 : 0.72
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
                            text: qsTr("断开")
                            y: parent.height + 6
                        }
                    }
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
    }
}
