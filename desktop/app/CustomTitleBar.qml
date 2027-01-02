import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import Playfast

Item {
    id: bar

    required property WindowChromeController chrome
    required property Window targetWindow
    property string titleText: targetWindow ? targetWindow.title : ""
    property bool showBrandWordmark: false
    property bool sessionBarMode: false
    property bool darkMode: true
    property int barHeight: sessionBarMode ? 42 : 46

    property alias leftContent: leftSlot.data
    property alias centerContent: centerSlot.data
    property alias rightContent: rightSlot.data

    Theme {
        id: theme
        dark: bar.darkMode
    }

    readonly property bool windowActive: chrome ? chrome.active : true
    readonly property color fgColor: windowActive ? theme.ink : theme.muted
    readonly property color mutedFgColor: windowActive ? theme.muted : theme.faint
    readonly property color hoverBg: theme.g1
    readonly property color pressBg: theme.gs1
    readonly property color color: sessionBarMode ? theme.sbarTop : "transparent"

    implicitHeight: barHeight
    height: barHeight

    Component.onCompleted: {
        if (chrome) {
            chrome.titleBarItem = bar
            chrome.maximizeButton = maxButton
            chrome.registerInteractiveItem(minButton)
            chrome.registerInteractiveItem(closeButton)
            chrome.registerInteractiveContainer(leftSlot)
            chrome.registerInteractiveContainer(centerSlot)
            chrome.registerInteractiveContainer(rightSlot)
        }
    }

    // Session top bar (.sbar) glass surface (only visible when a remote session is active)
    Rectangle {
        visible: bar.sessionBarMode
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: theme.sbarTop }
            GradientStop { position: 1.0; color: theme.sbarBot }
        }
    }

    Rectangle {
        visible: bar.sessionBarMode
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: theme.hair
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: bar.sessionBarMode ? 14 : 0
        anchors.rightMargin: bar.sessionBarMode ? 4 : 6
        anchors.topMargin: bar.sessionBarMode ? 0 : 10
        anchors.bottomMargin: bar.sessionBarMode ? 0 : 2
        spacing: 6

        // Session bar compact Playfast mark (.sbar .mark 18x18 r=6)
        PfBrandMark {
            visible: bar.sessionBarMode
            darkMode: bar.darkMode
            markSize: 18
            markRadius: 6
            opacity: bar.windowActive ? 1.0 : 0.65
            Layout.alignment: Qt.AlignVCenter
        }

        RowLayout {
            id: leftSlot
            Layout.fillHeight: true
            spacing: 4
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            RowLayout {
                id: centerSlot
                anchors.centerIn: parent
                height: parent.height
                spacing: 6
            }
        }

        RowLayout {
            id: rightSlot
            Layout.alignment: Qt.AlignVCenter
            spacing: 6
        }

        // Window control buttons (.winctl: 3x 44x32, radius 8)
        Row {
            Layout.alignment: Qt.AlignVCenter
            spacing: 0

            // Minimize
            Rectangle {
                id: minButton
                objectName: "titleBarMinimizeButton"
                width: 44
                height: 32
                radius: theme.rWinBtn
                color: minArea.pressed
                    ? bar.pressBg
                    : (minArea.containsMouse ? bar.hoverBg : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                Rectangle {
                    anchors.centerIn: parent
                    width: 10
                    height: 1.2
                    radius: 0.6
                    color: minArea.containsMouse ? bar.fgColor : bar.mutedFgColor
                }

                MouseArea {
                    id: minArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    onClicked: if (bar.chrome) bar.chrome.minimize()
                }
            }

            // Maximize / Restore (HTMAXBUTTON for native Win11 Snap Layouts)
            Rectangle {
                id: maxButton
                objectName: "titleBarMaximizeButton"
                width: 44
                height: 32
                radius: theme.rWinBtn
                readonly property bool hovered: bar.chrome ? bar.chrome.maximizeHovered : maxFallbackArea.containsMouse
                readonly property bool pressed: bar.chrome ? bar.chrome.maximizePressed : maxFallbackArea.pressed
                readonly property bool isMaximized: bar.chrome ? bar.chrome.maximized : false

                color: pressed
                    ? bar.pressBg
                    : (hovered ? bar.hoverBg : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                Rectangle {
                    visible: !maxButton.isMaximized
                    anchors.centerIn: parent
                    width: 10
                    height: 10
                    radius: 1.8
                    color: "transparent"
                    border.width: 1.2
                    border.color: maxButton.hovered ? bar.fgColor : bar.mutedFgColor
                }

                Item {
                    visible: maxButton.isMaximized
                    anchors.centerIn: parent
                    width: 10
                    height: 10

                    Item {
                        x: 2; y: 0; width: 8; height: 8
                        Rectangle {
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            height: 1.1
                            color: maxButton.hovered ? bar.fgColor : bar.mutedFgColor
                        }
                        Rectangle {
                            anchors.top: parent.top
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            width: 1.1
                            color: maxButton.hovered ? bar.fgColor : bar.mutedFgColor
                        }
                    }

                    Rectangle {
                        x: 0; y: 2; width: 8; height: 8; radius: 1.2
                        color: "transparent"
                        border.width: 1.1
                        border.color: maxButton.hovered ? bar.fgColor : bar.mutedFgColor
                    }
                }

                MouseArea {
                    id: maxFallbackArea
                    anchors.fill: parent
                    enabled: Qt.platform.os !== "windows"
                    hoverEnabled: enabled
                    acceptedButtons: Qt.LeftButton
                    onClicked: if (bar.chrome) bar.chrome.toggleMaximize()
                }
            }

            // Close (.winctl button.x)
            Rectangle {
                id: closeButton
                objectName: "titleBarCloseButton"
                width: 44
                height: 32
                radius: theme.rWinBtn
                color: closeArea.pressed
                    ? "#B02517"
                    : (closeArea.containsMouse ? "#C42B1C" : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                Item {
                    anchors.centerIn: parent
                    width: 10
                    height: 10

                    Rectangle {
                        anchors.centerIn: parent
                        width: 12.5
                        height: 1.3
                        radius: 0.65
                        rotation: 45
                        antialiasing: true
                        color: (closeArea.containsMouse || closeArea.pressed) ? "#FFFFFF" : bar.mutedFgColor
                    }
                    Rectangle {
                        anchors.centerIn: parent
                        width: 12.5
                        height: 1.3
                        radius: 0.65
                        rotation: -45
                        antialiasing: true
                        color: (closeArea.containsMouse || closeArea.pressed) ? "#FFFFFF" : bar.mutedFgColor
                    }
                }

                MouseArea {
                    id: closeArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    onClicked: {
                        if (bar.targetWindow)
                            bar.targetWindow.close()
                    }
                }
            }
        }
    }
}
