import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property bool darkMode: true
    // Array of strings OR { value, label, sublabel?, objectName?, enabled?, selected? }
    property var options: []
    property var currentValue: ""
    property real optionHeight: 34
    property real optionPadding: 14
    property int fontPixelSize: 13
    property bool tabularNums: false
    // docs/design-system.md §3.1: >= 4 items or dynamic lists automatically render as single-row PfSelect dropdown
    property bool dropdown: (options ? options.length : 0) >= 4
    property string placeholderText: qsTr("请选择")
    property bool openUpward: false
    readonly property alias dropdownOpen: selectPopup.visible
    readonly property Item popupContent: selectPopup.contentItem

    signal activated(var value, int index)

    function closeDropdown() {
        if (selectPopup.visible)
            selectPopup.close()
    }

    function ensureOptionVisible(item) {
        if (!item)
            return
        const iy = item.y
        const ih = item.height
        if (iy < popFlick.contentY) {
            popFlick.contentY = Math.max(0, iy)
        } else if (iy + ih > popFlick.contentY + popFlick.height) {
            popFlick.contentY = Math.max(0, Math.min(popFlick.contentHeight - popFlick.height, iy + ih - popFlick.height))
        }
    }

    Theme {
        id: theme
        dark: root.darkMode
    }

    function itemValue(m) {
        return (typeof m === "object" && m !== null && m.value !== undefined) ? m.value : m
    }

    function itemLabel(m) {
        return (typeof m === "object" && m !== null && m.label !== undefined) ? String(m.label) : String(m)
    }

    function itemSub(m) {
        return (typeof m === "object" && m !== null && m.sublabel !== undefined) ? String(m.sublabel) : ""
    }

    function itemSelected(m) {
        if (typeof m === "object" && m !== null && m.selected !== undefined)
            return Boolean(m.selected)
        return itemValue(m) === root.currentValue
    }

    readonly property int selectedIndex: {
        const list = root.options || []
        for (let i = 0; i < list.length; ++i) {
            if (itemSelected(list[i]))
                return i
        }
        return list.length > 0 ? 0 : -1
    }

    readonly property string selectedDisplayText: {
        const list = root.options || []
        if (selectedIndex < 0 || selectedIndex >= list.length)
            return root.placeholderText
        const m = list[selectedIndex]
        const lbl = itemLabel(m)
        const sub = itemSub(m)
        return sub.length > 0 ? (lbl + " · " + sub) : lbl
    }

    implicitWidth: root.dropdown ? 240 : pillFlow.implicitWidth
    implicitHeight: root.dropdown ? 42 : pillFlow.implicitHeight

    // 1) Single-row liquid-glass dropdown mode (`PfSelect`: .sel-btn + .sel-pop)
    Rectangle {
        id: selectTrigger
        visible: root.dropdown
        anchors.fill: parent
        radius: theme.rTask
        color: (selectPopup.visible || triggerHover.hovered) ? theme.fieldFocus : theme.field
        border.width: selectPopup.visible ? 1.5 : 1.0
        border.color: selectPopup.visible
            ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.72)
            : theme.hair
        opacity: root.enabled ? 1.0 : 0.48

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 14
            anchors.rightMargin: 12
            spacing: 10

            Text {
                text: root.selectedDisplayText
                color: (root.options && root.options.length > 0) ? theme.ink : theme.faint
                font.family: theme.uiFont
                font.pixelSize: 13
                font.weight: Font.Medium
                font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                elide: Text.ElideRight
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
            }

            HomeIcon {
                width: 15
                height: 15
                glyph: "chevd"
                ink: selectPopup.visible ? theme.accent : theme.muted
                rotation: selectPopup.visible ? 180 : 0
                Layout.alignment: Qt.AlignVCenter
                Behavior on rotation { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            }
        }

        HoverHandler {
            id: triggerHover
            cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        }

        MouseArea {
            anchors.fill: parent
            enabled: root.enabled && Boolean(root.options && root.options.length > 0)
            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: {
                if (selectPopup.visible)
                    selectPopup.close()
                else {
                    const ov = root.Overlay.overlay
                    if (ov) {
                        const mapped = root.mapToItem(ov, 0, 0)
                        const estH = Math.min(268, popCol.implicitHeight) + 20
                        root.openUpward = (mapped.y + root.height + estH > ov.height && mapped.y >= estH)
                    } else {
                        root.openUpward = false
                    }
                    selectPopup.open()
                }
            }
        }
    }

    Popup {
        id: selectPopup
        x: 0
        y: root.openUpward ? (-height - 6) : (root.height + 6)
        width: Math.max(190, root.width)
        margins: 8
        padding: 6
        modal: false
        dim: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: PfGlass {
            darkMode: root.darkMode
            mode: "overlay"
            strong: true
            menuSurface: true
            glassRadius: theme.rBanner
            shadowStrength: 0.65
        }

        contentItem: Flickable {
            id: popFlick
            implicitWidth: selectPopup.width - 12
            implicitHeight: Math.min(268, popCol.implicitHeight)
            contentWidth: width
            contentHeight: popCol.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: popCol
                width: popFlick.width
                spacing: 2

                Repeater {
                    model: root.dropdown ? root.options : []
                    delegate: Rectangle {
                        id: dropOpt
                        required property var modelData
                        required property int index

                        readonly property var optVal: root.itemValue(modelData)
                        readonly property string optLabel: root.itemLabel(modelData)
                        readonly property string optSub: root.itemSub(modelData)
                        readonly property bool optEnabled: root.enabled && (
                            typeof modelData !== "object" || modelData === null || modelData.enabled === undefined || modelData.enabled
                        )
                        readonly property bool isOn: root.itemSelected(modelData)
                        readonly property alias selected: dropOpt.isOn
                        readonly property alias selectedEff: dropOpt.isOn

                        objectName: (typeof modelData === "object" && modelData !== null && modelData.objectName)
                            ? String(modelData.objectName)
                            : ""
                        width: popCol.width
                        height: Math.max(35, dropLabel.implicitHeight + 12)
                        radius: 10
                        opacity: optEnabled ? 1.0 : 0.42
                        color: isOn
                            ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.13)
                            : (dropHover.hovered && optEnabled ? theme.g1 : "transparent")

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 8

                            Item {
                                width: 15
                                height: 15
                                Layout.alignment: Qt.AlignVCenter

                                HomeIcon {
                                    visible: dropOpt.isOn
                                    anchors.centerIn: parent
                                    width: 14
                                    height: 14
                                    glyph: "check"
                                    ink: theme.accent
                                }
                            }

                            Text {
                                id: dropLabel
                                text: dropOpt.optSub.length > 0 ? (dropOpt.optLabel + " · " + dropOpt.optSub) : dropOpt.optLabel
                                color: dropOpt.isOn ? theme.accent : theme.ink
                                font.family: theme.uiFont
                                font.pixelSize: 13
                                font.weight: dropOpt.isOn ? Font.DemiBold : Font.Medium
                                font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                            }
                        }

                        HoverHandler {
                            id: dropHover
                            cursorShape: dropOpt.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        }

                        MouseArea {
                            anchors.fill: parent
                            enabled: dropOpt.optEnabled
                            cursorShape: dropOpt.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                root.currentValue = dropOpt.optVal
                                selectPopup.close()
                                root.activated(dropOpt.optVal, dropOpt.index)
                            }
                        }
                    }
                }
            }
        }
    }

    // 2) Compact 2-3 option pills when dropdown is false
    Flow {
        id: pillFlow
        visible: !root.dropdown
        width: root.width
        spacing: 8

        Repeater {
            model: root.dropdown ? [] : root.options
            delegate: Item {
                id: optItem
                required property var modelData
                required property int index

                readonly property var optVal: root.itemValue(modelData)
                readonly property string optLabel: root.itemLabel(modelData)
                readonly property string optSub: root.itemSub(modelData)
                readonly property bool optEnabled: root.enabled && (
                    typeof modelData !== "object" || modelData === null || modelData.enabled === undefined || modelData.enabled
                )
                readonly property bool isOn: root.itemSelected(modelData)
                readonly property alias selected: optItem.isOn
                readonly property alias selectedEff: optItem.isOn

                objectName: (typeof modelData === "object" && modelData !== null && modelData.objectName)
                    ? String(modelData.objectName)
                    : ""
                implicitWidth: labelRow.implicitWidth + root.optionPadding * 2
                implicitHeight: root.optionHeight
                width: implicitWidth
                height: implicitHeight
                opacity: optEnabled ? 1.0 : 0.42

                Rectangle {
                    anchors.fill: parent
                    radius: theme.rOpt
                    color: optItem.isOn
                        ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.16)
                        : (hoverHandler.hovered && optItem.optEnabled ? theme.g1 : theme.field)
                    border.width: optItem.isOn ? 1.5 : 1.0
                    border.color: optItem.isOn
                        ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.62)
                        : theme.hair

                    Behavior on color { ColorAnimation { duration: 150 } }
                }

                Row {
                    id: labelRow
                    anchors.centerIn: parent
                    spacing: 4

                    Text {
                        text: optItem.optLabel
                        color: optItem.isOn ? theme.accent : theme.ink
                        font.family: theme.uiFont
                        font.pixelSize: root.fontPixelSize
                        font.weight: Font.DemiBold
                        font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                        anchors.verticalCenter: parent.verticalCenter
                    }

                    Text {
                        visible: optItem.optSub.length > 0
                        text: optItem.optSub
                        color: optItem.isOn ? theme.accent : theme.muted
                        opacity: 0.72
                        font.family: theme.uiFont
                        font.pixelSize: root.fontPixelSize - 1
                        font.weight: Font.Medium
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }

                HoverHandler {
                    id: hoverHandler
                    cursorShape: optItem.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: optItem.optEnabled
                    cursorShape: optItem.optEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: {
                        root.currentValue = optItem.optVal
                        root.activated(optItem.optVal, optItem.index)
                    }
                }
            }
        }
    }
}
