package com.playfast.android.ui.session

import android.view.KeyEvent

/**
 * Android KeyEvent.KEYCODE_* / ASCII 字符 -> USB HID Usage Page 0x07 扫描码表（与 SDL_Scancode 完全一致）。
 */
object HidKeyMap {
    const val SC_A = 4
    const val SC_C = 6
    const val SC_D = 7
    const val SC_L = 15
    const val SC_V = 25
    const val SC_X = 27
    const val SC_Z = 29

    const val SC_ENTER = 40
    const val SC_ESCAPE = 41
    const val SC_BACKSPACE = 42
    const val SC_TAB = 43
    const val SC_SPACE = 44

    const val SC_F1 = 58
    const val SC_F4 = 61
    const val SC_F12 = 69
    const val SC_INSERT = 73
    const val SC_HOME = 74
    const val SC_PAGE_UP = 75
    const val SC_DELETE = 76
    const val SC_END = 77
    const val SC_PAGE_DOWN = 78
    const val SC_RIGHT = 79
    const val SC_LEFT = 80
    const val SC_DOWN = 81
    const val SC_UP = 82

    const val SC_LCTRL = 224
    const val SC_LSHIFT = 225
    const val SC_LALT = 226
    const val SC_LGUI = 227 // Win / Meta
    const val SC_RCTRL = 228
    const val SC_RSHIFT = 229
    const val SC_RALT = 230
    const val SC_RGUI = 231

    fun fromAndroidKeyCode(keyCode: Int): Int {
        if (keyCode in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z) {
            return SC_A + (keyCode - KeyEvent.KEYCODE_A)
        }
        if (keyCode in KeyEvent.KEYCODE_1..KeyEvent.KEYCODE_9) {
            return 30 + (keyCode - KeyEvent.KEYCODE_1)
        }
        if (keyCode in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12) {
            return SC_F1 + (keyCode - KeyEvent.KEYCODE_F1)
        }
        return when (keyCode) {
            KeyEvent.KEYCODE_0 -> 39
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> SC_ENTER
            KeyEvent.KEYCODE_ESCAPE -> SC_ESCAPE
            KeyEvent.KEYCODE_DEL -> SC_BACKSPACE
            KeyEvent.KEYCODE_TAB -> SC_TAB
            KeyEvent.KEYCODE_SPACE -> SC_SPACE
            KeyEvent.KEYCODE_MINUS -> 45
            KeyEvent.KEYCODE_EQUALS -> 46
            KeyEvent.KEYCODE_LEFT_BRACKET -> 47
            KeyEvent.KEYCODE_RIGHT_BRACKET -> 48
            KeyEvent.KEYCODE_BACKSLASH -> 49
            KeyEvent.KEYCODE_SEMICOLON -> 51
            KeyEvent.KEYCODE_APOSTROPHE -> 52
            KeyEvent.KEYCODE_GRAVE -> 53
            KeyEvent.KEYCODE_COMMA -> 54
            KeyEvent.KEYCODE_PERIOD -> 55
            KeyEvent.KEYCODE_SLASH -> 56
            KeyEvent.KEYCODE_CAPS_LOCK -> 57
            KeyEvent.KEYCODE_INSERT -> SC_INSERT
            KeyEvent.KEYCODE_MOVE_HOME -> SC_HOME
            KeyEvent.KEYCODE_PAGE_UP -> SC_PAGE_UP
            KeyEvent.KEYCODE_FORWARD_DEL -> SC_DELETE
            KeyEvent.KEYCODE_MOVE_END -> SC_END
            KeyEvent.KEYCODE_PAGE_DOWN -> SC_PAGE_DOWN
            KeyEvent.KEYCODE_DPAD_RIGHT -> SC_RIGHT
            KeyEvent.KEYCODE_DPAD_LEFT -> SC_LEFT
            KeyEvent.KEYCODE_DPAD_DOWN -> SC_DOWN
            KeyEvent.KEYCODE_DPAD_UP -> SC_UP
            KeyEvent.KEYCODE_CTRL_LEFT -> SC_LCTRL
            KeyEvent.KEYCODE_CTRL_RIGHT -> SC_RCTRL
            KeyEvent.KEYCODE_SHIFT_LEFT -> SC_LSHIFT
            KeyEvent.KEYCODE_SHIFT_RIGHT -> SC_RSHIFT
            KeyEvent.KEYCODE_ALT_LEFT -> SC_LALT
            KeyEvent.KEYCODE_ALT_RIGHT -> SC_RALT
            KeyEvent.KEYCODE_META_LEFT -> SC_LGUI
            KeyEvent.KEYCODE_META_RIGHT -> SC_RGUI
            else -> 0
        }
    }

    /**
     * 将可打印 ASCII 字符映射为 (hidScancode, needsShift)；非 ASCII 字符返回 null（交由剪贴板通道上屏）。
     */
    fun fromAsciiChar(ch: Char): Pair<Int, Boolean>? {
        if (ch in 'a'..'z') return (SC_A + (ch - 'a')) to false
        if (ch in 'A'..'Z') return (SC_A + (ch - 'A')) to true
        if (ch in '1'..'9') return (30 + (ch - '1')) to false
        return when (ch) {
            '0' -> 39 to false
            ' ' -> SC_SPACE to false
            '\n', '\r' -> SC_ENTER to false
            '\t' -> SC_TAB to false
            '!' -> 30 to true
            '@' -> 31 to true
            '#' -> 32 to true
            '$' -> 33 to true
            '%' -> 34 to true
            '^' -> 35 to true
            '&' -> 36 to true
            '*' -> 37 to true
            '(' -> 38 to true
            ')' -> 39 to true
            '-' -> 45 to false
            '_' -> 45 to true
            '=' -> 46 to false
            '+' -> 46 to true
            '[' -> 47 to false
            '{' -> 47 to true
            ']' -> 48 to false
            '}' -> 48 to true
            '\\' -> 49 to false
            '|' -> 49 to true
            ';' -> 51 to false
            ':' -> 51 to true
            '\'' -> 52 to false
            '"' -> 52 to true
            '`' -> 53 to false
            '~' -> 53 to true
            ',' -> 54 to false
            '<' -> 54 to true
            '.' -> 55 to false
            '>' -> 55 to true
            '/' -> 56 to false
            '?' -> 56 to true
            else -> null
        }
    }
}
