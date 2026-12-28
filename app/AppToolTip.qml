pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ToolTip {
    id: tip

    property bool darkMode: Application.styleHints.colorScheme === Qt.ColorScheme.Dark
        || (Application.styleHints.colorScheme === Qt.ColorScheme.Unknown && palette.window.hslLightness < 0.5)
    property bool useWindowPopup: Qt.platform.pluginName !== "offscreen"

    readonly property color fillColor: darkMode ? "#232329" : "#f4f5f7"
    readonly property color borderColor: darkMode ? "#35353f" : "#d5dae3"
    readonly property color textColor: darkMode ? "#f2f3f6" : "#20252d"

    popupType: useWindowPopup ? Popup.Window : Popup.Item
    margins: 6
    leftPadding: 10
    rightPadding: 10
    topPadding: 6
    bottomPadding: 6

    contentItem: Text {
        text: tip.text
        font.family: tip.font.family
        font.pixelSize: 12
        wrapMode: Text.Wrap
        color: tip.textColor
    }

    background: Rectangle {
        radius: 8
        color: tip.fillColor
        border.width: 1
        border.color: tip.borderColor
    }
}
