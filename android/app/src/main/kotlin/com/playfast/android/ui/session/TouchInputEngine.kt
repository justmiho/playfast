package com.playfast.android.ui.session

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.min

enum class TouchMode {
    TOUCHPAD, // 默认：触控板相对移动模式（手指不遮挡目标）
    DIRECT,   // 直触绝对模式
}

data class ViewportTransform(
    val scale: Float = 1f,
    val offsetX: Float = 0f,
    val offsetY: Float = 0f,
) {
    companion object {
        const val MIN_SCALE = 1f
        const val MAX_SCALE = 5f
    }

    fun clamp(viewW: Float, viewH: Float): ViewportTransform {
        val s = scale.coerceIn(MIN_SCALE, MAX_SCALE)
        if (s <= 1.001f || viewW <= 0f || viewH <= 0f) {
            return ViewportTransform(1f, 0f, 0f)
        }
        val maxOffX = viewW * (s - 1f) * 0.5f
        val maxOffY = viewH * (s - 1f) * 0.5f
        return ViewportTransform(
            scale = s,
            offsetX = offsetX.coerceIn(-maxOffX, maxOffX),
            offsetY = offsetY.coerceIn(-maxOffY, maxOffY),
        )
    }

    /**
     * 计算远端画面（remoteW x remoteH）在 viewW x viewH 内按等比 FitCenter 叠加 scale/offset 后的绘制矩形。
     * 返回 [left, top, right, bottom]。
     */
    fun contentRect(viewW: Float, viewH: Float, remoteW: Int, remoteH: Int): FloatArray {
        if (viewW <= 0f || viewH <= 0f || remoteW <= 0 || remoteH <= 0) {
            return floatArrayOf(0f, 0f, viewW, viewH)
        }
        val baseScale = min(viewW / remoteW.toFloat(), viewH / remoteH.toFloat())
        val baseW = remoteW * baseScale
        val baseH = remoteH * baseScale
        val scaledW = baseW * scale
        val scaledH = baseH * scale
        val left = (viewW - scaledW) * 0.5f + offsetX
        val top = (viewH - scaledH) * 0.5f + offsetY
        return floatArrayOf(left, top, left + scaledW, top + scaledH)
    }

    fun screenToRemote(sx: Float, sy: Float, viewW: Float, viewH: Float, remoteW: Int, remoteH: Int): Pair<Float, Float> {
        val rect = contentRect(viewW, viewH, remoteW, remoteH)
        val rw = (rect[2] - rect[0]).coerceAtLeast(1f)
        val rh = (rect[3] - rect[1]).coerceAtLeast(1f)
        val rx = ((sx - rect[0]) / rw * remoteW).coerceIn(0f, (remoteW - 1).coerceAtLeast(0).toFloat())
        val ry = ((sy - rect[1]) / rh * remoteH).coerceIn(0f, (remoteH - 1).coerceAtLeast(0).toFloat())
        return rx to ry
    }
}

sealed interface TouchInputEvent {
    data class PointerMotion(val x: Float, val y: Float) : TouchInputEvent
    data class PointerRelative(val dx: Float, val dy: Float) : TouchInputEvent
    data class PointerButton(val button: Int, val pressed: Boolean) : TouchInputEvent
    data class PointerWheel(val dx: Float, val dy: Float) : TouchInputEvent
    data class ViewportChanged(val transform: ViewportTransform) : TouchInputEvent
    data object HapticTick : TouchInputEvent
}

/**
 * 纯 Kotlin 移动办公触控状态机（无 Android UI 依赖，可独立 JVM 单测）：
 * - 触控板相对模式：单指滑动带加速度移动光标、单指点左键、双指点右键、长按短震后拖拽、双指滑滚轮、双指捏合缩放；
 * - 直触绝对模式：单指点按/拖动直接映射远端坐标左键，长按原地右键，双指捏合缩放/平移。
 */
class TouchInputEngine(
    private val emit: (TouchInputEvent) -> Unit,
    private val mouseLeftCode: Int = 1,
    private val mouseRightCode: Int = 3,
) {
    var mode: TouchMode = TouchMode.TOUCHPAD
    var remoteRelativeMode: Boolean = false
    var viewWidth: Float = 1080f
    var viewHeight: Float = 1920f
    var remoteWidth: Int = 1920
    var remoteHeight: Int = 1080
    var viewport: ViewportTransform = ViewportTransform()
        private set

    var cursorX: Float = 960f
        private set
    var cursorY: Float = 540f
        private set

    private var pointerCount = 0
    private var maxPointersInGesture = 0
    private var downTimeMs = 0L
    private var downX = 0f
    private var downY = 0f
    private var lastX = 0f
    private var lastY = 0f
    private var movedBeyondSlop = false
    private var draggingLeft = false
    private var longPressTriggered = false

    private var lastSpan = 0f
    private var lastMidX = 0f
    private var lastMidY = 0f
    private var multiMoved = false

    private val touchSlopPx = 12f
    private val tapMaxMs = 260L
    private val longPressMs = 420L

    fun syncRemoteCursor(x: Int, y: Int) {
        if (!draggingLeft) {
            cursorX = x.coerceIn(0, (remoteWidth - 1).coerceAtLeast(0)).toFloat()
            cursorY = y.coerceIn(0, (remoteHeight - 1).coerceAtLeast(0)).toFloat()
        }
    }

    fun resetZoom() {
        viewport = ViewportTransform()
        emit(TouchInputEvent.ViewportChanged(viewport))
    }

    fun oneToOneScale(remoteW: Int = remoteWidth, remoteH: Int = remoteHeight): Float {
        if (viewWidth <= 0f || viewHeight <= 0f || remoteW <= 0 || remoteH <= 0) return 1f
        val baseScale = min(viewWidth / remoteW.toFloat(), viewHeight / remoteH.toFloat())
        if (baseScale <= 0f) return 1f
        return (1f / baseScale).coerceIn(ViewportTransform.MIN_SCALE, ViewportTransform.MAX_SCALE)
    }

    fun isNearOneToOne(remoteW: Int = remoteWidth, remoteH: Int = remoteHeight): Boolean {
        val target = oneToOneScale(remoteW, remoteH)
        return target > 1.05f && abs(viewport.scale - target) < 0.05f
    }

    fun setOneToOneZoom(remoteW: Int = remoteWidth, remoteH: Int = remoteHeight) {
        val target = oneToOneScale(remoteW, remoteH)
        viewport = ViewportTransform(scale = target, offsetX = 0f, offsetY = 0f).clamp(viewWidth, viewHeight)
        emit(TouchInputEvent.ViewportChanged(viewport))
    }

    fun onSingleDown(x: Float, y: Float, nowMs: Long) {
        pointerCount = 1
        maxPointersInGesture = 1
        downTimeMs = nowMs
        downX = x
        downY = y
        lastX = x
        lastY = y
        movedBeyondSlop = false
        longPressTriggered = false
        draggingLeft = false
        multiMoved = false

        if (mode == TouchMode.DIRECT) {
            val (rx, ry) = viewport.screenToRemote(x, y, viewWidth, viewHeight, remoteWidth, remoteHeight)
            cursorX = rx
            cursorY = ry
            emit(TouchInputEvent.PointerMotion(rx, ry))
        }
    }

    fun onSecondDown(x0: Float, y0: Float, x1: Float, y1: Float) {
        pointerCount = 2
        maxPointersInGesture = 2
        lastSpan = hypot(x1 - x0, y1 - y0).coerceAtLeast(1f)
        lastMidX = (x0 + x1) * 0.5f
        lastMidY = (y0 + y1) * 0.5f
        multiMoved = false
        if (draggingLeft) {
            draggingLeft = false
            emit(TouchInputEvent.PointerButton(mouseLeftCode, false))
        }
    }

    /**
     * 定时触发（或 move 时检测）：单指按住超过 longPressMs 且未明显滑动。
     */
    fun checkLongPress(nowMs: Long) {
        if (pointerCount == 1 && maxPointersInGesture == 1 && !movedBeyondSlop && !longPressTriggered
            && (nowMs - downTimeMs) >= longPressMs
        ) {
            longPressTriggered = true
            emit(TouchInputEvent.HapticTick)
            if (mode == TouchMode.TOUCHPAD) {
                draggingLeft = true
                emit(TouchInputEvent.PointerButton(mouseLeftCode, true))
            } else {
                // 直触模式：长按弹出右键菜单
                emit(TouchInputEvent.PointerButton(mouseRightCode, true))
                emit(TouchInputEvent.PointerButton(mouseRightCode, false))
            }
        }
    }

    fun onSingleMove(x: Float, y: Float, nowMs: Long) {
        if (pointerCount != 1) return
        val dx = x - lastX
        val dy = y - lastY
        lastX = x
        lastY = y
        if (!movedBeyondSlop && hypot(x - downX, y - downY) > touchSlopPx) {
            movedBeyondSlop = true
        }
        checkLongPress(nowMs)

        if (mode == TouchMode.TOUCHPAD) {
            val speed = hypot(dx, dy)
            val accel = (1.0f + (speed / 28f).coerceAtMost(2.2f)) * (1f / viewport.scale.coerceAtLeast(1f)) * 1.35f
            val rdx = dx * accel
            val rdy = dy * accel
            if (remoteRelativeMode) {
                emit(TouchInputEvent.PointerRelative(rdx, rdy))
            } else {
                cursorX = (cursorX + rdx).coerceIn(0f, (remoteWidth - 1).coerceAtLeast(0).toFloat())
                cursorY = (cursorY + rdy).coerceIn(0f, (remoteHeight - 1).coerceAtLeast(0).toFloat())
                emit(TouchInputEvent.PointerMotion(cursorX, cursorY))
            }
        } else {
            if (!longPressTriggered) {
                val (rx, ry) = viewport.screenToRemote(x, y, viewWidth, viewHeight, remoteWidth, remoteHeight)
                cursorX = rx
                cursorY = ry
                if (movedBeyondSlop && !draggingLeft) {
                    draggingLeft = true
                    emit(TouchInputEvent.PointerButton(mouseLeftCode, true))
                }
                emit(TouchInputEvent.PointerMotion(rx, ry))
            }
        }
    }

    fun onTwoPointerMove(x0: Float, y0: Float, x1: Float, y1: Float) {
        if (pointerCount < 2) return
        val span = hypot(x1 - x0, y1 - y0).coerceAtLeast(1f)
        val midX = (x0 + x1) * 0.5f
        val midY = (y0 + y1) * 0.5f
        val dSpan = span - lastSpan
        val dMidX = midX - lastMidX
        val dMidY = midY - lastMidY
        lastSpan = span
        lastMidX = midX
        lastMidY = midY

        if (hypot(dMidX, dMidY) > 2f || abs(dSpan) > 2f) {
            multiMoved = true
        }

        val spanRatio = span / (span - dSpan).coerceAtLeast(1f)
        val pinchDominant = abs(dSpan) > 4f && abs(dSpan) > hypot(dMidX, dMidY) * 0.8f

        if (pinchDominant) {
            viewport = viewport.copy(scale = viewport.scale * spanRatio).clamp(viewWidth, viewHeight)
            emit(TouchInputEvent.ViewportChanged(viewport))
        } else if (viewport.scale > 1.05f && mode == TouchMode.DIRECT) {
            // 直触放大状态下双指拖动平移本地视口
            viewport = viewport.copy(
                offsetX = viewport.offsetX + dMidX,
                offsetY = viewport.offsetY + dMidY,
            ).clamp(viewWidth, viewHeight)
            emit(TouchInputEvent.ViewportChanged(viewport))
        } else {
            // 双指同向滑动 -> 平滑滚轮
            val wheelY = dMidY / 42f
            val wheelX = -dMidX / 42f
            if (abs(wheelX) > 0.01f || abs(wheelY) > 0.01f) {
                emit(TouchInputEvent.PointerWheel(wheelX, wheelY))
            }
        }
    }

    fun onUp(nowMs: Long) {
        if (draggingLeft) {
            draggingLeft = false
            emit(TouchInputEvent.PointerButton(mouseLeftCode, false))
        } else if (maxPointersInGesture == 1 && !movedBeyondSlop && !longPressTriggered && (nowMs - downTimeMs) <= tapMaxMs) {
            emit(TouchInputEvent.PointerButton(mouseLeftCode, true))
            emit(TouchInputEvent.PointerButton(mouseLeftCode, false))
        } else if (maxPointersInGesture == 2 && !multiMoved && (nowMs - downTimeMs) <= tapMaxMs + 100L) {
            emit(TouchInputEvent.PointerButton(mouseRightCode, true))
            emit(TouchInputEvent.PointerButton(mouseRightCode, false))
        }
        pointerCount = 0
        maxPointersInGesture = 0
        movedBeyondSlop = false
        longPressTriggered = false
    }

    fun onCancel() {
        if (draggingLeft) {
            draggingLeft = false
            emit(TouchInputEvent.PointerButton(mouseLeftCode, false))
        }
        pointerCount = 0
        maxPointersInGesture = 0
        movedBeyondSlop = false
        longPressTriggered = false
    }
}
