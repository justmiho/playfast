pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

// 统一中文圆角输入框右键菜单，视觉规范与 HomePage 的“我的设备”卡片右键菜单保持完全一致。
T.Menu {
    id: menu
    objectName: "textContextMenu"

    required property T.TextField targetField
    property bool darkMode: Application.styleHints.colorScheme === Qt.ColorScheme.Dark
        || (Application.styleHints.colorScheme === Qt.ColorScheme.Unknown && palette.window.hslLightness < 0.5)

    readonly property color popupBg: darkMode ? "#1b1b20" : "#ffffff"
    readonly property color popupBorder: darkMode ? "#32323b" : "#d5dae3"
    readonly property color ink: darkMode ? "#f2f3f6" : "#20252d"
    readonly property color mutedInk: darkMode ? "#a7a9b4" : "#5d6572"
    readonly property color shortcutInk: Qt.alpha(mutedInk, 0.85)
    readonly property color disabledInk: Qt.alpha(ink, darkMode ? 0.34 : 0.38)
    readonly property color separatorColor: darkMode ? "#2c2c35" : "#e6e9f0"
    readonly property color hoverBg: darkMode ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.06)
    readonly property color pressBg: darkMode ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(0, 0, 0, 0.11)

    readonly property bool isPassword: targetField ? targetField.echoMode !== TextInput.Normal : false
    readonly property bool hasSelection: targetField ? targetField.selectionStart !== targetField.selectionEnd : false
    readonly property bool canEdit: targetField ? (!targetField.readOnly && targetField.enabled) : false

    popupType: Popup.Item
    padding: 5
    margins: 8
    modal: true
    dim: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    T.Overlay.modal: Item {}
    T.Overlay.modeless: Item {}

    function runAction(fn) {
        if (!menu.targetField)
            return
        fn()
        menu.targetField.forceActiveFocus()
    }

    Connections {
        target: menu.targetField
        function onVisibleChanged() {
            if (!menu.targetField.visible && menu.visible)
                menu.close()
        }
    }

    background: Rectangle {
        implicitWidth: 186
        radius: 10
        color: menu.popupBg
        border.width: 1
        border.color: menu.popupBorder
    }

    contentItem: ListView {
        implicitHeight: contentHeight
        model: menu.contentModel
        spacing: 2
        interactive: Window.window
            ? contentHeight + menu.topPadding + menu.bottomPadding > menu.height
            : false
        clip: true
        currentIndex: menu.currentIndex
    }

    component ContextActionItem: T.MenuItem {
        id: item
        required property string glyph
        property string shortcutText: ""

        implicitWidth: Math.max(176, actionRow.implicitWidth + leftPadding + rightPadding)
        implicitHeight: 32
        leftPadding: 10
        rightPadding: 12
        topPadding: 0
        bottomPadding: 0
        hoverEnabled: true
        Accessible.name: text

        background: Rectangle {
            radius: 6
            color: item.enabled
                ? (item.down ? menu.pressBg : ((item.hovered || item.highlighted) ? menu.hoverBg : "transparent"))
                : "transparent"
        }

        contentItem: RowLayout {
            id: actionRow
            spacing: 8

            HomeIcon {
                Layout.alignment: Qt.AlignVCenter
                width: 15
                height: 15
                glyph: item.glyph
                ink: item.enabled ? menu.ink : menu.disabledInk
            }

            Text {
                Layout.alignment: Qt.AlignVCenter
                text: item.text
                color: item.enabled ? menu.ink : menu.disabledInk
                font.pixelSize: 13
                font.weight: Font.Medium
            }

            Item { Layout.fillWidth: true }

            Text {
                visible: item.shortcutText.length > 0
                Layout.alignment: Qt.AlignVCenter
                text: item.shortcutText
                color: item.enabled ? menu.shortcutInk : menu.disabledInk
                font.pixelSize: 11
            }
        }

        HoverHandler {
            cursorShape: item.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        }
    }

    component ContextSeparator: T.MenuSeparator {
        implicitWidth: 176
        implicitHeight: 7
        leftPadding: 8
        rightPadding: 8
        topPadding: 3
        bottomPadding: 3
        contentItem: Rectangle {
            implicitHeight: 1
            color: menu.separatorColor
        }
        background: Item {}
    }

    ContextActionItem {
        objectName: "contextUndo"
        text: qsTr("撤销")
        glyph: "undo"
        shortcutText: "Ctrl+Z"
        enabled: menu.canEdit && Boolean(menu.targetField && menu.targetField.canUndo)
        onTriggered: menu.runAction(() => menu.targetField.undo())
    }

    ContextActionItem {
        objectName: "contextRedo"
        text: qsTr("重做")
        glyph: "redo"
        shortcutText: "Ctrl+Y"
        enabled: menu.canEdit && Boolean(menu.targetField && menu.targetField.canRedo)
        onTriggered: menu.runAction(() => menu.targetField.redo())
    }

    ContextSeparator {}

    ContextActionItem {
        objectName: "contextCut"
        text: qsTr("剪切")
        glyph: "cut"
        shortcutText: "Ctrl+X"
        enabled: menu.canEdit && menu.hasSelection && !menu.isPassword
        onTriggered: menu.runAction(() => menu.targetField.cut())
    }

    ContextActionItem {
        objectName: "contextCopy"
        text: qsTr("复制")
        glyph: "copy"
        shortcutText: "Ctrl+C"
        enabled: menu.hasSelection && !menu.isPassword
        onTriggered: menu.runAction(() => menu.targetField.copy())
    }

    ContextActionItem {
        objectName: "contextPaste"
        text: qsTr("粘贴")
        glyph: "paste"
        shortcutText: "Ctrl+V"
        enabled: menu.canEdit && Boolean(menu.targetField && menu.targetField.canPaste)
        onTriggered: menu.runAction(() => menu.targetField.paste())
    }

    ContextActionItem {
        objectName: "contextDelete"
        text: qsTr("删除")
        glyph: "trash"
        shortcutText: "Del"
        enabled: menu.canEdit && menu.hasSelection
        onTriggered: menu.runAction(() => menu.targetField.remove(menu.targetField.selectionStart, menu.targetField.selectionEnd))
    }

    ContextSeparator {}

    ContextActionItem {
        objectName: "contextSelectAll"
        text: qsTr("全选")
        glyph: "select-all"
        shortcutText: "Ctrl+A"
        enabled: Boolean(menu.targetField && menu.targetField.length > 0
                         && (menu.targetField.selectionStart !== 0 || menu.targetField.selectionEnd !== menu.targetField.length))
        onTriggered: menu.runAction(() => menu.targetField.selectAll())
    }
}
