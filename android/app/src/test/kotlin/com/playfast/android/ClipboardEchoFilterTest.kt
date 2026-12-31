package com.playfast.android

import com.playfast.android.ui.session.ClipboardEchoFilter
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ClipboardEchoFilterTest {
    @Test
    fun suppressesEchoWithinWindowAndAllowsAfterExpiryOrDifferentText() {
        val filter = ClipboardEchoFilter(echoWindowMs = 1500L)
        assertTrue(filter.shouldEmitLocalChange("hello", nowMs = 1000L))
        assertFalse(filter.shouldEmitLocalChange("", nowMs = 1000L))

        filter.noteRemoteWrite("来自远端的文本", nowMs = 2000L)
        assertFalse(filter.shouldEmitLocalChange("来自远端的文本", nowMs = 2500L))
        assertFalse(filter.shouldEmitLocalChange("来自远端的文本", nowMs = 3500L))
        assertTrue(filter.shouldEmitLocalChange("不同的本地文本", nowMs = 2500L))
        assertTrue(filter.shouldEmitLocalChange("来自远端的文本", nowMs = 3501L))
    }
}
