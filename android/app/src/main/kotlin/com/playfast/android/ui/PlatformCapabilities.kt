package com.playfast.android.ui

/**
 * 跨端统一平台能力开关（对齐 docs/android-architecture.md §7.2）。
 * 用于驱动首页卡片、独立设置页 Tab 与会话工具栏显隐，避免双端功能漂移。
 */
data class PlatformCapabilities(
    val supportsHostRole: Boolean,
    val isTouchDevice: Boolean,
    val supportsLocalAiPackages: Boolean,
    val supportsWindowsService: Boolean,
    val supportsSystemKeyGrab: Boolean,
    val supportsLocalPlaybookFile: Boolean,
    val supportsDesktopFileDrop: Boolean,
) {
    companion object {
        val AndroidController = PlatformCapabilities(
            supportsHostRole = false,
            isTouchDevice = true,
            supportsLocalAiPackages = false,
            supportsWindowsService = false,
            supportsSystemKeyGrab = false,
            supportsLocalPlaybookFile = false,
            supportsDesktopFileDrop = false,
        )
    }
}
