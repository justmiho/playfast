import QtQuick
import QtQuick.Shapes

Item {
    id: icon
    required property string glyph
    property color ink: "white"
    readonly property string normalizedGlyph: {
        const g = glyph.trim().toLowerCase()
        if (g === "windows" || g === "win" || g === "win32")
            return "windows"
        if (g === "macos" || g === "mac" || g === "osx" || g === "darwin")
            return "macos"
        if (g === "android")
            return "android"
        if (g === "ios" || g === "ipados" || g === "iphoneos")
            return "ios"
        return glyph
    }
    readonly property bool filledGlyph: normalizedGlyph === "windows"
        || normalizedGlyph === "macos"
    implicitWidth: 18
    implicitHeight: 18

    Shape {
        objectName: "iconShape"
        anchors.centerIn: parent
        width: 24
        height: 24
        scale: Math.min(icon.width, icon.height) / 24
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true
        ShapePath {
            strokeColor: icon.filledGlyph ? "transparent" : icon.ink
            strokeWidth: icon.filledGlyph ? 0 : 1.8
            fillColor: icon.filledGlyph ? icon.ink : "transparent"
            fillRule: ShapePath.WindingFill
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: {
                    switch (icon.normalizedGlyph) {
                    case "assistant":
                        return "M10 3 Q11 10 18 11 Q11 12 10 20 Q9 12 2 11 Q9 10 10 3Z M19 2V7 M16.5 4.5H21.5 M19 16V21 M16.5 18.5H21.5"
                    case "copy":
                        return "M10.5 8.5H18.5A2 2 0 0 1 20.5 10.5V18.5A2 2 0 0 1 18.5 20.5H10.5A2 2 0 0 1 8.5 18.5V10.5A2 2 0 0 1 10.5 8.5Z M5.5 15.5A2 2 0 0 1 3.5 13.5V5.5A2 2 0 0 1 5.5 3.5H13.5A2 2 0 0 1 15.5 5.5"
                    case "undo":
                        return "M9 6L4.5 10.5L9 15 M4.5 10.5H14.5A5 5 0 0 1 19.5 15.5V17.5"
                    case "redo":
                        return "M15 6L19.5 10.5L15 15 M19.5 10.5H9.5A5 5 0 0 0 4.5 15.5V17.5"
                    case "cut":
                        return "M9 6.5A2.5 2.5 0 1 1 4 6.5A2.5 2.5 0 1 1 9 6.5Z M9 17.5A2.5 2.5 0 1 1 4 17.5A2.5 2.5 0 1 1 9 17.5Z M8.6 8.3L19.5 17.5 M8.6 15.7L19.5 6.5"
                    case "paste":
                        return "M9 4.5H15A1.5 1.5 0 0 1 16.5 6V7.5H7.5V6A1.5 1.5 0 0 1 9 4.5Z M7.5 6H6A2 2 0 0 0 4 8V18.5A2 2 0 0 0 6 20.5H18A2 2 0 0 0 20 18.5V8A2 2 0 0 0 18 6H16.5"
                    case "select-all":
                        return "M4 8.5V5.5A1.5 1.5 0 0 1 5.5 4H8.5 M15.5 4H18.5A1.5 1.5 0 0 1 20 5.5V8.5 M20 15.5V18.5A1.5 1.5 0 0 1 18.5 20H15.5 M8.5 20H5.5A1.5 1.5 0 0 1 4 18.5V15.5 M8.5 9.5H15.5 M8.5 12.5H15.5 M8.5 15.5H13"
                    case "refresh":
                        return "M3.88 10.57A8.25 8.25 0 0 1 19.14 7.88 M19.8 4.14L19.14 7.88L15.4 7.22 M20.12 13.43A8.25 8.25 0 0 1 4.86 16.12 M4.2 19.86L4.86 16.12L8.6 16.78"
                    case "edit":
                        return "M3.75 20.25L5.25 15.25L16.25 4.25A2.475 2.475 0 0 1 19.75 7.75L8.75 18.75Z M14 6.5L17.5 10"
                    case "eye":
                        return "M2.5 12C5.2 6.8 8.4 5.2 12 5.2C15.6 5.2 18.8 6.8 21.5 12C18.8 17.2 15.6 18.8 12 18.8C8.4 18.8 5.2 17.2 2.5 12Z M14.75 12A2.75 2.75 0 1 1 9.25 12A2.75 2.75 0 1 1 14.75 12Z"
                    case "eye-off":
                        return "M9.6 5.5C10.4 5.3 11.2 5.2 12 5.2C15.6 5.2 18.8 6.8 21.5 12C20.7 13.5 19.8 14.7 18.8 15.7 M14.4 18.5C13.6 18.7 12.8 18.8 12 18.8C8.4 18.8 5.2 17.2 2.5 12C3.3 10.5 4.2 9.3 5.2 8.3 M10.05 10.05A2.75 2.75 0 0 0 13.95 13.95 M3.5 3.5L20.5 20.5"
                    case "key":
                        return "M12.5 15.5A4.25 4.25 0 1 1 4 15.5A4.25 4.25 0 1 1 12.5 15.5Z M11.25 12.5L20 3.75 M15.25 8.5L17.25 10.5 M18.25 5.5L20.25 7.5"
                    case "settings":
                        return "M12 15A3 3 0 1 0 12 9A3 3 0 1 0 12 15Z M19.4 15A1.65 1.65 0 0 0 19.73 16.82L19.79 16.88A2 2 0 1 1 16.96 19.71L16.9 19.65A1.65 1.65 0 0 0 15.08 19.32A1.65 1.65 0 0 0 14.08 20.83V21A2 2 0 1 1 10.08 21V20.91A1.65 1.65 0 0 0 9 19.4A1.65 1.65 0 0 0 7.18 19.73L7.12 19.79A2 2 0 1 1 4.29 16.96L4.35 16.9A1.65 1.65 0 0 0 4.68 15.08A1.65 1.65 0 0 0 3.17 14.08H3A2 2 0 1 1 3 10.08H3.09A1.65 1.65 0 0 0 4.6 9A1.65 1.65 0 0 0 4.27 7.18L4.21 7.12A2 2 0 1 1 7.04 4.29L7.1 4.35A1.65 1.65 0 0 0 8.92 4.68H9A1.65 1.65 0 0 0 10 3.17V3A2 2 0 1 1 14 3V3.09A1.65 1.65 0 0 0 15 4.6A1.65 1.65 0 0 0 16.82 4.27L16.88 4.21A2 2 0 1 1 19.71 7.04L19.65 7.1A1.65 1.65 0 0 0 19.32 8.92V9A1.65 1.65 0 0 0 20.83 10H21A2 2 0 1 1 21 14H20.91A1.65 1.65 0 0 0 19.4 15Z"
                    case "back":
                        return "M19 12H5 M11 18L5 12L11 6"
                    case "network":
                        return "M12 21A9 9 0 1 0 12 3A9 9 0 1 0 12 21Z M3.6 9H20.4 M3.6 15H20.4 M12 3C9.6 5.6 8.3 8.7 8.3 12C8.3 15.3 9.6 18.4 12 21C14.4 18.4 15.7 15.3 15.7 12C15.7 8.7 14.4 5.6 12 3Z"
                    case "shield":
                        return "M12 3L4.5 6.2V11.4C4.5 16.2 7.7 20.4 12 21.5C16.3 20.4 19.5 16.2 19.5 11.4V6.2L12 3Z M9 12.2L11.1 14.3L15.3 9.8"
                    case "info":
                        return "M12 21A9 9 0 1 0 12 3A9 9 0 1 0 12 21Z M12 16V12 M12 8.2V8"
                    case "home":
                        return "M3.5 10.5L12 3.5L20.5 10.5 M5.5 9V19.5A1 1 0 0 0 6.5 20.5H10V15A1 1 0 0 1 11 14H13A1 1 0 0 1 14 15V20.5H17.5A1 1 0 0 0 18.5 19.5V9"
                    case "close":
                        return "M6 6L18 18 M18 6L6 18"
                    case "resolution":
                        return "M4 9V5.5A1.5 1.5 0 0 1 5.5 4H9 M15 4H18.5A1.5 1.5 0 0 1 20 5.5V9 M20 15V18.5A1.5 1.5 0 0 1 18.5 20H15 M9 20H5.5A1.5 1.5 0 0 1 4 18.5V15"
                    case "chevron-down":
                        return "M6.5 9.5L12 15L17.5 9.5"
                    case "check":
                        return "M5.5 12.5L10 17L18.5 7.5"
                    case "codec":
                        return "M7 7H17V17H7Z M9.5 4V7 M14.5 4V7 M9.5 17V20 M14.5 17V20 M4 9.5H7 M4 14.5H7 M17 9.5H20 M17 14.5H20"
                    case "bitrate":
                        return "M4.5 16.5A8.5 8.5 0 1 1 19.5 16.5 M12 13L16 8.5 M12 14.5A1.5 1.5 0 1 0 12 11.5A1.5 1.5 0 1 0 12 14.5Z"
                    case "fullscreen":
                        return "M4 9V4H9 M4 4L9.5 9.5 M20 9V4H15 M20 4L14.5 9.5 M4 15V20H9 M4 20L9.5 14.5 M20 15V20H15 M20 20L14.5 14.5"
                    case "fullscreen-exit":
                        return "M9 4V9H4 M15 4V9H20 M9 20V15H4 M15 20V15H20"
                    case "volume":
                        return "M11 5L6.5 9H3.5V15H6.5L11 19V5Z M15.2 8.8A4.8 4.8 0 0 1 15.2 15.2 M18 6A8.5 8.5 0 0 1 18 18"
                    case "volume-off":
                        return "M11 5L6.5 9H3.5V15H6.5L11 19V5Z M15.5 9.5L20.5 14.5 M20.5 9.5L15.5 14.5"
                    case "keyboard":
                        return "M3.5 6.5H20.5A1.5 1.5 0 0 1 22 8V16A1.5 1.5 0 0 1 20.5 17.5H3.5A1.5 1.5 0 0 1 2 16V8A1.5 1.5 0 0 1 3.5 6.5Z M6 10H7.5 M10 10H11.5 M13.5 10H15 M17 10H18.5 M6 13.8H8 M10 13.8H14.5 M16.5 13.8H18.5"
                    case "lock":
                        return "M6.5 11H17.5A1.5 1.5 0 0 1 19 12.5V18.5A1.5 1.5 0 0 1 17.5 20H6.5A1.5 1.5 0 0 1 5 18.5V12.5A1.5 1.5 0 0 1 6.5 11Z M8 11V7.8A4 4 0 0 1 16 7.8V11 M12 14.8V16.8"
                    case "unlock":
                        return "M6.5 11H17.5A1.5 1.5 0 0 1 19 12.5V18.5A1.5 1.5 0 0 1 17.5 20H6.5A1.5 1.5 0 0 1 5 18.5V12.5A1.5 1.5 0 0 1 6.5 11Z M8 11V7.8A4 4 0 0 1 15.6 6.2 M12 14.8V16.8"
                    case "trash":
                        return "M4 6.5H20 M9 6.5V5A1.5 1.5 0 0 1 10.5 3.5H13.5A1.5 1.5 0 0 1 15 5V6.5 M6 6.5L7 18.5A2 2 0 0 0 9 20.5H15A2 2 0 0 0 17 18.5L18 6.5 M10 11V16.5 M14 11V16.5"
                    case "windows":
                        return "M3.5 3.5H11.2V11.2H3.5Z M12.8 3.5H20.5V11.2H12.8Z M3.5 12.8H11.2V20.5H3.5Z M12.8 12.8H20.5V20.5H12.8Z"
                    case "macos":
                        return "M17.05 12.56C17.02 10.46 18.77 9.44 18.85 9.39C17.86 7.95 16.33 7.75 15.79 7.72C14.51 7.59 13.27 8.48 12.62 8.48C11.95 8.48 10.95 7.73 9.86 7.76C8.45 7.78 7.14 8.59 6.42 9.85C4.94 12.42 6.04 16.22 7.47 18.30C8.18 19.32 9.01 20.47 10.11 20.43C11.18 20.38 11.58 19.74 12.87 19.74C14.15 19.74 14.52 20.43 15.63 20.41C16.78 20.39 17.50 19.37 18.19 18.35C19.01 17.16 19.34 15.99 19.36 15.93C19.33 15.92 17.08 15.05 17.05 12.56Z M14.95 6.08C15.53 5.37 15.93 4.39 15.82 3.40C14.97 3.44 13.92 3.97 13.32 4.67C12.78 5.29 12.31 6.29 12.44 7.26C13.39 7.33 14.36 6.78 14.95 6.08Z"
                    case "android":
                        return "M3.5 17.8A8.5 8.0 0 0 1 20.5 17.8Z M7.9 10.8L5.8 7.1 M16.1 10.8L18.2 7.1"
                    case "ios":
                        return "M8.8 2.5H15.2A2.6 2.6 0 0 1 17.8 5.1V18.9A2.6 2.6 0 0 1 15.2 21.5H8.8A2.6 2.6 0 0 1 6.2 18.9V5.1A2.6 2.6 0 0 1 8.8 2.5Z M10.4 5.6H13.6 M10.0 18.4H14.0"
                    default:
                        return "M5 4H19A2 2 0 0 1 21 6V15A2 2 0 0 1 19 17H5A2 2 0 0 1 3 15V6A2 2 0 0 1 5 4Z M12 17V20.5 M8 20.5H16"
                    }
                }
            }
        }
        ShapePath {
            strokeColor: "transparent"
            strokeWidth: 0
            fillColor: icon.normalizedGlyph === "android" ? icon.ink : "transparent"
            PathSvg {
                path: icon.normalizedGlyph === "android"
                    ? "M9.95 14.5A1.15 1.15 0 1 0 7.65 14.5A1.15 1.15 0 1 0 9.95 14.5Z M16.35 14.5A1.15 1.15 0 1 0 14.05 14.5A1.15 1.15 0 1 0 16.35 14.5Z"
                    : ""
            }
        }
    }
}
