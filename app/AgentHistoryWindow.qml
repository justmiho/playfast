import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Upstream-faithful Full Task History window.
Window {
    id: histWin
    objectName: "agentHistoryWindow"
    required property var agent
    required property bool darkMode

    title: qsTr("MiniSkydive 历史记录")
    width: 540
    height: 440
    minimumWidth: 420
    minimumHeight: 320
    // WS_SYSMENU (WindowSystemMenuHint) is required on Win32 for the native titlebar close button.
    flags: Qt.Window | Qt.WindowTitleHint | Qt.WindowSystemMenuHint | Qt.WindowCloseButtonHint | Qt.WindowStaysOnTopHint
    color: darkMode ? "#151820" : "#F9FBFF"

    readonly property color cardBg: darkMode ? "#222733" : "#FFFFFF"
    readonly property color fieldBg: darkMode ? "#1C212C" : "#F1F5FB"
    readonly property color borderColor: darkMode ? "#3C434F" : "#D9E3F1"
    readonly property color fgColor: darkMode ? "#FFFFFF" : "#293F59"
    readonly property color secondaryColor: darkMode ? "#A8B6CC" : "#47607D"
    readonly property color blueColor: darkMode ? "#0A84FF" : "#007AFF"

    Shortcut {
        sequence: "Escape"
        onActivated: histWin.close()
    }

    component HistBtn: Rectangle {
        property string labelText: ""
        property bool subtle: false
        signal triggered()
        implicitHeight: 28
        implicitWidth: Math.max(54, hbLbl.implicitWidth + 20)
        radius: 14
        color: hbMa.containsMouse
            ? Qt.alpha(histWin.fgColor, 0.12)
            : (subtle ? "transparent" : histWin.fieldBg)
        border.width: subtle ? 0 : 1
        border.color: histWin.borderColor
        Label {
            id: hbLbl
            anchors.centerIn: parent
            text: parent.labelText
            color: parent.subtle ? histWin.blueColor : histWin.fgColor
            font.pixelSize: 12
            font.weight: Font.Medium
        }
        MouseArea {
            id: hbMa
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: parent.triggered()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                text: qsTr("共 %1 条任务").arg(histWin.agent ? histWin.agent.tasks.length : 0)
                color: histWin.fgColor
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }
            Item { Layout.fillWidth: true }
            HistBtn {
                labelText: qsTr("清除已完成")
                visible: Boolean(histWin.agent && histWin.agent.tasks.length > 0)
                onTriggered: if (histWin.agent) histWin.agent.clearCompletedTasks()
            }
            HistBtn {
                objectName: "agentHistoryCloseBtn"
                labelText: qsTr("关闭")
                onTriggered: histWin.close()
            }
        }

        // Empty state
        Item {
            visible: !histWin.agent || histWin.agent.tasks.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width, 380)
                spacing: 6
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    text: qsTr("暂无任务历史")
                    color: histWin.fgColor
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: qsTr("说出或输入指令后，执行步骤与结果会记录在这里。")
                    color: histWin.secondaryColor
                    font.pixelSize: 13
                }
            }
        }

        // Task list
        ScrollView {
            visible: Boolean(histWin.agent && histWin.agent.tasks.length > 0)
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            ColumnLayout {
                width: Math.max(200, histWin.width - 44)
                spacing: 10
                Repeater {
                    model: histWin.agent ? histWin.agent.tasks : []
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: taskCol.implicitHeight + 22
                        radius: 14
                        color: histWin.cardBg
                        border.width: 1
                        border.color: histWin.borderColor

                        ColumnLayout {
                            id: taskCol
                            anchors.fill: parent
                            anchors.margins: 11
                            spacing: 6
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.title || ""
                                    textFormat: Text.PlainText
                                    color: histWin.fgColor
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.Wrap
                                }
                                HistBtn {
                                    subtle: true
                                    labelText: modelData.state === "active" ? qsTr("停止") : qsTr("重新运行")
                                    onTriggered: {
                                        if (!histWin.agent) return
                                        if (modelData.state === "active") histWin.agent.stopTask(false)
                                        else histWin.agent.rerunTask(modelData.title)
                                    }
                                }
                                Rectangle {
                                    radius: 10
                                    implicitHeight: 22
                                    implicitWidth: stLbl.implicitWidth + 16
                                    readonly property color stColor: modelData.state === "active" ? "#0A84FF"
                                        : (modelData.state === "done" ? "#10B981" : "#FF375F")
                                    color: Qt.alpha(stColor, 0.15)
                                    Label {
                                        id: stLbl
                                        anchors.centerIn: parent
                                        text: modelData.state === "active" ? qsTr("进行中")
                                            : (modelData.state === "done" ? qsTr("已完成") : qsTr("已停止"))
                                        color: parent.stColor
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                }
                            }
                            Repeater {
                                model: modelData.notes || []
                                Label {
                                    Layout.fillWidth: true
                                    text: "•  " + modelData
                                    textFormat: Text.PlainText
                                    color: histWin.secondaryColor
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
