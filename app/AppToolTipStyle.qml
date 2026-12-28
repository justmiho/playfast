pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// 统一配置当前窗口的全局附加 ToolTip（ToolTip.toolTip），保持圆角与深浅色样式一致。
Item {
    id: styler

    property bool darkMode: Application.styleHints.colorScheme === Qt.ColorScheme.Dark
        || (Application.styleHints.colorScheme === Qt.ColorScheme.Unknown && palette.window.hslLightness < 0.5)
    // 默认用 Popup.Item（零额外顶层窗口 / D3D11 SwapChain）；仅在覆盖嵌入式远程画面 HWND 时显式开启 Popup.Window。
    property bool useWindowPopup: false

    visible: false
    width: 0
    height: 0

    function apply() {
        const tip = ToolTip.toolTip
        if (!tip)
            return
        const fill = styler.darkMode ? "#232329" : "#f4f5f7"
        const border = styler.darkMode ? "#35353f" : "#d5dae3"
        const ink = styler.darkMode ? "#f2f3f6" : "#20252d"
        tip.popupType = styler.useWindowPopup ? Popup.Window : Popup.Item
        tip.margins = 6
        tip.leftPadding = 10
        tip.rightPadding = 10
        tip.topPadding = 6
        tip.bottomPadding = 6
        tip.font.pixelSize = 12
        tip.palette.toolTipBase = fill
        tip.palette.toolTipText = ink
        if (tip.background) {
            tip.background.radius = 8
            tip.background.color = fill
            if (tip.background.border) {
                tip.background.border.width = 1
                tip.background.border.color = border
            }
            for (let i = 0; i < tip.background.children.length; ++i)
                tip.background.children[i].visible = false
        }
        if (tip.contentItem)
            tip.contentItem.color = ink
    }

    onDarkModeChanged: apply()
    onUseWindowPopupChanged: apply()
    Component.onCompleted: apply()
    onWindowChanged: (win) => {
        if (win)
            apply()
    }
}
