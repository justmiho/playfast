package com.playfast.android

import com.playfast.android.ui.session.HidKeyMap
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class HidKeyMapTest {
    @Test
    fun asciiLettersAndDigitsMapToUsbHidUsagePage07() {
        assertEquals(4 to false, HidKeyMap.fromAsciiChar('a'))
        assertEquals(29 to false, HidKeyMap.fromAsciiChar('z'))
        assertEquals(4 to true, HidKeyMap.fromAsciiChar('A'))
        assertEquals(29 to true, HidKeyMap.fromAsciiChar('Z'))
        assertEquals(30 to false, HidKeyMap.fromAsciiChar('1'))
        assertEquals(39 to false, HidKeyMap.fromAsciiChar('0'))
        assertEquals(30 to true, HidKeyMap.fromAsciiChar('!'))
        assertEquals(31 to true, HidKeyMap.fromAsciiChar('@'))
        assertEquals(40 to false, HidKeyMap.fromAsciiChar('\n'))
        assertEquals(43 to false, HidKeyMap.fromAsciiChar('\t'))
        assertEquals(44 to false, HidKeyMap.fromAsciiChar(' '))
    }

    @Test
    fun nonAsciiCharactersReturnNullForClipboardPath() {
        assertNull(HidKeyMap.fromAsciiChar('中'))
        assertNull(HidKeyMap.fromAsciiChar('你'))
        assertNull(HidKeyMap.fromAsciiChar('€'))
    }

    @Test
    fun constantsMatchSdlScancodeAndHid() {
        assertEquals(41, HidKeyMap.SC_ESCAPE)
        assertEquals(42, HidKeyMap.SC_BACKSPACE)
        assertEquals(76, HidKeyMap.SC_DELETE)
        assertEquals(79, HidKeyMap.SC_RIGHT)
        assertEquals(80, HidKeyMap.SC_LEFT)
        assertEquals(81, HidKeyMap.SC_DOWN)
        assertEquals(82, HidKeyMap.SC_UP)
        assertEquals(224, HidKeyMap.SC_LCTRL)
        assertEquals(225, HidKeyMap.SC_LSHIFT)
        assertEquals(226, HidKeyMap.SC_LALT)
        assertEquals(227, HidKeyMap.SC_LGUI)
    }
}
