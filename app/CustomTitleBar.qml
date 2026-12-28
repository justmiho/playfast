import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import Playfast

Rectangle {
    id: bar

    required property WindowChromeController chrome
    required property Window targetWindow
    property string titleText: targetWindow ? targetWindow.title : ""
    property bool showBrandWordmark: true
    property bool darkMode: true
    property int barHeight: 36

    // 预留给后续美化的自定义控件插槽（放进去的可交互控件会自动避开拖拽区，空白处仍可拖拽/贴边）
    property alias leftContent: leftSlot.data
    property alias centerContent: centerSlot.data
    property alias rightContent: rightSlot.data

    readonly property bool windowActive: chrome ? chrome.active : true
    readonly property color fgColor: {
        if (darkMode)
            return windowActive ? "#e6e6e6" : "#8b8b8b"
        return windowActive ? "#1f1f1f" : "#767676"
    }
    readonly property color hoverBg: darkMode ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.06)
    readonly property color pressBg: darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.11)
    readonly property color borderColor: darkMode ? "transparent" : Qt.rgba(0, 0, 0, 0.08)

    implicitHeight: barHeight
    height: barHeight
    color: darkMode ? "#000000" : "#f3f3f3"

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

    // 底部 1px 柔和分隔线
    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: bar.borderColor
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // 左侧品牌标识（纯展示，保持可拖动窗口）
        RowLayout {
            Layout.leftMargin: 12
            Layout.rightMargin: 8
            Layout.alignment: Qt.AlignVCenter
            spacing: 8

            Image {
                source: "qrc:/icons/ios_icon_1024.png"
                sourceSize.width: 36
                sourceSize.height: 36
                Layout.preferredWidth: 18
                Layout.preferredHeight: 18
                fillMode: Image.PreserveAspectFit
                smooth: true
                mipmap: true
                opacity: bar.windowActive ? 1.0 : 0.65
            }

            // 单路径矢量 wordmark：用 QtQuick.Shapes 直接绘制，无需运行时加载 Qt6Svg.dll / qsvg.dll。
            Item {
                id: brandWordmark
                objectName: "titleBarWordmark"
                readonly property real wordmarkHeight: 12
                readonly property real wordmarkWidth: Math.round(wordmarkHeight * 1019.94 / 98.53)
                visible: bar.showBrandWordmark
                Layout.preferredWidth: wordmarkWidth
                Layout.preferredHeight: wordmarkHeight
                Layout.alignment: Qt.AlignVCenter
                opacity: bar.windowActive ? 1.0 : 0.6
                Accessible.role: Accessible.StaticText
                Accessible.name: bar.titleText

                Shape {
                    width: 1019.94
                    height: 98.53
                    preferredRendererType: Shape.CurveRenderer
                    transform: Scale {
                        xScale: brandWordmark.wordmarkWidth / 1019.94
                        yScale: brandWordmark.wordmarkHeight / 98.53
                    }

                    ShapePath {
                        strokeColor: "transparent"
                        strokeWidth: 0
                        fillColor: bar.darkMode ? "#e6e6e6" : "#1f1f1f"
                        PathSvg {
                            path: "M0 0.07 H72.93 C98.84 0.07 107.99 17.65 107.99 33.3 C107.99 48.94 98.84 66.52 72.93 66.52 H20.48 V98.53 H0 V47.69 H73.73 C82.98 47.69 88.08 42.07 88.08 33.24 C88.08 24.41 82.98 18.79 73.73 18.79 H0 Z M140.56 0.07 H161.59 V79.62 H233.36 L219.95 98.53 H140.56 Z M248.08 98.53 L300.17 9.22 C302.84 4.63 306.25 0 315.13 0 C324.01 0 327.41 4.63 330.09 9.22 L382.18 98.53 H359.05 L315.13 22.58 L271.21 98.53 Z M306.18 69.01 H324.08 L333.61 84.77 H296.65 Z M374.45 0.07 H400.38 L436.49 42.65 L472.59 0.07 H498.7 L446.91 60.74 V98.53 H426.43 V60.74 Z M530.45 0.07 H631.98 L618.3 18.93 H530.45 Z M530.45 45.56 H618.47 L605.4 63.97 H550.96 V98.53 H530.45 Z M634.91 98.53 L687 9.22 C689.68 4.63 693.08 0 701.96 0 C710.84 0 714.25 4.63 716.92 9.22 L769.01 98.53 H745.88 L701.96 22.58 L658.04 98.53 Z M693.01 69.01 H710.91 L720.44 84.77 H683.48 Z M891.91 0.07 L878.69 18.82 H817.15 C809.62 18.82 806 23.85 806 29.56 C806 35.26 809.62 40.3 817.15 40.3 H863.21 C883.88 40.3 895.01 53.52 895.01 69.42 C895.01 85.31 883.88 98.53 863.21 98.53 H785.88 L799.62 79.64 H865.09 C870.8 79.64 875.25 75.07 875.25 69.33 C875.25 63.6 870.8 59.02 865.09 59.02 H817.52 C797.11 59.02 786.12 45.08 786.12 29.55 C786.12 14.01 797.11 0.07 817.52 0.07 Z M910.06 0.07 H1019.94 L1006.81 18.93 H974.03 V98.53 H953.52 V18.93 H910.06 Z"
                        }
                    }
                }
            }

            Text {
                visible: !bar.showBrandWordmark
                text: bar.titleText
                color: bar.fgColor
                font.pixelSize: 13
                font.weight: Font.Medium
                elide: Text.ElideRight
            }
        }

        // 左侧扩展控件槽（后续可放菜单按钮、侧边栏切换等）
        RowLayout {
            id: leftSlot
            Layout.fillHeight: true
            spacing: 4
        }

        // 中间弹性区 + 中央扩展控件槽（后续可放搜索栏/快捷连接胶囊，空白处可拖拽）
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

        // 右侧扩展控件槽（紧邻窗口控制按钮左侧，像 VS Code 的布局图标区）
        RowLayout {
            id: rightSlot
            Layout.fillHeight: true
            Layout.rightMargin: rightSlot.children.length > 0 ? 6 : 0
            spacing: 2
        }

        // 窗口控制按钮组：最小化 / 最大化(还原) / 关闭
        Row {
            Layout.fillHeight: true
            spacing: 0

            // 最小化按钮
            Rectangle {
                id: minButton
                width: 46
                height: bar.height
                color: minArea.pressed
                    ? bar.pressBg
                    : (minArea.containsMouse ? bar.hoverBg : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                Rectangle {
                    anchors.centerIn: parent
                    width: 10
                    height: 1
                    color: bar.fgColor
                }

                MouseArea {
                    id: minArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton
                    onClicked: bar.chrome.minimize()
                }
            }

            // 最大化 / 还原按钮（Windows 上命中 HTMAXBUTTON，悬停原生弹出 Snap Layouts）
            Rectangle {
                id: maxButton
                width: 46
                height: bar.height
                readonly property bool hovered: bar.chrome ? bar.chrome.maximizeHovered : maxFallbackArea.containsMouse
                readonly property bool pressed: bar.chrome ? bar.chrome.maximizePressed : maxFallbackArea.pressed
                readonly property bool isMaximized: bar.chrome ? bar.chrome.maximized : false

                color: pressed
                    ? bar.pressBg
                    : (hovered ? bar.hoverBg : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                // 未最大化图标：10x10 精致微圆角方框
                Rectangle {
                    visible: !maxButton.isMaximized
                    anchors.centerIn: parent
                    width: 10
                    height: 10
                    radius: 1.5
                    color: "transparent"
                    border.width: 1
                    border.color: bar.fgColor
                }

                // 已最大化（还原）图标：双层重叠微圆角方框
                Item {
                    visible: maxButton.isMaximized
                    anchors.centerIn: parent
                    width: 10
                    height: 10

                    // 后层右上偏移轮廓（仅露出顶边与右边）
                    Item {
                        x: 2
                        y: 0
                        width: 8
                        height: 8

                        Rectangle {
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            height: 1
                            color: bar.fgColor
                        }
                        Rectangle {
                            anchors.top: parent.top
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            width: 1
                            color: bar.fgColor
                        }
                    }

                    // 前层完整 8x8 方框
                    Rectangle {
                        x: 0
                        y: 2
                        width: 8
                        height: 8
                        radius: 1
                        color: "transparent"
                        border.width: 1
                        border.color: bar.fgColor
                    }
                }

                // 非 Windows 平台兜底点击（Windows 平台由 WM_NCLBUTTONUP 驱动，不走此 MouseArea）
                MouseArea {
                    id: maxFallbackArea
                    anchors.fill: parent
                    enabled: Qt.platform.os !== "windows"
                    hoverEnabled: enabled
                    acceptedButtons: Qt.LeftButton
                    onClicked: bar.chrome.toggleMaximize()
                }
            }

            // 关闭按钮
            Rectangle {
                id: closeButton
                width: 46
                height: bar.height
                color: closeArea.pressed
                    ? "#b02517"
                    : (closeArea.containsMouse ? "#c42b1c" : "transparent")

                Behavior on color { ColorAnimation { duration: 90 } }

                Item {
                    anchors.centerIn: parent
                    width: 10
                    height: 10

                    Rectangle {
                        anchors.centerIn: parent
                        width: 13
                        height: 1.2
                        radius: 0.6
                        rotation: 45
                        antialiasing: true
                        color: (closeArea.containsMouse || closeArea.pressed) ? "#ffffff" : bar.fgColor
                    }
                    Rectangle {
                        anchors.centerIn: parent
                        width: 13
                        height: 1.2
                        radius: 0.6
                        rotation: -45
                        antialiasing: true
                        color: (closeArea.containsMouse || closeArea.pressed) ? "#ffffff" : bar.fgColor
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
