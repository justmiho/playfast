import QtQuick
import QtQuick.Shapes
import QtQuick.Effects

Item {
    id: root
    readonly property real rimW: root.customBorderWidth > 0 ? root.customBorderWidth : (root.rimVisible ? 1.0 : 0.0)
    property bool darkMode: true
    // Surface mode: "backdrop" | "overlay" | "crystal" | "inset"
    // Note: "overlay" strictly disables any backdrop blur for surfaces over D3D11 WS_CHILD video.
    property string mode: "backdrop"
    property bool strong: false
    property bool menuSurface: false
    property bool lockbarSurface: false
    property real glassRadius: 26
    property bool dropShadow: mode !== "inset"
    property real shadowStrength: strong ? 0.52 : 0.36
    property bool rimVisible: mode !== "inset"
    property bool sheenVisible: mode !== "inset" && !menuSurface
    property Item backdropSource: null
    property color customColorA: "transparent"
    property color customColorB: "transparent"
    property bool hasCustomGradient: false
    property color customBorderColor: "transparent"
    property real customBorderWidth: 0

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property real effRadius: Math.min(glassRadius, Math.min(width, height) * 0.5)
    readonly property bool hardwareGpu: GraphicsInfo.api !== GraphicsInfo.Software
        && Qt.platform.pluginName !== "offscreen"
    readonly property bool canBlurBackdrop: mode === "backdrop"
        && hardwareGpu
        && backdropSource !== null
        && width > 2 && height > 2

    readonly property color gradA: {
        if (hasCustomGradient)
            return customColorA
        if (mode === "inset")
            return theme.field
        if (lockbarSurface)
            return theme.lockbarA
        if (menuSurface)
            return theme.menuBg
        if (mode === "overlay")
            return theme.overlayA
        if (mode === "crystal")
            return theme.crystalA
        return strong ? theme.gs1 : theme.g1
    }

    readonly property color gradB: {
        if (hasCustomGradient)
            return customColorB
        if (mode === "inset")
            return theme.field
        if (lockbarSurface)
            return theme.lockbarB
        if (menuSurface)
            return theme.menuBg
        if (mode === "overlay")
            return theme.overlayB
        if (mode === "crystal")
            return theme.crystalB
        return strong ? theme.gs2 : theme.g2
    }

    // Soft outer drop shadow (works in both GPU and software offscreen modes)
    Rectangle {
        visible: root.dropShadow && root.width > 0 && root.height > 0
        x: -2
        y: 6
        width: root.width + 4
        height: root.height + 6
        radius: root.effRadius + 3
        color: Qt.rgba(0, 0, 0, (root.darkMode ? 0.30 : 0.10) * root.shadowStrength)
        z: -3
    }
    Rectangle {
        visible: root.dropShadow && root.width > 0 && root.height > 0
        x: 0
        y: 2
        width: root.width
        height: root.height + 2
        radius: root.effRadius + 1
        color: Qt.rgba(0, 0, 0, (root.darkMode ? 0.24 : 0.08) * root.shadowStrength)
        z: -2
    }

    // Optional real-time backdrop blur when backdropSource is supplied in "backdrop" mode
    Loader {
        anchors.fill: parent
        active: root.canBlurBackdrop
        z: -1
        sourceComponent: Item {
            anchors.fill: parent
            ShaderEffectSource {
                id: capturedBg
                anchors.fill: parent
                sourceItem: root.backdropSource
                live: true
                hideSource: false
                sourceRect: {
                    if (!root.backdropSource)
                        return Qt.rect(0, 0, root.width, root.height)
                    const pt = root.mapToItem(root.backdropSource, 0, 0)
                    return Qt.rect(pt.x, pt.y, root.width, root.height)
                }
            }
            Rectangle {
                id: blurMask
                anchors.fill: parent
                radius: root.effRadius
                visible: false
                layer.enabled: true
            }
            MultiEffect {
                anchors.fill: parent
                source: capturedBg
                autoPaddingEnabled: false
                blurEnabled: true
                blurMax: 44
                blur: 0.85
                saturation: 0.35
                maskEnabled: true
                maskSource: blurMask
            }
        }
    }

    // Crystal smoke under-tint for AI crystal glass
    Rectangle {
        visible: root.mode === "crystal"
        anchors.fill: parent
        radius: root.effRadius
        color: theme.crystalSmoke
    }

    // Inset solid surface
    Rectangle {
        visible: root.mode === "inset"
        anchors.fill: parent
        radius: root.effRadius
        color: root.gradA
        border.width: root.customBorderWidth > 0 ? root.customBorderWidth : 1
        border.color: root.customBorderWidth > 0 ? root.customBorderColor : theme.hair
    }

    // Main 150-deg diagonal glass gradient + top-left sheen + diagonal 1px rim
    Shape {
        visible: root.mode !== "inset" && root.width > 1 && root.height > 1
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true

        // 1) 150-deg linear glass body fill
        ShapePath {
            strokeWidth: 0
            strokeColor: "transparent"
            fillGradient: LinearGradient {
                x1: 0
                y1: 0
                x2: root.width * 0.62
                y2: root.height
                GradientStop { position: 0.0; color: root.gradA }
                GradientStop { position: 1.0; color: root.gradB }
            }
            PathRectangle {
                x: 0
                y: 0
                width: root.width
                height: root.height
                radius: root.effRadius
            }
        }

        // 2) Top-left radial specular sheen (::after)
        ShapePath {
            strokeWidth: 0
            strokeColor: "transparent"
            fillGradient: RadialGradient {
                centerX: root.width * 0.18
                centerY: root.mode === "crystal" ? -root.height * 0.25 : 0
                focalX: centerX
                focalY: centerY
                centerRadius: Math.max(root.width * 0.72, root.height * 0.9)
                GradientStop {
                    position: 0.0
                    color: root.sheenVisible
                        ? (root.mode === "crystal"
                            ? Qt.rgba(1, 1, 1, root.darkMode ? 0.24 : 0.42)
                            : theme.sheen)
                        : "transparent"
                }
                GradientStop { position: 0.55; color: "transparent" }
                GradientStop { position: 1.0; color: "transparent" }
            }
            PathRectangle {
                x: 0
                y: 0
                width: root.width
                height: root.height
                radius: root.effRadius
            }
        }

        // 3) 1px diagonal rim highlight (::before: 160deg rim-a -> rim-b 35% -> rim-b 65% -> rim-c)
        ShapePath {
            strokeWidth: 0
            strokeColor: "transparent"
            fillRule: ShapePath.OddEvenFill
            fillGradient: LinearGradient {
                x1: 0
                y1: 0
                x2: root.width * 0.5
                y2: root.height
                GradientStop {
                    position: 0.0
                    color: root.rimW <= 0 ? "transparent" : (root.customBorderWidth > 0
                        ? root.customBorderColor
                        : (root.mode === "crystal" ? Qt.rgba(1, 1, 1, 0.55) : theme.rimA))
                }
                GradientStop {
                    position: 0.35
                    color: root.rimW <= 0 ? "transparent" : (root.customBorderWidth > 0 ? root.customBorderColor : theme.rimB)
                }
                GradientStop {
                    position: 0.65
                    color: root.rimW <= 0 ? "transparent" : (root.customBorderWidth > 0 ? root.customBorderColor : theme.rimB)
                }
                GradientStop {
                    position: 1.0
                    color: root.rimW <= 0 ? "transparent" : (root.customBorderWidth > 0 ? root.customBorderColor : theme.rimC)
                }
            }
            PathRectangle {
                x: 0
                y: 0
                width: root.width
                height: root.height
                radius: root.effRadius
            }
            PathRectangle {
                x: root.rimW
                y: root.rimW
                width: Math.max(0, root.width - root.rimW * 2)
                height: Math.max(0, root.height - root.rimW * 2)
                radius: Math.max(0, root.effRadius - root.rimW)
            }
        }
    }
}
