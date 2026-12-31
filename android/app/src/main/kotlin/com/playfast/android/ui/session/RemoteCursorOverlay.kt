package com.playfast.android.ui.session

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import com.playfast.android.nativebridge.RemoteCursorUpdate
import java.nio.ByteBuffer
import kotlin.math.roundToInt

/**
 * 缓存远端彩色光标 RGBA32 位图，避免每帧重建 Bitmap。
 */
class CursorBitmapCache {
    var serial: Long = 0L
        private set
    var bitmap: ImageBitmap? = null
        private set
    var width: Int = 0
        private set
    var height: Int = 0
        private set
    var hotspotX: Int = 0
        private set
    var hotspotY: Int = 0
        private set

    fun update(cursor: RemoteCursorUpdate) {
        if (!cursor.hasShape || cursor.rgba == null || cursor.width <= 0 || cursor.height <= 0) return
        if (cursor.serial == serial && bitmap != null) return
        runCatching {
            val bmp = Bitmap.createBitmap(cursor.width, cursor.height, Bitmap.Config.ARGB_8888)
            bmp.copyPixelsFromBuffer(ByteBuffer.wrap(cursor.rgba))
            bitmap = bmp.asImageBitmap()
            width = cursor.width
            height = cursor.height
            hotspotX = cursor.hotspotX
            hotspotY = cursor.hotspotY
            serial = cursor.serial
        }
    }
}

/**
 * 独立叠在 SurfaceView 上方的轻量透明 Canvas：按远端缩放/平移视口对齐绘制彩色光标与热点。
 */
@Composable
fun RemoteCursorOverlay(
    visible: Boolean,
    cursorX: Float,
    cursorY: Float,
    remoteWidth: Int,
    remoteHeight: Int,
    viewport: ViewportTransform,
    bitmapCache: CursorBitmapCache,
    modifier: Modifier = Modifier,
) {
    if (!visible || remoteWidth <= 0 || remoteHeight <= 0) return
    val img = bitmapCache.bitmap ?: return
    Canvas(modifier = modifier.fillMaxSize()) {
        val rect = viewport.contentRect(size.width, size.height, remoteWidth, remoteHeight)
        val drawW = (rect[2] - rect[0]).coerceAtLeast(1f)
        val drawH = (rect[3] - rect[1]).coerceAtLeast(1f)
        val scaleX = drawW / remoteWidth.toFloat()
        val scaleY = drawH / remoteHeight.toFloat()
        val cx = rect[0] + cursorX * scaleX
        val cy = rect[1] + cursorY * scaleY
        val targetW = (bitmapCache.width * scaleX.coerceAtLeast(0.85f)).roundToInt().coerceAtLeast(16)
        val targetH = (bitmapCache.height * scaleY.coerceAtLeast(0.85f)).roundToInt().coerceAtLeast(16)
        val hotX = (bitmapCache.hotspotX * (targetW.toFloat() / bitmapCache.width.coerceAtLeast(1))).roundToInt()
        val hotY = (bitmapCache.hotspotY * (targetH.toFloat() / bitmapCache.height.coerceAtLeast(1))).roundToInt()
        drawImage(
            image = img,
            dstOffset = IntOffset(cx.roundToInt() - hotX, cy.roundToInt() - hotY),
            dstSize = IntSize(targetW, targetH),
        )
    }
}
