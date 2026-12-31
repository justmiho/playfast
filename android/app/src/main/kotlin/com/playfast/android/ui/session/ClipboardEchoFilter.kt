package com.playfast.android.ui.session

/**
 * 剪贴板防回声过滤器（对齐 core/src/net/clipboard_filter.h）：
 * 刚将远端剪贴板写入 Android 系统剪贴板后，抑制 echoWindowMs 窗口内相同内容的回发。
 */
class ClipboardEchoFilter(
    private val echoWindowMs: Long = 1500L,
) {
    private var lastRemoteText: String? = null
    private var lastRemoteAtMs: Long = 0L

    fun noteRemoteWrite(text: String, nowMs: Long) {
        lastRemoteText = text
        lastRemoteAtMs = nowMs
    }

    fun shouldEmitLocalChange(text: String, nowMs: Long): Boolean {
        if (text.isEmpty()) return false
        val remote = lastRemoteText
        if (remote != null && remote == text && nowMs >= lastRemoteAtMs && (nowMs - lastRemoteAtMs) <= echoWindowMs) {
            return false
        }
        return true
    }

    fun reset() {
        lastRemoteText = null
        lastRemoteAtMs = 0L
    }
}
