import QtQuick

Item {
    id: root
    property bool darkMode: true
    required property string glyph
    // "md" (34) | "sm" (28) | "big" (42)
    property string size: "md"
    property real customDiameter: 0
    property real iconSize: size === "sm" ? 15 : (size === "big" ? 18 : 17)
    property bool glassy: false
    property bool active: false
    property bool danger: false
    property string tooltipText: ""
    property color customInk: "transparent"
    property bool hasCustomInk: false

    signal clicked()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property real diameter: customDiameter > 0
        ? customDiameter
        : (size === "sm" ? 28 : (size === "big" ? 42 : 34))

    readonly property color resolvedInk: {
        if (hasCustomInk)
            return customInk
        if (danger && hoverHandler.hovered)
            return theme.err
        if (active)
            return theme.accent
        if (glassy || hoverHandler.hovered)
            return theme.ink
        return theme.muted
    }

    implicitWidth: diameter
    implicitHeight: diameter
    width: diameter
    height: diameter
    opacity: enabled ? 1.0 : 0.42
    activeFocusOnTab: enabled

    Accessible.role: Accessible.Button
    Accessible.name: tooltipText.length > 0 ? tooltipText : glyph

    Keys.onReturnPressed: if (enabled) root.clicked()
    Keys.onEnterPressed: if (enabled) root.clicked()
    Keys.onSpacePressed: if (enabled) root.clicked()

    PfGlass {
        visible: root.glassy
        anchors.fill: parent
        darkMode: root.darkMode
        mode: "overlay"
        strong: hoverHandler.hovered && root.enabled
        glassRadius: height * 0.5
        shadowStrength: 0.22
        hasCustomGradient: true
        customColorA: root.active
            ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.20)
            : (hoverHandler.hovered && root.enabled ? theme.gs1 : theme.g1)
        customColorB: root.active
            ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.14)
            : (hoverHandler.hovered && root.enabled ? theme.gs2 : theme.g2)
    }

    Rectangle {
        visible: !root.glassy && (root.active || (hoverHandler.hovered && root.enabled))
        anchors.fill: parent
        radius: height * 0.5
        color: root.danger && hoverHandler.hovered
            ? Qt.rgba(theme.err.r, theme.err.g, theme.err.b, 0.16)
            : (root.active
                ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.16)
                : theme.g1)
    }

    Rectangle {
        visible: root.activeFocus
        anchors.fill: parent
        anchors.margins: -2
        radius: height * 0.5
        color: "transparent"
        border.width: 1.5
        border.color: theme.accent
    }

    HomeIcon {
        anchors.centerIn: parent
        width: root.iconSize
        height: root.iconSize
        glyph: root.glyph
        ink: root.resolvedInk
        scale: tapArea.pressed ? 0.92 : 1.0
        Behavior on scale { NumberAnimation { duration: 100 } }
    }

    HoverHandler {
        id: hoverHandler
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    MouseArea {
        id: tapArea
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.clicked()
    }

    AppToolTip {
        darkMode: root.darkMode
        visible: hoverHandler.hovered && root.tooltipText.length > 0
        text: root.tooltipText
        delay: 400
    }
}
