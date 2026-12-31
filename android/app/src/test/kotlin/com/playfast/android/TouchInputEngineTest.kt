package com.playfast.android

import com.playfast.android.ui.session.TouchInputEngine
import com.playfast.android.ui.session.TouchInputEvent
import com.playfast.android.ui.session.TouchMode
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class TouchInputEngineTest {
    @Test
    fun touchpadTapEmitsLeftClickAndRelativeMove() {
        val events = mutableListOf<TouchInputEvent>()
        val engine = TouchInputEngine(emit = { events.add(it) })
        engine.mode = TouchMode.TOUCHPAD

        engine.onSingleDown(100f, 100f, nowMs = 0L)
        engine.onUp(nowMs = 80L)
        assertEquals(
            listOf(
                TouchInputEvent.PointerButton(1, true),
                TouchInputEvent.PointerButton(1, false),
            ),
            events,
        )

        events.clear()
        val prevX = engine.cursorX
        engine.onSingleDown(100f, 100f, nowMs = 100L)
        engine.onSingleMove(140f, 100f, nowMs = 120L)
        assertTrue(events.any { it is TouchInputEvent.PointerMotion && it.x > prevX })
        engine.onUp(nowMs = 150L)
    }

    @Test
    fun twoFingerTapEmitsRightClickAndPinchZoomsWithinBounds() {
        val events = mutableListOf<TouchInputEvent>()
        val engine = TouchInputEngine(emit = { events.add(it) })
        engine.mode = TouchMode.TOUCHPAD

        engine.onSingleDown(100f, 100f, nowMs = 0L)
        engine.onSecondDown(100f, 100f, 200f, 100f)
        engine.onUp(nowMs = 120L)
        assertEquals(
            listOf(
                TouchInputEvent.PointerButton(3, true),
                TouchInputEvent.PointerButton(3, false),
            ),
            events,
        )

        events.clear()
        engine.onSingleDown(100f, 100f, nowMs = 200L)
        engine.onSecondDown(100f, 100f, 200f, 100f)
        engine.onTwoPointerMove(50f, 100f, 250f, 100f)
        assertTrue(engine.viewport.scale > 1.5f)
        assertTrue(events.any { it is TouchInputEvent.ViewportChanged })

        // 极限放大钳制在 5x
        repeat(10) {
            engine.onTwoPointerMove(0f, 100f, 400f, 100f)
        }
        assertTrue(engine.viewport.scale <= 5.0f)
        engine.onUp(nowMs = 300L)
    }

    @Test
    fun touchpadLongPressTriggersDragWithHaptic() {
        val events = mutableListOf<TouchInputEvent>()
        val engine = TouchInputEngine(emit = { events.add(it) })
        engine.mode = TouchMode.TOUCHPAD

        engine.onSingleDown(100f, 100f, nowMs = 0L)
        engine.checkLongPress(nowMs = 500L)
        assertTrue(events.contains(TouchInputEvent.HapticTick))
        assertTrue(events.contains(TouchInputEvent.PointerButton(1, true)))
        engine.onSingleMove(180f, 120f, nowMs = 550L)
        engine.onUp(nowMs = 600L)
        assertEquals(TouchInputEvent.PointerButton(1, false), events.last())
    }

    @Test
    fun directModeMapsScreenCoordinatesToRemoteDesktop() {
        val events = mutableListOf<TouchInputEvent>()
        val engine = TouchInputEngine(emit = { events.add(it) })
        engine.mode = TouchMode.DIRECT
        engine.viewWidth = 1920f
        engine.viewHeight = 1080f
        engine.remoteWidth = 1920
        engine.remoteHeight = 1080

        engine.onSingleDown(960f, 540f, nowMs = 0L)
        assertEquals(960f, engine.cursorX, 1f)
        assertEquals(540f, engine.cursorY, 1f)
        engine.onUp(nowMs = 50L)
    }
}
