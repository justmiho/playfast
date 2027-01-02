package com.playfast.android

import androidx.compose.ui.text.AnnotatedString
import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.data.ServerBundleParser
import com.playfast.android.nativebridge.DisplayModeItem
import com.playfast.android.nativebridge.DisplayModesSnapshot
import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.components.ControlCodeVisualTransformation
import com.playfast.android.ui.components.normalizePlatformKey
import com.playfast.android.ui.session.TouchInputEngine
import com.playfast.android.ui.session.pickBestMatchingDisplayMode
import com.playfast.android.ui.theme.DarkGlassTokens
import com.playfast.android.ui.theme.DarkLiquidGlassPalette
import com.playfast.android.ui.theme.DarkPlayfastPalette
import com.playfast.android.ui.theme.LightGlassTokens
import com.playfast.android.ui.theme.LightLiquidGlassPalette
import com.playfast.android.ui.theme.LightPlayfastPalette
import com.playfast.android.ui.theme.LiquidGlassPalette
import com.playfast.android.ui.theme.PfCaptionTokens
import com.playfast.android.ui.theme.PfControlRuleTokens
import com.playfast.android.ui.theme.PfGlassOptics
import com.playfast.android.ui.theme.PfMobileTabBarTokens
import com.playfast.android.ui.theme.PfMotion
import com.playfast.android.ui.theme.PfRadii
import com.playfast.android.ui.theme.PlayfastPalette
import com.playfast.android.ui.theme.ThemeMode
import com.playfast.android.ui.theme.glassLatencyTierColor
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
        return when (clean.length) {
            6 -> 0xFF000000L or clean.toLong(16)
            8 -> clean.toULong(16).toLong() and 0xFFFFFFFFL
            else -> error("Expected #RRGGBB or #AARRGGBB hex color, got: $hex")
        }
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

    private fun assertLiquidGlassPaletteMatches(expectedObj: JSONObject, palette: LiquidGlassPalette) {
        val actual = mapOf(
            "page" to palette.page,
            "wall" to palette.wall,
            "ink" to palette.ink,
            "muted" to palette.muted,
            "faint" to palette.faint,
            "g1" to palette.g1,
            "g2" to palette.g2,
            "gs1" to palette.gs1,
            "gs2" to palette.gs2,
            "sheen" to palette.sheen,
            "field" to palette.field,
            "fieldFocus" to palette.fieldFocus,
            "rimA" to palette.rimA,
            "rimB" to palette.rimB,
            "rimC" to palette.rimC,
            "hi" to palette.hi,
            "shadow" to palette.shadow,
            "shadowTint" to palette.shadowTint,
            "accent" to palette.accent,
            "accentTop" to palette.accentTop,
            "accent2" to palette.accent2,
            "onAccent" to palette.onAccent,
            "onSecondary" to palette.onSecondary,
            "ok" to palette.ok,
            "warn" to palette.warn,
            "err" to palette.err,
            "errFill" to palette.errFill,
            "errTop" to palette.errTop,
            "info" to palette.info,
            "hair" to palette.hair,
            "ring" to palette.ring,
            "scrim" to palette.scrim,
            "menuA" to palette.menuA,
            "menuB" to palette.menuB,
            "menuBg" to palette.menuBg,
            "tipBg" to palette.tipBg,
            "sbarTop" to palette.sbarTop,
            "sbarBot" to palette.sbarBot,
            "overlayA" to palette.overlayA,
            "overlayB" to palette.overlayB,
            "overlayFallbackA" to palette.overlayFallbackA,
            "overlayFallbackB" to palette.overlayFallbackB,
            "overlayInk" to palette.overlayInk,
            "overlayTextShadow" to palette.overlayTextShadow,
            "lockbarA" to palette.lockbarA,
            "lockbarB" to palette.lockbarB,
            "lockbarInk" to palette.lockbarInk,
            "dropBg" to palette.dropBg,
            "dropCardBg" to palette.dropCardBg,
            "crystalA" to palette.crystalA,
            "crystalB" to palette.crystalB,
            "crystalSmoke" to palette.crystalSmoke,
            "crystalInk" to palette.crystalInk,
            "orbBgA" to palette.orbBgA,
            "orbBgB" to palette.orbBgB,
            "brainPurple" to palette.brainPurple,
            "activeHighlightInk" to palette.activeHighlightInk,
            "sessionTileBg" to palette.sessionTileBg,
            "sessionTileBorder" to palette.sessionTileBorder,
            "sessionTileActiveBg" to palette.sessionTileActiveBg,
            "sessionTileActiveBorder" to palette.sessionTileActiveBorder,
            "sessionTileActiveInk" to palette.sessionTileActiveInk,
            "sessionTileDangerBg" to palette.sessionTileDangerBg,
            "sessionTileDangerBorder" to palette.sessionTileDangerBorder,
            "sessionTileDangerInk" to palette.sessionTileDangerInk,
            "sessionChipBg" to palette.sessionChipBg,
            "sessionChipBorder" to palette.sessionChipBorder,
            "sessionPillActiveBg" to palette.sessionPillActiveBg,
            "sessionPillActiveBorder" to palette.sessionPillActiveBorder,
            "sessionPillIdleBg" to palette.sessionPillIdleBg,
            "sessionPillIdleBorder" to palette.sessionPillIdleBorder,
            "goalCyan" to palette.goalCyan,
            "goalAmber" to palette.goalAmber,
            "avatarStart" to palette.avatarStart,
            "avatarEnd" to palette.avatarEnd,
            "brandSparkTop" to palette.brandSparkTop,
            "toastInfoBg" to palette.toastInfoBg,
            "toastInfoBorder" to palette.toastInfoBorder,
            "toastOkBg" to palette.toastOkBg,
            "toastOkBorder" to palette.toastOkBorder,
            "toastWarnBg" to palette.toastWarnBg,
            "toastWarnBorder" to palette.toastWarnBorder,
            "aiCursorRipple" to palette.aiCursorRipple,
            "aiCursorRing" to palette.aiCursorRing,
            "aiCursorBadgeA" to palette.aiCursorBadgeA,
            "aiCursorBadgeB" to palette.aiCursorBadgeB,
            "aiCursorBadgeInk" to palette.aiCursorBadgeInk,
            "aiOrbRecBg" to palette.aiOrbRecBg,
            "aiOrbGoalRunBg" to palette.aiOrbGoalRunBg,
            "aiOrbGoalPausedBg" to palette.aiOrbGoalPausedBg,
            "aiOrbRecAccent" to palette.aiOrbRecAccent,
            "aiOrbBusyInk" to palette.aiOrbBusyInk,
            "aiOrbCometMid" to palette.aiOrbCometMid,
            "aiStopFill" to palette.aiStopFill,
            "aiStateOff" to palette.aiStateOff,
            "aiStateAsr" to palette.aiStateAsr,
            "aiStateExec" to palette.aiStateExec,
            "aiStateListen" to palette.aiStateListen,
            "aiStateIdle" to palette.aiStateIdle,
            "themeThumbLightA" to palette.themeThumbLightA,
            "themeThumbLightB" to palette.themeThumbLightB,
            "themeThumbLightC" to palette.themeThumbLightC,
            "themeThumbDarkA" to palette.themeThumbDarkA,
            "themeThumbDarkB" to palette.themeThumbDarkB,
            "themeThumbDarkC" to palette.themeThumbDarkC,
        )
        for ((key, color) in actual) {
            val expectedHex = expectedObj.getString(key)
            val expectedArgb = parseHexColorArgb(expectedHex)
            val actualArgb = color.value.shr(32).toLong() and 0xFFFFFFFFL
            assertEquals("LiquidGlass token mismatch for '$key' (expected $expectedHex)", expectedArgb, actualArgb)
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
    fun liquidGlassTokensAndRadiiMatchUiContractJson() {
        val repoRoot = resolveRepoRoot()
        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))
        val lg = contract.getJSONObject("liquid_glass")

        assertLiquidGlassPaletteMatches(lg.getJSONObject("dark"), DarkLiquidGlassPalette)
        assertLiquidGlassPaletteMatches(lg.getJSONObject("light"), LightLiquidGlassPalette)

        assertEquals(DarkLiquidGlassPalette.accent, DarkGlassTokens.accent)
        assertEquals(LightLiquidGlassPalette.accent, LightGlassTokens.accent)
        assertEquals(DarkLiquidGlassPalette.lockbarA, DarkGlassTokens.lockBarA)
        assertEquals(LightLiquidGlassPalette.lockbarA, LightGlassTokens.lockBarA)

        val radii = lg.getJSONObject("radii")
        assertEquals(radii.getInt("pill").toFloat(), PfRadii.Pill.value, 0.01f)
        assertEquals(radii.getInt("glass").toFloat(), PfRadii.Glass.value, 0.01f)
        assertEquals(radii.getInt("dlg").toFloat(), PfRadii.Dlg.value, 0.01f)
        assertEquals(radii.getInt("sc").toFloat(), PfRadii.Sc.value, 0.01f)
        assertEquals(radii.getInt("banner").toFloat(), PfRadii.Banner.value, 0.01f)
        assertEquals(radii.getInt("input").toFloat(), PfRadii.Input.value, 0.01f)
        assertEquals(radii.getInt("gly").toFloat(), PfRadii.Gly.value, 0.01f)

        val motion = lg.getJSONObject("motion")
        assertEquals(motion.getInt("fast_ms"), PfMotion.FastMs)
        assertEquals(motion.getInt("normal_ms"), PfMotion.NormalMs)
        assertEquals(motion.getInt("pop_ms"), PfMotion.PopMs)
        assertEquals(motion.getInt("spring_ms"), PfMotion.SpringMs)

        // v2 Caption dual-color tokens (User mint green vs AI ice blue vs Warn amber)
        val caption = lg.getJSONObject("caption")
        assertEquals(parseHexColorArgb(caption.getString("user_ink")), PfCaptionTokens.UserInk.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("user_prev_ink")), PfCaptionTokens.UserPrevInk.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("user_dot")), PfCaptionTokens.UserDot.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("ai_ink")), PfCaptionTokens.AiInk.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("ai_dot")), PfCaptionTokens.AiDot.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("warn_ink")), PfCaptionTokens.WarnInk.value.shr(32).toLong() and 0xFFFFFFFFL)
        assertEquals(parseHexColorArgb(caption.getString("warn_dot")), PfCaptionTokens.WarnDot.value.shr(32).toLong() and 0xFFFFFFFFL)

        // v2 Option 1 (方案 1) ND Multiplicative Frosted Glass optics & mobile TabBar / control rules
        val blur = lg.getJSONObject("blur")
        assertEquals(blur.getInt("session_overlay_blur_px").toFloat(), PfGlassOptics.SessionOverlayBlur.value, 0.01f)
        assertEquals(blur.getDouble("dark_overlay_saturate").toFloat(), PfGlassOptics.DarkOverlaySaturate, 0.001f)
        assertEquals(blur.getDouble("dark_overlay_brightness").toFloat(), PfGlassOptics.DarkOverlayBrightness, 0.001f)
        assertEquals(blur.getDouble("dark_menu_brightness").toFloat(), PfGlassOptics.DarkMenuBrightness, 0.001f)
        assertEquals(0x00FFFFFFL, DarkLiquidGlassPalette.sheen.value.shr(32).toLong() and 0xFFFFFFFFL)

        val tabbar = lg.getJSONObject("mobile_tabbar")
        assertEquals(tabbar.getBoolean("icon_only"), PfMobileTabBarTokens.IconOnly)
        assertEquals(tabbar.getBoolean("show_labels"), PfMobileTabBarTokens.ShowLabels)
        assertEquals(tabbar.getInt("icon_size_dp").toFloat(), PfMobileTabBarTokens.IconSize.value, 0.01f)

        val rules = lg.getJSONObject("control_rules")
        assertEquals(rules.getInt("segmented_max_options"), PfControlRuleTokens.SegmentedMaxOptions)
        assertEquals(rules.getInt("select_min_options"), PfControlRuleTokens.SelectMinOptions)
        assertEquals(rules.getInt("fetch_model_list_max_height_dp").toFloat(), PfControlRuleTokens.FetchModelListMaxHeight.value, 0.01f)
        assertEquals(rules.getBoolean("ai_unsaved_leave_prompt"), PfControlRuleTokens.AiUnsavedLeavePrompt)
        assertEquals(rules.getBoolean("ai_expand_auto_focus"), PfControlRuleTokens.AiExpandAutoFocus)

        val thresholds = contract.getJSONObject("thresholds")
        val goodBelow = thresholds.getLong("latency_good_below_ms")
        val warnBelow = thresholds.getLong("latency_warn_below_ms")
        assertEquals(DarkGlassTokens.faint, glassLatencyTierColor(-1L, DarkGlassTokens))
        assertEquals(DarkGlassTokens.ok, glassLatencyTierColor(goodBelow - 1L, DarkGlassTokens))
        assertEquals(DarkGlassTokens.warn, glassLatencyTierColor(goodBelow, DarkGlassTokens))
        assertEquals(DarkGlassTokens.warn, glassLatencyTierColor(warnBelow - 1L, DarkGlassTokens))
        assertEquals(DarkGlassTokens.err, glassLatencyTierColor(warnBelow, DarkGlassTokens))
    }

    @Test
    fun platformCapabilitiesAndroidPrototypeTermsAndDesignSystemRedLines() {
        val repoRoot = resolveRepoRoot()
        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))
        val expectedCaps = contract.getJSONObject("platform_capabilities").getJSONObject("android_controller")

        val caps = PlatformCapabilities.AndroidController
        assertEquals(expectedCaps.getBoolean("supportsHostRole"), caps.supportsHostRole)
        assertEquals(expectedCaps.getBoolean("isTouchDevice"), caps.isTouchDevice)
        assertEquals(expectedCaps.getBoolean("supportsLocalAiPackages"), caps.supportsLocalAiPackages)
        assertEquals(expectedCaps.getBoolean("supportsWindowsService"), caps.supportsWindowsService)
        assertEquals(expectedCaps.getBoolean("supportsSystemKeyGrab"), caps.supportsSystemKeyGrab)
        assertEquals(expectedCaps.getBoolean("supportsLocalPlaybookFile"), caps.supportsLocalPlaybookFile)
        assertEquals(expectedCaps.getBoolean("supportsDesktopFileDrop"), caps.supportsDesktopFileDrop)

        val homeSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/home/HomeScreen.kt",
        ).readText(Charsets.UTF_8)
        val settingsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/settings/SettingsScreen.kt",
        ).readText(Charsets.UTF_8)
        val agentSettingsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/agent/AgentSettingsContent.kt",
        ).readText(Charsets.UTF_8)
        val sessionSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/session/SessionScreen.kt",
        ).readText(Charsets.UTF_8)
        val sessionVmSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/session/SessionViewModel.kt",
        ).readText(Charsets.UTF_8)
        val agentOverlaySrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/agent/AgentOverlay.kt",
        ).readText(Charsets.UTF_8)
        val componentsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/components/PfComponents.kt",
        ).readText(Charsets.UTF_8)

        // Settings tabs parity (display, control, network, agent, about; PC-only service excluded on Android)
        val androidCategoryIds = com.playfast.android.ui.settings.buildSettingsCategories(caps).map { it.id }
        assertEquals(listOf("display", "control", "network", "agent", "about"), androidCategoryIds)
        assertFalse("Android settings categories must not expose PC-only service tab", androidCategoryIds.contains("service"))
        val tabsArr = contract.getJSONArray("settings_tabs")
        for (i in 0 until tabsArr.length()) {
            val tabObj = tabsArr.getJSONObject(i)
            val tabId = tabObj.getString("id")
            val req = if (tabObj.isNull("requires")) "" else tabObj.optString("requires")
            if (req.isEmpty() || (req == "supportsWindowsService" && caps.supportsWindowsService)) {
                assertTrue(
                    "Android settings categories missing '$tabId'",
                    androidCategoryIds.contains(tabId),
                )
            }
        }

        // Android C-prototype 3-tab mobile shell & pages 1:1 copy verification
        val expectedHomeAndShellTerms = listOf(
            "我的设备",
            "新建连接",
            "搜索设备",
            "我的账号",
            "最近连接",
            "控制码",
            "IP 直连",
            "伙伴的控制码",
            "伙伴的 IP 地址",
            "伙伴的配对码",
            "同账号设备可留空",
            "仅 IP 直连",
            "解锁密码",
            "配对码已失效",
            "未填写中转服务器",
        )
        for (term in expectedHomeAndShellTerms) {
            assertTrue(
                "Android Home/Components missing C-prototype term '$term'",
                homeSrc.contains(term) || componentsSrc.contains(term),
            )
        }
        assertTrue(componentsSrc.contains("\"设备\"") && componentsSrc.contains("\"连接\"") && componentsSrc.contains("\"设置\""))

        val expectedSettingsAndAiTerms = listOf(
            "颜色模式",
            "默认分辨率",
            "默认码率",
            "硬件解码",
            "默认触控板模式",
            "默认静音",
            "手势",
            "中转服务器",
            "始终使用中继",
            "模型渠道",
            "思考方言",
            "执行模型",
            "规划模型",
            "语音识别",
            "上下文上限",
            "单次任务步数上限",
            "被控端 Esc 停止 AI",
            "经验手册",
            "显示 AI 光标",
            "显示字幕",
            "朗读回复",
        )
        for (term in expectedSettingsAndAiTerms) {
            assertTrue(
                "Android Settings/AgentSettings missing C-prototype term '$term'",
                settingsSrc.contains(term) || agentSettingsSrc.contains(term),
            )
        }

        val expectedSessionAndAgentTerms = listOf(
            "正在加载画面…",
            "P2P 直连",
            "中继",
            "隐私屏",
            "恢复原分辨率",
            "远端已锁屏",
            "解锁远端",
            "断开远程连接",
            "无法操作管理员窗口，需在被控端启用系统服务",
            "输入持续目标，回车开始",
            "历史记录",
            "暂无任务记录",
            "已记住：",
        )
        for (term in expectedSessionAndAgentTerms) {
            assertTrue(
                "Android Session/AgentOverlay missing C-prototype term '$term'",
                sessionSrc.contains(term) || agentOverlaySrc.contains(term),
            )
        }

        // docs/design-system.md §3 Red Lines: zero legacy jargon, zero emoji decorations, zero personal domain
        val allUiSources = listOf(
            "HomeScreen.kt" to homeSrc,
            "SettingsScreen.kt" to settingsSrc,
            "AgentSettingsContent.kt" to agentSettingsSrc,
            "SessionScreen.kt" to sessionSrc,
            "SessionViewModel.kt" to sessionVmSrc,
            "AgentOverlay.kt" to agentOverlaySrc,
            "PfComponents.kt" to componentsSrc,
        )
        val forbiddenTerms = listOf("隐私黑屏", "UDP Relay", "UIPI", "DPAPI", "💡", "✦", "你说：", listOf("alps", "ckr").joinToString(""))
        for ((name, src) in allUiSources) {
            for (bad in forbiddenTerms) {
                assertFalse("$name must not contain forbidden term '$bad'", src.contains(bad))
            }
        }

        // v2 Zero-bare-color & v2 UX architecture red lines across ALL Kotlin UI files (except generated Tokens.kt)
        val uiDir = File(repoRoot, "android/app/src/main/kotlin/com/playfast/android/ui")
        val bareColorRegex = Regex("""Color\s*\(\s*0x[0-9A-Fa-f]+""")
        val hexColorRegex = Regex("""#[0-9A-Fa-f]{6,8}\b""")
        val ktFiles = uiDir.walkTopDown().filter { it.isFile && it.extension == "kt" && it.name != "Tokens.kt" }.toList()
        assertTrue("Expected Kotlin UI files under ${uiDir.path}", ktFiles.isNotEmpty())
        for (kt in ktFiles) {
            val text = kt.readText(Charsets.UTF_8)
            assertFalse("${kt.name} must not hardcode Color(0x...) outside Tokens.kt", bareColorRegex.containsMatchIn(text))
            assertFalse("${kt.name} must not hardcode #RRGGBB/#AARRGGBB hex strings outside Tokens.kt", hexColorRegex.containsMatchIn(text))
        }
        assertTrue("SessionScreen.kt must use TextureView for AspectFit + GPU RenderEffect frosted sampling", sessionSrc.contains("RemoteTouchTextureView"))
        assertFalse("SessionScreen.kt must not use legacy SurfaceView", sessionSrc.contains("RemoteTouchSurfaceView"))
        assertTrue("AgentSettingsContent.kt must implement unsaved changes dialog", agentSettingsSrc.contains("有未保存的修改"))
        assertTrue("PfComponents.kt must implement PfSelect dropdown", componentsSrc.contains("fun <T> PfSelect("))

        val prototypeHtml = File(repoRoot, "docs/design/playfast_c_full_prototype.html").readText(Charsets.UTF_8)
        assertFalse("Prototype HTML must retain ONLY Option 1 (no GLASS_MODES toggle)", prototypeHtml.contains("GLASS_MODES"))
        assertFalse("Prototype HTML must retain ONLY Option 1 (no data-glass attribute)", prototypeHtml.contains("data-glass"))

        // ControlCodeVisualTransformation 3-digit grouping & offset round-trip
        val vt = ControlCodeVisualTransformation()
        val transformed = vt.filter(AnnotatedString("612970771"))
        assertEquals("612 970 771", transformed.text.text)
        assertEquals(0, transformed.offsetMapping.originalToTransformed(0))
        assertEquals(3, transformed.offsetMapping.originalToTransformed(3))
        assertEquals(5, transformed.offsetMapping.originalToTransformed(4))
        assertEquals(11, transformed.offsetMapping.originalToTransformed(9))
        for (orig in 0..9) {
            val tx = transformed.offsetMapping.originalToTransformed(orig)
            assertEquals(orig, transformed.offsetMapping.transformedToOriginal(tx))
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
        assertEquals(0 to 0, PlayfastClientNative.computeEffectiveViewPair("match_device", 1280, 720, 2560, 1440))
        assertEquals(1280 to 720, PlayfastClientNative.computeEffectiveViewPair("adaptive", 1280, 720, 2560, 1440))
        assertEquals(1920 to 1080, PlayfastClientNative.computeEffectiveViewPair("cap_1080p", 1280, 720, 2560, 1440))
        assertEquals(1080 to 1920, PlayfastClientNative.computeEffectiveViewPair("cap_1080p", 1280, 720, 1440, 2560))

        // Agent dialects, thinking formats & symmetrical reasoning efforts contract parity
        val agentDialects = contract.getJSONArray("agent_dialects")
        for (i in 0 until agentDialects.length()) {
            val d = agentDialects.getString(i)
            assertEquals(d, com.playfast.android.data.AgentSettingsLogic.normalizeDialect(d))
        }
        val thinkingFormats = contract.getJSONArray("agent_thinking_formats")
        for (i in 0 until thinkingFormats.length()) {
            val tf = thinkingFormats.getString(i)
            assertEquals(tf, com.playfast.android.data.AgentSettingsLogic.normalizeThinkingFormat(tf))
        }
        val allEfforts = contract.getJSONArray("agent_reasoning_efforts")
        for (i in 0 until allEfforts.length()) {
            val ef = allEfforts.getString(i)
            assertEquals(ef, com.playfast.android.data.AgentSettingsLogic.normalizeFastReasoningEffort(ef))
            assertEquals(ef, com.playfast.android.data.AgentSettingsLogic.normalizeSlowReasoningEffort(ef))
        }
        val slowEfforts = contract.getJSONArray("slow_reasoning_efforts")
        for (i in 0 until slowEfforts.length()) {
            val ef = slowEfforts.getString(i)
            assertEquals(ef, com.playfast.android.data.AgentSettingsLogic.normalizeSlowReasoningEffort(ef))
        }
        val dsProf = com.playfast.android.data.AgentSettingsLogic.inferModelThinkingProfile(
            model = "tencent-deepseek-v4.1-flash-1214",
            dialect = "deepseek",
            thinkingFormat = "auto",
            baseUrl = "https://aihub.example.com/v1",
        )
        assertEquals("low", com.playfast.android.data.AgentSettingsLogic.snapEffortToProfile("medium", dsProf, isSlowSlot = false))
        assertEquals("high", com.playfast.android.data.AgentSettingsLogic.snapEffortToProfile("medium", dsProf, isSlowSlot = true))
        val lanGpt4o = com.playfast.android.data.AgentSettingsLogic.inferModelThinkingProfile(
            model = "gpt-4o",
            dialect = "deepseek",
            thinkingFormat = "auto",
            baseUrl = "http://192.168.1.50:3000/v1",
        )
        assertFalse(lanGpt4o.supportsThinking)
        val localGlm53Prof = com.playfast.android.data.AgentSettingsLogic.inferModelThinkingProfile(
            model = "glm-5.3-flash",
            dialect = "deepseek",
            thinkingFormat = "auto",
            baseUrl = "http://127.0.0.1:3000/v1",
        )
        assertFalse(localGlm53Prof.supportsDisable)
        assertEquals("low", com.playfast.android.data.AgentSettingsLogic.snapEffortToProfile("disabled", localGlm53Prof, isSlowSlot = false))
        val minLowProf = com.playfast.android.data.AgentModelThinkingProfile(
            resolvedProtocol = "deepseek",
            resolvedFormat = "openai",
            supportsThinking = true,
            supportsDisable = false,
            minEnabledEffort = "low",
            supportedEfforts = listOf("default", "minimal", "low", "high"),
        )
        assertEquals("low", com.playfast.android.data.AgentSettingsLogic.snapEffortToProfile("disabled", minLowProf, isSlowSlot = false))
        assertTrue(dsProf.supportsThinking && dsProf.supportsDisable)
        val glm53Prof = com.playfast.android.data.AgentSettingsLogic.inferModelThinkingProfile(
            model = "glm-5.3-flash",
            dialect = "deepseek",
            thinkingFormat = "auto",
            baseUrl = "https://open.bigmodel.cn/api/paas/v4",
        )
        assertTrue(glm53Prof.supportsThinking && !glm53Prof.supportsDisable)

        // Agent context window contract & clamping parity (C-prototype SET.ai2: 上下文上限 + 64K/128K/200K/256K)
        assertEquals(
            thresholds.getInt("agent_min_context_tokens"),
            com.playfast.android.data.AgentSettingsLogic.MIN_CONTEXT_TOKENS,
        )
        assertEquals(
            thresholds.getInt("agent_max_context_tokens"),
            com.playfast.android.data.AgentSettingsLogic.MAX_CONTEXT_TOKENS,
        )
        assertEquals(
            thresholds.getInt("agent_default_context_tokens"),
            com.playfast.android.data.AgentSettingsLogic.DEFAULT_CONTEXT_TOKENS,
        )
        assertEquals(131072, PlayfastClientNative.clampContextMaxTokens(0))
        assertEquals(16384, PlayfastClientNative.clampContextMaxTokens(4096))
        assertEquals(262144, PlayfastClientNative.clampContextMaxTokens(262144))
        assertEquals(1048576, PlayfastClientNative.clampContextMaxTokens(9999999))
        val ctxPresetsArr = contract.getJSONArray("agent_context_window_presets_tokens")
        val ctxPresets = List(ctxPresetsArr.length()) { ctxPresetsArr.getInt(it) }
        assertEquals(listOf(65536, 131072, 204800, 262144), ctxPresets)
        val agentSettingsUiSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/agent/AgentSettingsContent.kt",
        ).readText(Charsets.UTF_8)
        assertTrue(agentSettingsUiSrc.contains("上下文上限"))
        for (presetLabel in listOf("64K", "128K", "200K", "256K")) {
            assertTrue("AgentSettingsContent.kt missing preset '$presetLabel'", agentSettingsUiSrc.contains(presetLabel))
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
        assertTrue(sessionSrc.contains("togglePrivacyScreen"))
        assertTrue(sessionSrc.contains("隐私屏"))
        assertFalse(sessionSrc.contains("隐私黑屏"))
        assertTrue(sessionSrc.contains("DeviceHistoryLogic.isValidUnlockSecret"))
        assertTrue(homeSrc.contains("DeviceHistoryLogic.isValidUnlockSecret"))

        val contract = JSONObject(File(repoRoot, "docs/ui-contract.json").readText(Charsets.UTF_8))
        val defaultUdpPort = contract.getJSONObject("thresholds").getInt("server_default_port")
        val defaultHttpsPort = contract.getJSONObject("thresholds").getInt("server_default_https_port")
        assertEquals(36881, defaultUdpPort)
        assertEquals(443, defaultHttpsPort)
        assertEquals(defaultHttpsPort, ServerBundleParser.parseBundle("pf.example.com").port)
        assertEquals(
            "https://pf.example.com/",
            PlayfastClientNative.buildServerWebPortalUrlStr("pf.example.com#inv=PFI-ABCD-1234"),
        )
        assertEquals(
            "http://127.0.0.1:36882/",
            PlayfastClientNative.buildServerWebPortalUrlStr("http://127.0.0.1:36882"),
        )

        val settingsSrc = File(
            repoRoot,
            "android/app/src/main/kotlin/com/playfast/android/ui/settings/SettingsScreen.kt",
        ).readText(Charsets.UTF_8)
        val authModes = contract.getJSONArray("server_auth_modes")
        for (i in 0 until authModes.length()) {
            val m = authModes.getString(i)
            assertTrue("HomeScreen.kt missing auth mode '$m'", homeSrc.contains("\"$m\""))
        }
        val androidAuthTerms = listOf(
            "登录",
            "未登录",
            "未填写中转服务器",
            "中转服务器",
            "登录账号",
            "注册账号",
            "邮箱",
            "邮箱验证码",
            "获取验证码",
            "邀请码",
            "打开网页",
            "退出登录",
            "注销账号",
            "始终使用中继",
        )
        for (term in androidAuthTerms) {
            assertTrue(
                "Android UI missing auth/network term '$term'",
                settingsSrc.contains(term) || homeSrc.contains(term),
            )
        }

        // Shared UI state helpers parity (search, input block messages, relay status, connection stage)
        assertTrue(PlayfastClientNative.deviceMatchesQueryStr("612970771", "AlpsPC", "alps"))
        assertTrue(PlayfastClientNative.deviceMatchesQueryStr("612970771", "AlpsPC", "612 970"))
        assertFalse(PlayfastClientNative.deviceMatchesQueryStr("612970771", "AlpsPC", "macbook"))

        assertEquals("", PlayfastClientNative.formatInputBlockMessageStr(false, 3, 0))
        assertTrue(PlayfastClientNative.formatInputBlockMessageStr(true, 1, 2500).contains("3s"))
        assertTrue(PlayfastClientNative.formatInputBlockMessageStr(true, 2, 0).contains("仅观看"))
        assertTrue(PlayfastClientNative.formatInputBlockMessageStr(true, 4, 0).contains("锁屏"))

        assertEquals("unconfigured", PlayfastClientNative.computeRelayStatusStr(false, false, false))
        assertEquals("connecting", PlayfastClientNative.computeRelayStatusStr(true, false, false))
        assertEquals("online", PlayfastClientNative.computeRelayStatusStr(true, true, false))
        assertEquals("unavailable", PlayfastClientNative.computeRelayStatusStr(true, false, true))

        assertEquals("idle", PlayfastClientNative.computeConnectionStageStr(false, false, false))
        assertEquals("connecting", PlayfastClientNative.computeConnectionStageStr(true, false, false))
        assertEquals("loading_frame", PlayfastClientNative.computeConnectionStageStr(true, true, false))
        assertEquals("connected", PlayfastClientNative.computeConnectionStageStr(true, true, true))

        // match_device display mode selection parity (exact match vs closest aspect-ratio fallback)
        val sampleModes = listOf(
            DisplayModeItem(1920, 1080, 60),
            DisplayModeItem(2560, 1080, 60),
            DisplayModeItem(2560, 1440, 144),
            DisplayModeItem(3840, 2160, 60),
        )
        assertEquals(DisplayModeItem(2560, 1440, 144), pickBestMatchingDisplayMode(sampleModes, 2560, 1440))
        // 2400x1080 (20:9 phone) picks 2560x1080 (21:9 ultrawide) rather than stretching 16:9
        assertEquals(DisplayModeItem(2560, 1080, 60), pickBestMatchingDisplayMode(sampleModes, 2400, 1080))
    }
}
