import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import QtQuick.Effects

Item {
    id: root
    property bool darkMode: true
    // "cta" | "glass" | "link"
    property string kind: "glass"
    // "md" (48) | "sm" (36) | "mini" (30)
    property string size: "md"
    property bool danger: false
    property bool wide: false
    property bool busy: false
    property string text: ""
    property string iconGlyph: ""
    property string trailingGlyph: ""
    property real iconSize: size === "mini" ? 14 : (size === "sm" ? 15 : 17)
    property string tooltipText: ""
    property color linkColor: "transparent"
    property bool hasCustomLinkColor: false
    property bool tabularNums: false

    signal clicked()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property bool interactive: root.enabled && !root.busy
    readonly property real targetHeight: {
        if (kind === "link")
            return contentRow.implicitHeight + 4
        if (size === "mini")
            return 30
        if (size === "sm")
            return 36
        return 48
    }
    readonly property real horizPad: {
        if (kind === "link")
            return 2
        if (size === "mini")
            return kind === "cta" ? 14 : 12
        if (size === "sm")
            return kind === "cta" ? 16 : 15
        return kind === "cta" ? 26 : 22
    }
    readonly property real fontPx: {
        if (kind === "link")
            return theme.sizeLabel
        if (size === "mini")
            return theme.sizeLabel
        if (size === "sm")
            return kind === "cta" ? theme.sizeBody : 13
        return kind === "cta" ? theme.sizeInput : theme.sizeMd
    }

    readonly property color fgColor: {
        if (kind === "cta")
            return theme.accentInk
        if (kind === "link")
            return hasCustomLinkColor ? linkColor : (danger ? theme.err : theme.accent)
        return danger ? theme.err : theme.ink
    }

    implicitWidth: contentRow.implicitWidth + horizPad * 2
    implicitHeight: targetHeight
    Layout.fillWidth: wide
    opacity: (!root.enabled && !root.busy) ? 0.42 : 1.0
    activeFocusOnTab: root.enabled

    Accessible.role: Accessible.Button
    Accessible.name: root.text

    Keys.onReturnPressed: if (root.interactive) root.clicked()
    Keys.onEnterPressed: if (root.interactive) root.clicked()
    Keys.onSpacePressed: if (root.interactive) root.clicked()

    Item {
        id: bodyWrap
        anchors.fill: parent
        y: (hoverHandler.hovered && root.interactive && root.kind !== "link" && !tapArea.pressed) ? -1 : 0
        scale: (tapArea.pressed && root.interactive) ? 0.97 : 1.0

        Behavior on y { NumberAnimation { duration: theme.fastMs; easing.type: Easing.OutCubic } }
        Behavior on scale { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }

        // Soft GPU Gaussian CTA glow shadow matching CSS `0 10px 26px -4px rgba(10,122,255,.45)` (Qt 6.8+ compatible)
        Loader {
            active: root.kind === "cta"
                && root.enabled
                && GraphicsInfo.api !== GraphicsInfo.Software
                && Qt.platform.pluginName !== "offscreen"
                && parent.width > 2 && parent.height > 2
            x: -24
            y: -18
            width: parent.width + 48
            height: parent.height + 44
            sourceComponent: Item {
                anchors.fill: parent
                Item {
                    id: ctaGlowItem
                    anchors.fill: parent
                    Rectangle {
                        x: 28
                        y: 25
                        width: Math.max(0, bodyWrap.width - 8)
                        height: Math.max(0, bodyWrap.height - 2)
                        radius: height * 0.5
                        color: root.danger
                            ? Qt.rgba(theme.errFill.r, theme.errFill.g, theme.errFill.b, root.darkMode ? 0.46 : 0.36)
                            : Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, root.darkMode ? 0.48 : 0.38)
                    }
                }
                ShaderEffectSource {
                    id: ctaGlowSource
                    anchors.fill: parent
                    sourceItem: ctaGlowItem
                    hideSource: true
                    visible: false
                    live: true
                }
                MultiEffect {
                    anchors.fill: parent
                    source: ctaGlowSource
                    autoPaddingEnabled: false
                    blurEnabled: true
                    blurMax: 28
                    blur: 0.88
                }
            }
        }

        // CTA gradient pill
        Shape {
            visible: root.kind === "cta" && parent.width > 1 && parent.height > 1
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true

            ShapePath {
                strokeWidth: 1
                strokeColor: Qt.rgba(1, 1, 1, 0.38)
                fillGradient: LinearGradient {
                    x1: 0
                    y1: 0
                    x2: 0
                    y2: bodyWrap.height
                    GradientStop {
                        position: 0.0
                        color: !root.enabled && !root.busy
                            ? "#788090"
                            : (root.danger ? theme.errTop : theme.accentTop)
                    }
                    GradientStop {
                        position: 0.52
                        color: !root.enabled && !root.busy
                            ? "#646B7A"
                            : (root.danger ? theme.errFill : theme.accent)
                    }
                    GradientStop {
                        position: 1.0
                        color: !root.enabled && !root.busy
                            ? "#565D6B"
                            : (root.danger
                                ? Qt.darker(theme.errFill, 1.08)
                                : Qt.rgba(
                                    theme.accent.r * 0.7 + theme.accent2.r * 0.3,
                                    theme.accent.g * 0.7 + theme.accent2.g * 0.3,
                                    theme.accent.b * 0.7 + theme.accent2.b * 0.3,
                                    1.0))
                    }
                }
                PathRectangle {
                    x: 0.5
                    y: 0.5
                    width: Math.max(0, bodyWrap.width - 1)
                    height: Math.max(0, bodyWrap.height - 1)
                    radius: Math.max(0, (bodyWrap.height - 1) * 0.5)
                }
            }
        }

        // Glass secondary pill (.gbtn)
        PfGlass {
            visible: root.kind === "glass"
            anchors.fill: parent
            darkMode: root.darkMode
            mode: "overlay"
            strong: hoverHandler.hovered && root.interactive
            glassRadius: height * 0.5
            shadowStrength: 0.25
            hasCustomGradient: true
            customColorA: hoverHandler.hovered && root.interactive ? theme.gs1 : theme.g1
            customColorB: hoverHandler.hovered && root.interactive ? theme.gs2 : theme.g2
        }

        // Keyboard focus ring
        Rectangle {
            visible: root.activeFocus
            anchors.fill: parent
            anchors.margins: -2
            radius: height * 0.5
            color: "transparent"
            border.width: 1.5
            border.color: theme.accent
        }

        RowLayout {
            id: contentRow
            anchors.centerIn: parent
            spacing: root.size === "mini" ? 6 : 8

            PfSpinner {
                visible: root.busy
                size: root.iconSize
                spinColor: root.fgColor
                Layout.alignment: Qt.AlignVCenter
            }

            HomeIcon {
                visible: !root.busy && root.iconGlyph.length > 0
                width: root.iconSize
                height: root.iconSize
                glyph: root.iconGlyph
                ink: root.fgColor
                Layout.alignment: Qt.AlignVCenter
            }

            Text {
                visible: root.text.length > 0
                text: root.text
                color: root.fgColor
                font.family: theme.uiFont
                font.pixelSize: root.fontPx
                font.weight: root.kind === "cta" ? Font.DemiBold : Font.DemiBold
                font.underline: root.kind === "link" && hoverHandler.hovered && root.interactive
                font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                Layout.alignment: Qt.AlignVCenter
            }

            HomeIcon {
                visible: !root.busy && root.trailingGlyph.length > 0
                width: root.iconSize
                height: root.iconSize
                glyph: root.trailingGlyph
                ink: root.fgColor
                Layout.alignment: Qt.AlignVCenter
            }
        }
    }

    HoverHandler {
        id: hoverHandler
        cursorShape: root.interactive ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    MouseArea {
        id: tapArea
        anchors.fill: parent
        enabled: root.interactive
        cursorShape: root.interactive ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.clicked()
    }

    AppToolTip {
        darkMode: root.darkMode
        visible: hoverHandler.hovered && root.tooltipText.length > 0
        text: root.tooltipText
        delay: 400
    }
}
