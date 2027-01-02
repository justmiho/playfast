import QtQuick
import QtQuick.Shapes

Item {
    id: icon
    required property string glyph
    property color ink: "white"
    property real strokeWidth: 1.8

    readonly property string normalizedGlyph: {
        const g = glyph.trim().toLowerCase()
        if (g === "windows" || g === "win" || g === "win32")
            return "win"
        if (g === "macos" || g === "mac" || g === "osx" || g === "darwin" || g === "apple")
            return "apple"
        if (g === "android")
            return "android"
        if (g === "ios" || g === "ipados" || g === "iphoneos")
            return "ios"
        if (g === "eye-off" || g === "eyeoff")
            return "eyeoff"
        if (g === "settings" || g === "gear")
            return "gear"
        if (g === "network" || g === "globe")
            return "globe"
        if (g === "assistant" || g === "spark")
            return "spark"
        if (g === "close" || g === "x")
            return "x"
        if (g === "chevron-down" || g === "chevd")
            return "chevd"
        if (g === "chevron-right" || g === "chev")
            return "chev"
        if (g === "external-link" || g === "ext")
            return "ext"
        if (g === "keyboard" || g === "kbd")
            return "kbd"
        if (g === "volume" || g === "vol")
            return "vol"
        if (g === "volume-off" || g === "mute")
            return "mute"
        if (g === "fullscreen" || g === "full")
            return "full"
        if (g === "resolution" || g === "res")
            return "res"
        if (g === "codec" || g === "chip")
            return "chip"
        if (g === "bitrate" || g === "gauge")
            return "gauge"
        if (g === "device" || g === "monitor")
            return "monitor"
        return g
    }

    readonly property bool filledGlyph: normalizedGlyph === "win"
        || normalizedGlyph === "apple"

    readonly property bool pureFillGlyph: filledGlyph
        || normalizedGlyph === "play"
        || normalizedGlyph === "stop"
        || normalizedGlyph === "more"

    readonly property string strokeSvgPath: {
        if (pureFillGlyph)
            return ""
        switch (normalizedGlyph) {
        case "copy":
            return "M11.5 9H17.5A2.5 2.5 0 0 1 20 11.5V17.5A2.5 2.5 0 0 1 17.5 20H11.5A2.5 2.5 0 0 1 9 17.5V11.5A2.5 2.5 0 0 1 11.5 9Z M5 15V6.5A2.5 2.5 0 0 1 7.5 4H15"
        case "eyeoff":
            return "M3 3l18 18 M10.6 5.1A10 10 0 0 1 12 5c5 0 9 4.5 10 7-.4 1-1.2 2.3-2.4 3.5 M6.2 6.2C4.2 7.6 2.7 9.7 2 12c1 2.5 5 7 10 7 1.9 0 3.6-.6 5.1-1.5 M9.9 9.9a3 3 0 0 0 4.2 4.2"
        case "eye":
            return "M2 12c1-2.5 5-7 10-7s9 4.5 10 7c-1 2.5-5 7-10 7S3 14.5 2 12z M15 12A3 3 0 1 0 9 12A3 3 0 1 0 15 12Z"
        case "refresh":
            return "M20 11a8 8 0 0 0-14.9-3.5 M4 4v4h4 M4 13a8 8 0 0 0 14.9 3.5 M20 20v-4h-4"
        case "edit":
            return "M4 20h4L19 9l-4-4L4 16v4z"
        case "gear":
            return "M15 12A3 3 0 1 0 9 12A3 3 0 1 0 15 12Z M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.7 1.7 0 0 0-1.1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1.1 1.7 1.7 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 0 1.8.3H9a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8V9a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.7 1.7 0 0 0-1.5 1z"
        case "sliders":
            return "M4 7h10 M18 7h2 M4 17h4 M12 17h8 M18 7A2 2 0 1 0 14 7A2 2 0 1 0 18 7Z M12 17A2 2 0 1 0 8 17A2 2 0 1 0 12 17Z"
        case "user":
            return "M16 8A4 4 0 1 0 8 8A4 4 0 1 0 16 8Z M4 21a8 8 0 0 1 16 0"
        case "arrow":
            return "M5 12h14 M13 6l6 6-6 6"
        case "plus":
            return "M12 5v14 M5 12h14"
        case "search":
            return "M18 11A7 7 0 1 0 4 11A7 7 0 1 0 18 11Z M20 20l-4-4"
        case "monitor":
            return "M5.5 4H18.5A2.5 2.5 0 0 1 21 6.5V13.5A2.5 2.5 0 0 1 18.5 16H5.5A2.5 2.5 0 0 1 3 13.5V6.5A2.5 2.5 0 0 1 5.5 4Z M8 20h8 M12 16v4"
        case "key":
            return "M12 15A4 4 0 1 0 4 15A4 4 0 1 0 12 15Z M11 12l9-9 M17 6l3 3"
        case "check":
            return "M5 12.5l4.5 4.5L19 7.5"
        case "chev":
            return "M9 6l6 6-6 6"
        case "chevd":
            return "M6 9l6 6 6-6"
        case "back":
            return "M15 6l-6 6 6 6"
        case "grid":
            return "M5.5 3.5H8.5A2 2 0 0 1 10.5 5.5V8.5A2 2 0 0 1 8.5 10.5H5.5A2 2 0 0 1 3.5 8.5V5.5A2 2 0 0 1 5.5 3.5Z M15.5 3.5H18.5A2 2 0 0 1 20.5 5.5V8.5A2 2 0 0 1 18.5 10.5H15.5A2 2 0 0 1 13.5 8.5V5.5A2 2 0 0 1 15.5 3.5Z M5.5 13.5H8.5A2 2 0 0 1 10.5 15.5V18.5A2 2 0 0 1 8.5 20.5H5.5A2 2 0 0 1 3.5 18.5V15.5A2 2 0 0 1 5.5 13.5Z M15.5 13.5H18.5A2 2 0 0 1 20.5 15.5V18.5A2 2 0 0 1 18.5 20.5H15.5A2 2 0 0 1 13.5 18.5V15.5A2 2 0 0 1 15.5 13.5Z"
        case "link":
            return "M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1 M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1"
        case "kbd":
            return "M5 6H19A2.5 2.5 0 0 1 21.5 8.5V15.5A2.5 2.5 0 0 1 19 18H5A2.5 2.5 0 0 1 2.5 15.5V8.5A2.5 2.5 0 0 1 5 6Z M6 10h.05 M10 10h.05 M14 10h.05 M18 10h.05 M7 14h10"
        case "globe":
            return "M21 12A9 9 0 1 0 3 12A9 9 0 1 0 21 12Z M3 12h18 M12 3a14 14 0 0 1 0 18 M12 3a14 14 0 0 0 0 18"
        case "spark":
            return "M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8z M19 16l.7 2 2 .7-2 .7-.7 2-.7-2-2-.7 2-.7z"
        case "info":
            return "M21 12A9 9 0 1 0 3 12A9 9 0 1 0 21 12Z M12 11v5 M12 8h.05"
        case "shield":
            return "M12 3l8 3v6c0 4.5-3.4 8.3-8 9-4.6-.7-8-4.5-8-9V6z M8.5 12l2.5 2.5 4.5-5"
        case "home":
            return "M4 11l8-7 8 7v8a1.5 1.5 0 0 1-1.5 1.5H14v-6h-4v6H5.5A1.5 1.5 0 0 1 4 19z"
        case "x":
            return "M6 6l12 12 M18 6L6 18"
        case "lock":
            return "M7.5 10.5H16.5A2.5 2.5 0 0 1 19 13V18A2.5 2.5 0 0 1 16.5 20.5H7.5A2.5 2.5 0 0 1 5 18V13A2.5 2.5 0 0 1 7.5 10.5Z M8 10.5V7.5a4 4 0 0 1 8 0v3"
        case "unlock":
            return "M7.5 10.5H16.5A2.5 2.5 0 0 1 19 13V18A2.5 2.5 0 0 1 16.5 20.5H7.5A2.5 2.5 0 0 1 5 18V13A2.5 2.5 0 0 1 7.5 10.5Z M8 10.5V7.5a4 4 0 0 1 7.6-1.6"
        case "mic":
            return "M12 3A3 3 0 0 1 15 6V11A3 3 0 0 1 9 11V6A3 3 0 0 1 12 3Z M5 11a7 7 0 0 0 14 0 M12 18v3"
        case "send":
            return "M12 19V5 M6 11l6-6 6 6"
        case "history":
            return "M3 12a9 9 0 1 0 3-6.7L3 8 M3 3v5h5 M12 7v5l3 2"
        case "target":
            return "M21 12A9 9 0 1 0 3 12A9 9 0 1 0 21 12Z M17 12A5 5 0 1 0 7 12A5 5 0 1 0 17 12Z"
        case "trash":
            return "M4 7h16 M10 11v6 M14 11v6 M6 7l1 12.5A1.5 1.5 0 0 0 8.5 21h7a1.5 1.5 0 0 0 1.5-1.5L18 7 M9 7V4.5h6V7"
        case "vol":
            return "M4 9.5h3.5L12 5v14l-4.5-4.5H4z M16 9a4 4 0 0 1 0 6 M18.5 6.5a7.5 7.5 0 0 1 0 11"
        case "mute":
            return "M4 9.5h3.5L12 5v14l-4.5-4.5H4z M16 9.5l5 5 M21 9.5l-5 5"
        case "full":
            return "M4 9V4h5 M20 9V4h-5 M4 15v5h5 M20 15v5h-5"
        case "fullscreen-exit":
            return "M9 4V9H4 M15 4V9H20 M9 20V15H4 M15 20V15H20"
        case "one":
            return "M6 5H18A2.5 2.5 0 0 1 20.5 7.5V16.5A2.5 2.5 0 0 1 18 19H6A2.5 2.5 0 0 1 3.5 16.5V7.5A2.5 2.5 0 0 1 6 5Z M9 10v5 M15 10v5 M12 11v.05 M12 14v.05"
        case "route":
            return "M8.5 18A2.5 2.5 0 1 0 3.5 18A2.5 2.5 0 1 0 8.5 18Z M20.5 6A2.5 2.5 0 1 0 15.5 6A2.5 2.5 0 1 0 20.5 6Z M8.5 18H15a3.5 3.5 0 0 0 0-7H9a3.5 3.5 0 0 1 0-7h6.5"
        case "file":
            return "M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8z M14 3v5h5 M12 11v6 M9 14l3 3 3-3"
        case "privacy":
            return "M5.5 4H18.5A2.5 2.5 0 0 1 21 6.5V13.5A2.5 2.5 0 0 1 18.5 16H5.5A2.5 2.5 0 0 1 3 13.5V6.5A2.5 2.5 0 0 1 5.5 4Z M8 20h8 M12 16v4"
        case "cmd":
            return "M9 6a3 3 0 1 0-3 3h12a3 3 0 1 0-3-3v12a3 3 0 1 0 3-3H6a3 3 0 1 0 3 3z"
        case "download":
            return "M12 4v11 M7 10l5 5 5-5 M5 20h14"
        case "logout":
            return "M15 4h3a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-3 M10 16l-4-4 4-4 M6 12h10"
        case "ext":
            return "M14 4h6v6 M20 4l-9 9 M18 14v4a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h4"
        case "mail":
            return "M5.5 5H18.5A2.5 2.5 0 0 1 21 7.5V16.5A2.5 2.5 0 0 1 18.5 19H5.5A2.5 2.5 0 0 1 3 16.5V7.5A2.5 2.5 0 0 1 5.5 5Z M4 7l8 6 8-6"
        case "warn":
            return "M12 4l9.5 16.5h-19z M12 10v4.5 M12 17.5v.05"
        case "alert":
            return "M21 12A9 9 0 1 0 3 12A9 9 0 1 0 21 12Z M12 7.5v5.5 M12 16.5v.05"
        case "brain":
            return "M9 4a3 3 0 0 0-3 3 3 3 0 0 0-2 5 3 3 0 0 0 2 5 3 3 0 0 0 6 1V6a2 2 0 0 0-3-2z M15 4a3 3 0 0 1 3 3 3 3 0 0 1 2 5 3 3 0 0 1-2 5 3 3 0 0 1-6 1"
        case "bolt":
            return "M13 3L5 13.5h6L10 21l8-10.5h-6z"
        case "wifi":
            return "M2 8.5a15 15 0 0 1 20 0 M5 12a10 10 0 0 1 14 0 M8.5 15.5a5 5 0 0 1 7 0"
        case "pause":
            return "M9 6v12 M15 6v12"
        case "undo":
            return "M9 14L4 9l5-5 M4 9h10a6 6 0 0 1 0 12h-3"
        case "redo":
            return "M15 14l5-5-5-5 M20 9H10a6 6 0 0 0 0 12h3"
        case "cut":
            return "M9 6.5A2.5 2.5 0 1 1 4 6.5A2.5 2.5 0 1 1 9 6.5Z M9 17.5A2.5 2.5 0 1 1 4 17.5A2.5 2.5 0 1 1 9 17.5Z M8.6 8.3L19.5 17.5 M8.6 15.7L19.5 6.5"
        case "paste":
            return "M9 4.5H15A1.5 1.5 0 0 1 16.5 6V7.5H7.5V6A1.5 1.5 0 0 1 9 4.5Z M7.5 6H6A2 2 0 0 0 4 8V18.5A2 2 0 0 0 6 20.5H18A2 2 0 0 0 20 18.5V8A2 2 0 0 0 18 6H16.5"
        case "select-all":
            return "M4 8.5V5.5A1.5 1.5 0 0 1 5.5 4H8.5 M15.5 4H18.5A1.5 1.5 0 0 1 20 5.5V8.5 M20 15.5V18.5A1.5 1.5 0 0 1 18.5 20H15.5 M8.5 20H5.5A1.5 1.5 0 0 1 4 18.5V15.5 M8.5 9.5H15.5 M8.5 12.5H15.5 M8.5 15.5H13"
        case "res":
            return "M5.5 5H18.5A2.5 2.5 0 0 1 21 7.5V15.5A2.5 2.5 0 0 1 18.5 18H5.5A2.5 2.5 0 0 1 3 15.5V7.5A2.5 2.5 0 0 1 5.5 5Z M8 9.5h3 M8 9.5v3 M16 13.5h-3 M16 13.5v-3"
        case "chip":
            return "M8 6H16A2 2 0 0 1 18 8V16A2 2 0 0 1 16 18H8A2 2 0 0 1 6 16V8A2 2 0 0 1 8 6Z M9 2.5V6 M15 2.5V6 M9 18v3.5 M15 18v3.5 M2.5 9H6 M2.5 15H6 M18 9h3.5 M18 15h3.5"
        case "gauge":
            return "M4 17a8 8 0 1 1 16 0 M12 17l4-6"
        case "folder":
            return "M3.5 7.5A2 2 0 0 1 5.5 5.5H10l2 2.5h6.5a2 2 0 0 1 2 2V17a2 2 0 0 1-2 2h-13a2 2 0 0 1-2-2z"
        case "power":
            return "M12 3v9 M6.3 6.3a8 8 0 1 0 11.4 0"
        case "moon":
            return "M20 14.5A8 8 0 0 1 9.5 4a8 8 0 1 0 10.5 10.5z"
        case "android":
            return "M3.5 17.8A8.5 8.0 0 0 1 20.5 17.8Z M7.9 10.8L5.8 7.1 M16.1 10.8L18.2 7.1"
        case "ios":
            return "M8.8 2.5H15.2A2.6 2.6 0 0 1 17.8 5.1V18.9A2.6 2.6 0 0 1 15.2 21.5H8.8A2.6 2.6 0 0 1 6.2 18.9V5.1A2.6 2.6 0 0 1 8.8 2.5Z M10.4 5.6H13.6 M10.0 18.4H14.0"
        default:
            return "M5.5 4H18.5A2.5 2.5 0 0 1 21 6.5V13.5A2.5 2.5 0 0 1 18.5 16H5.5A2.5 2.5 0 0 1 3 13.5V6.5A2.5 2.5 0 0 1 5.5 4Z M8 20h8 M12 16v4"
        }
    }

    readonly property string fillSvgPath: {
        switch (normalizedGlyph) {
        case "win":
            return "M3 5.6 10.4 4.6v7H3z M11.6 4.4 21 3v8.6h-9.4z M3 12.6h7.4v7L3 18.6z M11.6 12.6H21V21l-9.4-1.3z"
        case "apple":
            return "M16.4 12.6c0-2.3 1.9-3.4 2-3.5-1.1-1.6-2.8-1.8-3.4-1.8-1.4-.1-2.8.9-3.5.9s-1.8-.8-3-.8C6.9 7.4 5.4 8.3 4.6 9.8c-1.7 2.9-.4 7.2 1.2 9.6.8 1.2 1.7 2.4 2.9 2.4 1.2-.1 1.6-.8 3-.8s1.8.8 3 .8c1.3 0 2.1-1.2 2.8-2.4.9-1.3 1.3-2.6 1.3-2.7-.1 0-2.4-.9-2.4-4.1z M14.2 5.6c.6-.8 1.1-1.8 1-2.9-.9 0-2.1.6-2.7 1.4-.6.7-1.1 1.8-1 2.8 1 .1 2.1-.5 2.7-1.3z"
        case "play":
            return "M8 5.5v13a1 1 0 0 0 1.5.9l10.5-6.5a1 1 0 0 0 0-1.8L9.5 4.6A1 1 0 0 0 8 5.5z"
        case "stop":
            return "M9 6.5H15A2.5 2.5 0 0 1 17.5 9V15A2.5 2.5 0 0 1 15 17.5H9A2.5 2.5 0 0 1 6.5 15V9A2.5 2.5 0 0 1 9 6.5Z"
        case "more":
            return "M6.5 12A1.5 1.5 0 1 0 3.5 12A1.5 1.5 0 1 0 6.5 12Z M13.5 12A1.5 1.5 0 1 0 10.5 12A1.5 1.5 0 1 0 13.5 12Z M20.5 12A1.5 1.5 0 1 0 17.5 12A1.5 1.5 0 1 0 20.5 12Z"
        case "target":
            return "M13.2 12A1.2 1.2 0 1 0 10.8 12A1.2 1.2 0 1 0 13.2 12Z"
        case "wifi":
            return "M13.2 19A1.2 1.2 0 1 0 10.8 19A1.2 1.2 0 1 0 13.2 19Z"
        case "privacy":
            return "M5.5 4H18.5A2.5 2.5 0 0 1 21 6.5V13.5A2.5 2.5 0 0 1 18.5 16H5.5A2.5 2.5 0 0 1 3 13.5V6.5A2.5 2.5 0 0 1 5.5 4Z"
        case "android":
            return "M9.95 14.5A1.15 1.15 0 1 0 7.65 14.5A1.15 1.15 0 1 0 9.95 14.5Z M16.35 14.5A1.15 1.15 0 1 0 14.05 14.5A1.15 1.15 0 1 0 16.35 14.5Z"
        default:
            return ""
        }
    }

    readonly property real fillAlpha: normalizedGlyph === "privacy" ? 0.25 : 1.0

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
            strokeColor: icon.strokeSvgPath.length > 0 ? icon.ink : "transparent"
            strokeWidth: icon.strokeSvgPath.length > 0 ? icon.strokeWidth : 0
            fillColor: "transparent"
            fillRule: ShapePath.WindingFill
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: icon.strokeSvgPath
            }
        }

        ShapePath {
            strokeColor: "transparent"
            strokeWidth: 0
            fillColor: icon.fillSvgPath.length > 0
                ? Qt.rgba(icon.ink.r, icon.ink.g, icon.ink.b, icon.ink.a * icon.fillAlpha)
                : "transparent"
            fillRule: ShapePath.WindingFill
            PathSvg {
                path: icon.fillSvgPath
            }
        }
    }
}
