import QtQuick
import QtQuick.Layouts

// Liquid Glass Task History Window (aiHistory: 520px .glass.strong.dlg).
Window {
    id: histWin
    objectName: "agentHistoryWindow"
    required property var agent
    required property bool darkMode

    title: qsTr("历史记录")
    width: 520
    height: 460
    minimumWidth: 420
    minimumHeight: 340
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowSystemMenuHint | Qt.WindowCloseButtonHint
    color: "transparent"

    Theme {
        id: theme
        dark: histWin.darkMode
    }

    Shortcut {
        sequence: "Escape"
        onActivated: histWin.close()
    }

    readonly property var taskList: (histWin.agent && histWin.agent.tasks) ? histWin.agent.tasks : []

    Item {
        anchors.fill: parent

        PfWallpaper {
            id: histWall
            anchors.fill: parent
            darkMode: histWin.darkMode
            blobScale: 0.65
        }

        // Outer glass frame
        PfGlass {
            anchors.fill: parent
            darkMode: histWin.darkMode
            mode: "backdrop"
            strong: true
            backdropSource: histWall
            glassRadius: 24
            dropShadow: false
        }

        // Drag handle across header
        MouseArea {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 54
            acceptedButtons: Qt.LeftButton
            onPressed: histWin.startSystemMove()
        }

        PfIconButton {
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.topMargin: 14
            anchors.rightMargin: 14
            darkMode: histWin.darkMode
            size: "sm"
            iconSize: 16
            glyph: "x"
            tooltipText: qsTr("关闭")
            z: 2
            onClicked: histWin.close()
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 0

            Text {
                text: qsTr("历史记录")
                color: theme.ink
                font.family: theme.uiFont
                font.pixelSize: theme.sizeDlgTitle
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 8
                Layout.bottomMargin: 14
                spacing: 8

                Text {
                    text: qsTr("共 %1 条任务").arg(histWin.taskList.length)
                    color: theme.muted
                    font.family: theme.uiFont
                    font.pixelSize: 12
                    font.features: ({ "tnum": 1 })
                }

                Item { Layout.fillWidth: true }

                PfButton {
                    darkMode: histWin.darkMode
                    kind: "glass"
                    size: "mini"
                    enabled: histWin.taskList.length > 0
                    text: qsTr("清除已完成")
                    onClicked: {
                        if (histWin.agent && typeof histWin.agent.clearCompletedTasks === "function")
                            histWin.agent.clearCompletedTasks()
                    }
                }
            }

            // Empty state (.inset)
            Rectangle {
                visible: histWin.taskList.length === 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 16
                color: theme.field
                border.width: 1
                border.color: theme.hair

                Text {
                    anchors.centerIn: parent
                    text: qsTr("暂无任务记录")
                    color: theme.faint
                    font.family: theme.uiFont
                    font.pixelSize: 13
                }
            }

            // Scrollable task list
            Flickable {
                id: taskFlick
                visible: histWin.taskList.length > 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: tasksCol.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                ColumnLayout {
                    id: tasksCol
                    width: taskFlick.width
                    spacing: 6

                    Repeater {
                        model: histWin.taskList
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool isActive: String(modelData.state) === "active"
                            readonly property bool isDone: String(modelData.state) === "done"

                            Layout.fillWidth: true
                            implicitHeight: rowCol.implicitHeight + 20
                            radius: theme.rTask
                            color: theme.field
                            border.width: 1
                            border.color: theme.hair

                            ColumnLayout {
                                id: rowCol
                                anchors.fill: parent
                                anchors.topMargin: 10
                                anchors.bottomMargin: 10
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                spacing: 6

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 12

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2

                                        Text {
                                            text: String(modelData.title || "")
                                            textFormat: Text.PlainText
                                            color: theme.ink
                                            font.family: theme.uiFont
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                            Layout.fillWidth: true
                                        }

                                        Text {
                                            text: isActive ? qsTr("进行中") : (isDone ? qsTr("已完成") : qsTr("已停止"))
                                            color: isActive ? theme.accent : (isDone ? theme.ok : theme.muted)
                                            font.family: theme.uiFont
                                            font.pixelSize: 12
                                        }
                                    }

                                    PfButton {
                                        darkMode: histWin.darkMode
                                        kind: "glass"
                                        size: "mini"
                                        danger: isActive
                                        text: isActive ? qsTr("停止") : qsTr("重新运行")
                                        onClicked: {
                                            if (!histWin.agent)
                                                return
                                            if (isActive)
                                                histWin.agent.stopTask(false)
                                            else
                                                histWin.agent.rerunTask(String(modelData.title || ""))
                                        }
                                    }
                                }

                                Repeater {
                                    model: (modelData.notes && modelData.notes.length > 0) ? modelData.notes : []
                                    delegate: Text {
                                        required property var modelData
                                        text: "•  " + String(modelData)
                                        textFormat: Text.PlainText
                                        color: theme.muted
                                        font.family: theme.uiFont
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 18

                Item { Layout.fillWidth: true }

                PfButton {
                    objectName: "agentHistoryCloseBtn"
                    darkMode: histWin.darkMode
                    kind: "glass"
                    size: "sm"
                    text: qsTr("关闭")
                    onClicked: histWin.close()
                }
            }
        }
    }
}
