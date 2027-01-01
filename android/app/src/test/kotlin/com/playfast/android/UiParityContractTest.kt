package com.playfast.android

import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.nativebridge.DisplayModeItem
import com.playfast.android.nativebridge.DisplayModesSnapshot
import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.components.normalizePlatformKey
import com.playfast.android.ui.session.TouchInputEngine
import com.playfast.android.ui.theme.DarkPlayfastPalette
import com.playfast.android.ui.theme.LightPlayfastPalette
import com.playfast.android.ui.theme.PlayfastPalette
import com.playfast.android.ui.theme.ThemeMode
import com.playfast.android.ui.theme.latencyTierColor
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class UiParityContractTest {
    private fun resolveRepoRoot(): File {
        val prop = System.getProperty("playfast.repo.root")?.trim().orEmpty()
        if (prop.isNotEmpty()) {
            val f = File(prop)
            if (File(f, "docs/ui-contract.json").isFile) return f
        }
        val candidates = listOf(File("../.."), File(".."), File("."))
        return candidates.firstOrNull { File(it, "docs/ui-contract.json").isFile }
            ?: error("Could not locate docs/ui-contract.json from ${File(".").absolutePath}")
    }

    private fun parseHexColorArgb(hex: String): Long {
        val clean = hex.trim().removePrefix("#")
        require(clean.length == 6) { "Expected #RRGGBB hex color, got: $hex" }
        return 0xFF000000L or clean.toLong(16)
    }

    private fun assertPaletteMatches(expectedObj: JSONObject, palette: PlayfastPalette) {
        val actual = mapOf(
            "bg" to palette.bg,
            "sidebarBg" to palette.sidebarBg,
            "panel" to palette.panel,
            "inset" to palette.inset,
            "well" to palette.well,
            "line" to palette.line,
            "ink" to palette.ink,
            "muted" to palette.muted,
            "accent" to palette.accent,
            "onAccent" to palette.onAccent,
            "success" to palette.success,
            "caution" to palette.caution,
            "warning" to palette.warning,
            "dangerFill" to palette.dangerFill,
            "dangerInk" to palette.dangerInk,
        )
        for ((key, color) in actual) {
            val expectedHex = expectedObj.getString(key)
            val expectedArgb = parseHexColorArgb(expectedHex)
            val actualArgb = color.value.shr(32).toLong() and 0xFFFFFFFFL
            assertEquals("Token mismatch for '$key' (expected $expectedHex)", expectedArgb, actualArgb)
        }
        assertEquals(expectedObj.length(), actual.size)
    }

    @Test
    fun themeModeAndDesktopTokensMatchUiContractJson() {
        val repoRoot = resolveRepoRoot()
        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))

        val modesArr = contract.getJSONArray("theme_modes")
        val expectedModes = List(modesArr.length()) { modesArr.getString(it) }
        assertEquals(expectedModes, ThemeMode.entries.map { it.id })
        assertEquals(ThemeMode.SYSTEM, ThemeMode.fromId("unknown"))
        assertEquals(ThemeMode.LIGHT, ThemeMode.fromId("light"))
        assertEquals(ThemeMode.DARK, ThemeMode.fromId("DARK"))

        val tokens = contract.getJSONObject("tokens")
        assertPaletteMatches(tokens.getJSONObject("dark"), DarkPlayfastPalette)
        assertPaletteMatches(tokens.getJSONObject("light"), LightPlayfastPalette)

        val thresholds = contract.getJSONObject("thresholds")
        val goodBelow = thresholds.getLong("latency_good_below_ms")
        val warnBelow = thresholds.getLong("latency_warn_below_ms")
        assertEquals(thresholds.getInt("max_saved_devices"), DeviceHistoryLogic.MAX_DEVICES)

        assertEquals(DarkPlayfastPalette.muted, latencyTierColor(-1L, DarkPlayfastPalette))
        assertEquals(DarkPlayfastPalette.success, latencyTierColor(goodBelow - 1L, DarkPlayfastPalette))
        assertEquals(DarkPlayfastPalette.caution, latencyTierColor(goodBelow, DarkPlayfastPalette))
        assertEquals(DarkPlayfastPalette.caution, latencyTierColor(warnBelow - 1L, DarkPlayfastPalette))
        assertEquals(DarkPlayfastPalette.dangerInk, latencyTierColor(warnBelow, DarkPlayfastPalette))
    }

    @Test
    fun platformCapabilitiesCoreTermsAndSettingsTabsMatchUiContractJson() {
        val repoRoot = resolveRepoRoot()
        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))
        val expectedCaps = contract.getJSONObject("platform_capabilities").getJSONObject("android_controller")

        val caps = PlatformCapabilities.AndroidController
        assertEquals(expectedCaps.getBoolean("supportsHostRole"), caps.supportsHostRole)
        assertEquals(expectedCaps.getBoolean("isTouchDevice"), caps.isTouchDevice)
        assertEquals(expectedCaps.getBoolean("supportsLocalAiPackages"), caps.supportsLocalAiPackages)
        assertEquals(expectedCaps.getBoolean("supportsWindowsService"), caps.supportsWindowsService)
        assertEquals(expectedCaps.getBoolean("supportsSystemKeyGrab"), caps.supportsSystemKeyGrab)

        val homeSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/home/HomeScreen.kt",
        ).readText(Charsets.UTF_8)
        val coreTerms = contract.getJSONArray("core_terms")
        for (i in 0 until coreTerms.length()) {
            val term = coreTerms.getString(i)
            assertTrue("HomeScreen.kt missing core term '$term'", homeSrc.contains(term))
        }

        val settingsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/settings/SettingsScreen.kt",
        ).readText(Charsets.UTF_8)
        val tabsArr = contract.getJSONArray("settings_tabs")
        for (i in 0 until tabsArr.length()) {
            val tabObj = tabsArr.getJSONObject(i)
            val tabId = tabObj.getString("id")
            val req = if (tabObj.isNull("requires")) "" else tabObj.optString("requires")
            if (req.isEmpty() || (req == "supportsWindowsService" && caps.supportsWindowsService)) {
                assertTrue(
                    "SettingsScreen.kt missing settings tab '$tabId'",
                    settingsSrc.contains("\"$tabId\""),
                )
            }
        }

        assertEquals("windows", normalizePlatformKey("Win32"))
        assertEquals("macos", normalizePlatformKey("Darwin"))
        assertEquals("android", normalizePlatformKey("Android"))
        assertEquals("ios", normalizePlatformKey("iPadOS"))
        assertEquals("device", normalizePlatformKey("linux"))
    }

    @Test
    fun touchEngineOneToOneZoomComputesExactScaleAndResets() {
        val engine = TouchInputEngine(emit = {})
        engine.viewWidth = 960f
        engine.viewHeight = 540f
        engine.remoteWidth = 1920
        engine.remoteHeight = 1080

        assertEquals(2.0f, engine.oneToOneScale(), 0.01f)
        assertFalse(engine.isNearOneToOne())

        engine.setOneToOneZoom()
        assertEquals(2.0f, engine.viewport.scale, 0.01f)
        assertTrue(engine.isNearOneToOne())

        engine.resetZoom()
        assertEquals(1.0f, engine.viewport.scale, 0.01f)
        assertFalse(engine.isNearOneToOne())
    }

    @Test
    fun streamResolutionAndBitrateContractMatchesSharedClientCore() {
        val repoRoot = resolveRepoRoot()
        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))
        val thresholds = contract.getJSONObject("thresholds")
        val minKbps = thresholds.getInt("stream_min_bitrate_kbps")
        val maxKbps = thresholds.getInt("stream_max_bitrate_kbps")
        val defaultKbps = thresholds.getInt("stream_default_bitrate_kbps")

        assertEquals(defaultKbps, PlayfastClientNative.clampStreamBitrateKbps(0))
        assertEquals(minKbps, PlayfastClientNative.clampStreamBitrateKbps(100))
        assertEquals(maxKbps, PlayfastClientNative.clampStreamBitrateKbps(500000))
        assertEquals(35000, PlayfastClientNative.clampStreamBitrateKbps(35000))

        val settingsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/settings/SettingsScreen.kt",
        ).readText(Charsets.UTF_8)
        val sessionSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/session/SessionScreen.kt",
        ).readText(Charsets.UTF_8)

        val resModes = contract.getJSONArray("stream_resolution_modes")
        for (i in 0 until resModes.length()) {
            val mode = resModes.getString(i)
            assertEquals(mode, PlayfastClientNative.normalizeResolutionModeStr(mode))
            assertTrue("SettingsScreen.kt missing resolution mode '$mode'", settingsSrc.contains("\"$mode\""))
            assertTrue("SessionScreen.kt missing resolution mode '$mode'", sessionSrc.contains("\"$mode\""))
        }

        val brModes = contract.getJSONArray("stream_bitrate_modes")
        for (i in 0 until brModes.length()) {
            val mode = brModes.getString(i)
            assertEquals(mode, PlayfastClientNative.normalizeBitrateModeStr(mode))
        }

        assertEquals(0 to 0, PlayfastClientNative.computeEffectiveViewPair("native", 1280, 720, 2560, 1440))
        assertEquals(1280 to 720, PlayfastClientNative.computeEffectiveViewPair("adaptive", 1280, 720, 2560, 1440))
        assertEquals(1920 to 1080, PlayfastClientNative.computeEffectiveViewPair("cap_1080p", 1280, 720, 2560, 1440))
        assertEquals(1080 to 1920, PlayfastClientNative.computeEffectiveViewPair("cap_1080p", 1280, 720, 1440, 2560))

        // Agent dialects & slow reasoning efforts contract parity
        val agentDialects = contract.getJSONArray("agent_dialects")
        for (i in 0 until agentDialects.length()) {
            val d = agentDialects.getString(i)
            assertEquals(d, com.playfast.android.data.AgentSettingsLogic.normalizeDialect(d))
        }
        val slowEfforts = contract.getJSONArray("slow_reasoning_efforts")
        for (i in 0 until slowEfforts.length()) {
            val ef = slowEfforts.getString(i)
            assertEquals(ef, com.playfast.android.data.AgentSettingsLogic.normalizeSlowReasoningEffort(ef))
        }

        // Unlock credential kinds contract + local-only unlock history preservation
        val unlockKinds = contract.getJSONArray("unlock_credential_kinds")
        for (i in 0 until unlockKinds.length()) {
            val k = unlockKinds.getString(i)
            assertEquals(k, DeviceHistoryLogic.normalizeUnlockKind(k))
        }
        assertTrue(DeviceHistoryLogic.isValidUnlockSecret("MyPass!123"))
        assertFalse(DeviceHistoryLogic.isValidUnlockSecret(""))
        val fpA = "a".repeat(64)
        val fpB = "b".repeat(64)
        val base = DeviceHistoryLogic.upsertConfirmed(
            existing = emptyList(),
            deviceId = "123456789",
            hostName = "PC",
            platform = "windows",
            certFingerprint = fpA,
            encryptedAccessCode = "ENC_PAIR",
            nowMs = 1000L,
        )
        val withUnlock = DeviceHistoryLogic.setUnlockCredential(base, "123456789", "ENC_UNLOCK", "pin", true)
        assertTrue(withUnlock.first().hasUnlockSecret)
        assertEquals("pin", withUnlock.first().unlockKind)
        assertTrue(withUnlock.first().autoUnlock)
        val changedFp = DeviceHistoryLogic.upsertConfirmed(
            existing = withUnlock,
            deviceId = "123456789",
            hostName = "PC",
            platform = "windows",
            certFingerprint = fpB,
            encryptedAccessCode = "ENC_PAIR2",
            nowMs = 2000L,
        )
        assertFalse(changedFp.first().hasUnlockSecret)
    }

    @Test
    fun displayModesFlatIntArrayParsingAndUnlockSecretGuards() {
        val snap = DisplayModesSnapshot.fromFlatIntArray(
            flat = intArrayOf(1920, 1080, 60, 2560, 1440, 144, 0, 1080, 60, 1280),
            meta = intArrayOf(1, 3840, 2160),
        )
        assertTrue(snap.modified)
        assertEquals(3840, snap.originalWidth)
        assertEquals(2160, snap.originalHeight)
        assertEquals(
            listOf(DisplayModeItem(1920, 1080, 60), DisplayModeItem(2560, 1440, 144)),
            snap.modes,
        )
        assertTrue(DisplayModesSnapshot.fromFlatIntArray(null, intArrayOf(0, 0, 0)).modes.isEmpty())

        // UTF-8 128-byte unlock secret boundary (CJK char = 3 bytes in UTF-8)
        assertTrue(DeviceHistoryLogic.isValidUnlockSecret("密".repeat(42))) // 126 bytes
        assertFalse(DeviceHistoryLogic.isValidUnlockSecret("密".repeat(43))) // 129 bytes
        assertFalse(DeviceHistoryLogic.isValidUnlockSecret("abc\ndef"))
        assertFalse(DeviceHistoryLogic.isValidUnlockSecret("abc\rdef"))

        val repoRoot = resolveRepoRoot()
        val sessionSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/session/SessionScreen.kt",
        ).readText(Charsets.UTF_8)
        val homeSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/home/HomeScreen.kt",
        ).readText(Charsets.UTF_8)
        assertTrue(sessionSrc.contains("sendRemoteCtrlAltDel"))
        assertTrue(sessionSrc.contains("DeviceHistoryLogic.isValidUnlockSecret"))
        assertTrue(homeSrc.contains("DeviceHistoryLogic.isValidUnlockSecret"))
    }
}
