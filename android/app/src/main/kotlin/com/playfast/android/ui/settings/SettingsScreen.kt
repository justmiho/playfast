package com.playfast.android.ui.settings

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.Devices
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.Language
import androidx.compose.material.icons.filled.Shield
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import kotlin.math.roundToInt
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AppUpdateLogic
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.ServerAddressParser
import com.playfast.android.data.ServerPreferences
import com.playfast.android.nativebridge.HardwareCodecReport
import com.playfast.android.ui.PlatformCapabilities
import com.playfast.android.ui.agent.AgentSettingsForm
import com.playfast.android.ui.agent.AgentSettingsSaveRequest
import com.playfast.android.ui.components.PlayfastLogoMark
import com.playfast.android.ui.components.PlayfastWordmark
import com.playfast.android.ui.home.textFieldColors
import com.playfast.android.ui.theme.LocalPlayfastPalette
import com.playfast.android.ui.theme.PlayfastPalette
import com.playfast.android.ui.theme.ThemeMode

private data class SettingsTabItem(
    val id: String,
    val label: String,
    val icon: ImageVector,
)

/**
 * 独立全屏多 Tab 设置页（严格对齐桌面 app/SettingsPage.qml 与 PlatformCapabilities 开关）。
 * 宽屏/横屏（>= 680.dp）显示左侧边栏，竖屏显示顶部横向标签栏。
 */
@Composable
fun SettingsScreen(
    initialTab: String,
    prefs: ServerPreferences,
    hasBuiltinServer: Boolean,
    builtinServerAddress: String,
    codecReport: HardwareCodecReport,
    appVersion: String,
    appUpdate: AppUpdateUiState = AppUpdateUiState(),
    agentSettings: AgentSettings,
    agentSaveNotice: String,
    agentSaveNoticeOk: Boolean,
    playbookCount: Int = 0,
    sessionActive: Boolean = false,
    capabilities: PlatformCapabilities = PlatformCapabilities.AndroidController,
    onBack: () -> Unit,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (resolutionMode: String, bitrateMode: String, bitrateKbps: Int) -> Unit = { _, _, _ -> },
    onUpdateControlDefaults: (defaultTouchpad: Boolean, defaultMuted: Boolean) -> Unit,
    onSaveNetworkSettings: (
        customAddr: String,
        customKey: String,
        clearCustom: Boolean,
        forceRelay: Boolean,
    ) -> Unit,
    onSaveAgentSettings: (AgentSettingsSaveRequest) -> Unit,
    onClearAgentPlaybook: () -> Unit = {},
    onResolveSavedAgentChannelKey: (String) -> String = { "" },
    onSelectUpdateSource: (sourceId: String, customUrl: String) -> Unit = { _, _ -> },
    onCheckForUpdates: () -> Unit = {},
    onStartAppUpdate: () -> Unit = {},
    onCancelAppUpdate: () -> Unit = {},
    onInstallDownloadedUpdate: () -> Unit = {},
) {
    BackHandler(onBack = onBack)
    val palette = LocalPlayfastPalette.current

    val tabs = remember(capabilities) {
        buildList {
            add(SettingsTabItem("display", "显示", Icons.Default.Devices))
            add(SettingsTabItem("control", "控制", Icons.Default.Keyboard))
            add(SettingsTabItem("network", "网络", Icons.Default.Language))
            add(SettingsTabItem("agent", "AI 助手", Icons.Default.AutoAwesome))
            if (capabilities.supportsWindowsService) {
                add(SettingsTabItem("service", "系统服务", Icons.Default.Shield))
            }
            add(SettingsTabItem("about", "关于", Icons.Default.Info))
        }
    }
    var currentTab by remember(initialTab) {
        mutableStateOf(if (tabs.any { it.id == initialTab }) initialTab else "display")
    }

    Surface(modifier = Modifier.fillMaxSize(), color = palette.bg) {
        BoxWithConstraints(modifier = Modifier.fillMaxSize().systemBarsPadding()) {
            val wide = maxWidth >= 680.dp
            if (wide) {
                Row(modifier = Modifier.fillMaxSize()) {
                    // 左侧导航栏（对齐桌面 SettingsPage.qml）
                    Column(
                        modifier = Modifier
                            .width(210.dp)
                            .fillMaxHeight()
                            .background(palette.sidebarBg)
                            .padding(horizontal = 12.dp, vertical = 14.dp),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(12.dp),
                            modifier = Modifier.padding(start = 2.dp, bottom = 14.dp),
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(34.dp)
                                    .clip(RoundedCornerShape(8.dp))
                                    .background(palette.panel)
                                    .border(1.dp, palette.line, RoundedCornerShape(8.dp))
                                    .clickable(onClick = onBack),
                                contentAlignment = Alignment.Center,
                            ) {
                                Icon(
                                    Icons.AutoMirrored.Filled.ArrowBack,
                                    contentDescription = "返回首页",
                                    tint = palette.ink,
                                    modifier = Modifier.size(18.dp),
                                )
                            }
                            Text(
                                text = "设置",
                                fontSize = 19.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = palette.ink,
                            )
                        }
                        tabs.forEach { item ->
                            val selected = currentTab == item.id
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(10.dp))
                                    .background(if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.2f else 0.12f) else Color.Transparent)
                                    .clickable { currentTab = item.id }
                                    .padding(horizontal = 12.dp, vertical = 10.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                Icon(
                                    item.icon,
                                    contentDescription = null,
                                    tint = if (selected) palette.accent else palette.muted,
                                    modifier = Modifier.size(18.dp),
                                )
                                Text(
                                    text = item.label,
                                    fontSize = 14.sp,
                                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                                    color = if (selected) palette.accent else palette.ink,
                                )
                            }
                        }
                    }

                    Box(
                        modifier = Modifier
                            .width(1.dp)
                            .fillMaxHeight()
                            .background(palette.line),
                    )

                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .verticalScroll(rememberScrollState())
                            .padding(horizontal = 28.dp, vertical = 22.dp),
                        contentAlignment = Alignment.TopCenter,
                    ) {
                        SettingsTabBody(
                            currentTab = currentTab,
                            palette = palette,
                            prefs = prefs,
                            hasBuiltinServer = hasBuiltinServer,
                            builtinServerAddress = builtinServerAddress,
                            codecReport = codecReport,
                            appVersion = appVersion,
                            appUpdate = appUpdate,
                            agentSettings = agentSettings,
                            agentSaveNotice = agentSaveNotice,
                            agentSaveNoticeOk = agentSaveNoticeOk,
                            playbookCount = playbookCount,
                            sessionActive = sessionActive,
                            capabilities = capabilities,
                            onThemeModeChange = onThemeModeChange,
                            onUpdateStreamDefaults = onUpdateStreamDefaults,
                            onUpdateControlDefaults = onUpdateControlDefaults,
                            onSaveNetworkSettings = onSaveNetworkSettings,
                            onSaveAgentSettings = onSaveAgentSettings,
                            onClearAgentPlaybook = onClearAgentPlaybook,
                            onResolveSavedAgentChannelKey = onResolveSavedAgentChannelKey,
                            onSelectUpdateSource = onSelectUpdateSource,
                            onCheckForUpdates = onCheckForUpdates,
                            onStartAppUpdate = onStartAppUpdate,
                            onCancelAppUpdate = onCancelAppUpdate,
                            onInstallDownloadedUpdate = onInstallDownloadedUpdate,
                            modifier = Modifier.widthIn(max = 640.dp).fillMaxWidth(),
                        )
                    }
                }
            } else {
                // 竖屏：顶部标题栏 + 横向标签条
                Column(modifier = Modifier.fillMaxSize()) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(palette.sidebarBg)
                            .padding(horizontal = 12.dp, vertical = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        IconButton(onClick = onBack, modifier = Modifier.size(36.dp)) {
                            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "返回首页", tint = palette.ink)
                        }
                        Text("设置", fontSize = 19.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
                    }
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(palette.sidebarBg)
                            .horizontalScroll(rememberScrollState())
                            .padding(horizontal = 12.dp, vertical = 8.dp),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        tabs.forEach { item ->
                            val selected = currentTab == item.id
                            Row(
                                modifier = Modifier
                                    .clip(RoundedCornerShape(50))
                                    .background(if (selected) palette.accent else palette.panel)
                                    .border(1.dp, if (selected) palette.accent else palette.line, RoundedCornerShape(50))
                                    .clickable { currentTab = item.id }
                                    .padding(horizontal = 14.dp, vertical = 7.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                Icon(
                                    item.icon,
                                    contentDescription = null,
                                    tint = if (selected) palette.onAccent else palette.muted,
                                    modifier = Modifier.size(15.dp),
                                )
                                Text(
                                    item.label,
                                    fontSize = 13.sp,
                                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                                    color = if (selected) palette.onAccent else palette.ink,
                                )
                            }
                        }
                    }
                    HorizontalDivider(color = palette.line)
                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxWidth()
                            .verticalScroll(rememberScrollState())
                            .padding(horizontal = 16.dp, vertical = 18.dp),
                    ) {
                        SettingsTabBody(
                            currentTab = currentTab,
                            palette = palette,
                            prefs = prefs,
                            hasBuiltinServer = hasBuiltinServer,
                            builtinServerAddress = builtinServerAddress,
                            codecReport = codecReport,
                            appVersion = appVersion,
                            appUpdate = appUpdate,
                            agentSettings = agentSettings,
                            agentSaveNotice = agentSaveNotice,
                            agentSaveNoticeOk = agentSaveNoticeOk,
                            playbookCount = playbookCount,
                            sessionActive = sessionActive,
                            capabilities = capabilities,
                            onThemeModeChange = onThemeModeChange,
                            onUpdateStreamDefaults = onUpdateStreamDefaults,
                            onUpdateControlDefaults = onUpdateControlDefaults,
                            onSaveNetworkSettings = onSaveNetworkSettings,
                            onSaveAgentSettings = onSaveAgentSettings,
                            onClearAgentPlaybook = onClearAgentPlaybook,
                            onResolveSavedAgentChannelKey = onResolveSavedAgentChannelKey,
                            onSelectUpdateSource = onSelectUpdateSource,
                            onCheckForUpdates = onCheckForUpdates,
                            onStartAppUpdate = onStartAppUpdate,
                            onCancelAppUpdate = onCancelAppUpdate,
                            onInstallDownloadedUpdate = onInstallDownloadedUpdate,
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun SettingsTabBody(
    currentTab: String,
    palette: PlayfastPalette,
    prefs: ServerPreferences,
    hasBuiltinServer: Boolean,
    builtinServerAddress: String,
    codecReport: HardwareCodecReport,
    appVersion: String,
    appUpdate: AppUpdateUiState,
    agentSettings: AgentSettings,
    agentSaveNotice: String,
    agentSaveNoticeOk: Boolean,
    playbookCount: Int,
    sessionActive: Boolean,
    capabilities: PlatformCapabilities,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (String, String, Int) -> Unit,
    onUpdateControlDefaults: (Boolean, Boolean) -> Unit,
    onSaveNetworkSettings: (String, String, Boolean, Boolean) -> Unit,
    onSaveAgentSettings: (AgentSettingsSaveRequest) -> Unit,
    onClearAgentPlaybook: () -> Unit,
    onResolveSavedAgentChannelKey: (String) -> String,
    onSelectUpdateSource: (String, String) -> Unit,
    onCheckForUpdates: () -> Unit,
    onStartAppUpdate: () -> Unit,
    onCancelAppUpdate: () -> Unit,
    onInstallDownloadedUpdate: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(modifier = modifier, verticalArrangement = Arrangement.spacedBy(16.dp)) {
        when (currentTab) {
            "display" -> DisplaySettingsTab(palette, prefs, onThemeModeChange, onUpdateStreamDefaults)
            "control" -> ControlSettingsTab(palette, prefs, capabilities, onUpdateControlDefaults)
            "network" -> NetworkSettingsTab(palette, prefs, hasBuiltinServer, builtinServerAddress, onSaveNetworkSettings)
            "agent" -> {
                Text("AI 助手", fontSize = 22.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
                SettingsCard(palette) {
                    AgentSettingsForm(
                        settings = agentSettings,
                        saveNotice = agentSaveNotice,
                        saveNoticeOk = agentSaveNoticeOk,
                        saving = false,
                        onSave = onSaveAgentSettings,
                        saveButtonText = "保存 AI 配置",
                        playbookCount = playbookCount,
                        canClearPlaybook = sessionActive,
                        onClearPlaybook = onClearAgentPlaybook,
                        onResolveSavedChannelKey = onResolveSavedAgentChannelKey,
                    )
                }
            }
            "about" -> AboutSettingsTab(
                palette = palette,
                prefs = prefs,
                codecReport = codecReport,
                appVersion = appVersion,
                updateState = appUpdate,
                onSelectUpdateSource = onSelectUpdateSource,
                onCheckForUpdates = onCheckForUpdates,
                onStartAppUpdate = onStartAppUpdate,
                onCancelAppUpdate = onCancelAppUpdate,
                onInstallDownloadedUpdate = onInstallDownloadedUpdate,
            )
        }
        Spacer(Modifier.height(20.dp))
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun DisplaySettingsTab(
    palette: PlayfastPalette,
    prefs: ServerPreferences,
    onThemeModeChange: (String) -> Unit,
    onUpdateStreamDefaults: (String, String, Int) -> Unit,
) {
    val activeMode = ThemeMode.fromId(prefs.themeMode)
    var sliderMbps by remember(prefs.bitrateKbps) {
        mutableFloatStateOf((prefs.bitrateKbps / 1000f).coerceIn(2f, 100f))
    }
    Text("显示", fontSize = 22.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
    SettingsCard(palette) {
        Text("颜色模式", fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        Text("使用浅色或深色模式，或跟随系统设置", fontSize = 12.sp, color = palette.muted)
        Spacer(Modifier.height(4.dp))
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            ThemeMode.entries.forEach { mode ->
                ThemeMockOption(
                    mode = mode,
                    selected = activeMode == mode,
                    palette = palette,
                    onClick = { onThemeModeChange(mode.id) },
                    modifier = Modifier.weight(1f),
                )
            }
        }
    }
    SettingsCard(palette) {
        Text("默认远程分辨率", fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        Text(
            "默认按被控端物理分辨率原生传输，避免降采样变糊；弱网时可改为自适应窗口或上限档位。会话中也可热切远端系统物理分辨率。",
            fontSize = 12.sp,
            color = palette.muted,
            lineHeight = 18.sp,
        )
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            listOf(
                "native" to "原生物理分辨率",
                "adaptive" to "自适应窗口",
                "cap_2160p" to "上限 4K",
                "cap_1440p" to "上限 2K",
                "cap_1080p" to "上限 1080p",
                "cap_720p" to "上限 720p",
            ).forEach { (id, label) ->
                val selected = prefs.resolutionMode == id
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(
                            if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.22f else 0.12f)
                            else palette.inset,
                        )
                        .border(
                            width = if (selected) 1.5.dp else 1.dp,
                            color = if (selected) palette.accent else palette.line,
                            shape = RoundedCornerShape(8.dp),
                        )
                        .clickable { onUpdateStreamDefaults(id, prefs.bitrateMode, prefs.bitrateKbps) }
                        .padding(horizontal = 12.dp, vertical = 8.dp),
                ) {
                    Text(
                        text = label,
                        fontSize = 13.sp,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        color = if (selected) palette.accent else palette.ink,
                    )
                }
            }
        }
    }
    SettingsCard(palette) {
        Text("默认视频码率", fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        Text(
            "自适应模式（ABR）根据网络状态动态调节且不超过设定上限；固定码率模式按设定值编码（中继路径仍受服务端上限保护）。",
            fontSize = 12.sp,
            color = palette.muted,
            lineHeight = 18.sp,
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf("auto" to "自适应 (ABR)", "fixed" to "固定码率").forEach { (id, label) ->
                val selected = prefs.bitrateMode == id
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(
                            if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.22f else 0.12f)
                            else palette.inset,
                        )
                        .border(
                            width = if (selected) 1.5.dp else 1.dp,
                            color = if (selected) palette.accent else palette.line,
                            shape = RoundedCornerShape(8.dp),
                        )
                        .clickable { onUpdateStreamDefaults(prefs.resolutionMode, id, prefs.bitrateKbps) }
                        .padding(horizontal = 12.dp, vertical = 8.dp),
                ) {
                    Text(
                        text = label,
                        fontSize = 13.sp,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        color = if (selected) palette.accent else palette.ink,
                    )
                }
            }
        }
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            listOf(
                4000 to "流畅 · 4M",
                8000 to "标清 · 8M",
                15000 to "高清 · 15M",
                20000 to "超清 · 20M",
                35000 to "原画 · 35M",
                50000 to "极清 · 50M",
            ).forEach { (kbps, label) ->
                val selected = (prefs.bitrateKbps / 1000) == (kbps / 1000)
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(
                            if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.22f else 0.12f)
                            else palette.inset,
                        )
                        .border(
                            width = if (selected) 1.5.dp else 1.dp,
                            color = if (selected) palette.accent else palette.line,
                            shape = RoundedCornerShape(8.dp),
                        )
                        .clickable {
                            sliderMbps = kbps / 1000f
                            onUpdateStreamDefaults(prefs.resolutionMode, prefs.bitrateMode, kbps)
                        }
                        .padding(horizontal = 11.dp, vertical = 7.dp),
                ) {
                    Text(
                        text = label,
                        fontSize = 12.sp,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        color = if (selected) palette.accent else palette.ink,
                    )
                }
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Slider(
                value = sliderMbps,
                onValueChange = { sliderMbps = it },
                onValueChangeFinished = {
                    onUpdateStreamDefaults(
                        prefs.resolutionMode,
                        prefs.bitrateMode,
                        sliderMbps.roundToInt() * 1000,
                    )
                },
                valueRange = 2f..100f,
                steps = 97,
                colors = SliderDefaults.colors(
                    thumbColor = palette.accent,
                    activeTrackColor = palette.accent,
                    inactiveTrackColor = palette.line,
                ),
                modifier = Modifier.weight(1f),
            )
            Text(
                text = "${sliderMbps.roundToInt()} Mbps",
                fontSize = 13.sp,
                fontWeight = FontWeight.SemiBold,
                color = palette.ink,
            )
        }
    }
}

@Composable
private fun ThemeMockOption(
    mode: ThemeMode,
    selected: Boolean,
    palette: PlayfastPalette,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(
        modifier = modifier
            .clip(RoundedCornerShape(12.dp))
            .background(palette.inset)
            .border(
                width = if (selected) 2.dp else 1.dp,
                color = if (selected) palette.accent else palette.line,
                shape = RoundedCornerShape(12.dp),
            )
            .clickable(onClick = onClick)
            .padding(10.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        // 迷你窗口预览（对齐桌面 ThemeMockWindow）
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(48.dp)
                .clip(RoundedCornerShape(8.dp))
                .background(if (mode == ThemeMode.LIGHT) Color(0xFFF2F3F6) else Color(0xFF202126)),
        ) {
            if (mode == ThemeMode.SYSTEM) {
                Row(Modifier.fillMaxSize()) {
                    Box(Modifier.weight(1f).fillMaxHeight().background(Color(0xFFF2F3F6)))
                    Box(Modifier.weight(1f).fillMaxHeight().background(Color(0xFF0E0F12)))
                }
            }
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .padding(6.dp)
                    .clip(RoundedCornerShape(5.dp))
                    .background(if (mode == ThemeMode.LIGHT) Color.White else if (mode == ThemeMode.DARK) Color(0xFF0E0F12) else Color.Transparent)
                    .border(
                        1.dp,
                        if (mode == ThemeMode.LIGHT) Color(0xFFE3E5EA) else Color(0xFF2A2B32),
                        RoundedCornerShape(5.dp),
                    ),
            ) {
                Box(
                    modifier = Modifier
                        .align(Alignment.BottomEnd)
                        .padding(5.dp)
                        .size(width = 16.dp, height = 5.dp)
                        .clip(RoundedCornerShape(3.dp))
                        .background(palette.accent),
                )
            }
        }
        Text(
            text = mode.label,
            fontSize = 12.sp,
            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
            color = if (selected) palette.accent else palette.ink,
        )
    }
}

@Composable
private fun ControlSettingsTab(
    palette: PlayfastPalette,
    prefs: ServerPreferences,
    capabilities: PlatformCapabilities,
    onUpdateControlDefaults: (Boolean, Boolean) -> Unit,
) {
    Text("控制", fontSize = 22.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
    SettingsCard(palette) {
        Text("主控端（控制远端电脑时）", fontSize = 14.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        SettingsToggleRow(
            title = "默认触控板相对模式",
            subtitle = "开启后手指不遮挡目标图标；可在会话底部工具栏随时切换直触模式。",
            checked = prefs.defaultTouchpadMode,
            palette = palette,
            onCheckedChange = { onUpdateControlDefaults(it, prefs.defaultMuted) },
        )
        HorizontalDivider(color = palette.line)
        SettingsToggleRow(
            title = "默认静音远端声音",
            subtitle = "进入远程桌面时默认静音，可在会话内一键恢复。",
            checked = prefs.defaultMuted,
            palette = palette,
            onCheckedChange = { onUpdateControlDefaults(prefs.defaultTouchpadMode, it) },
        )
    }

    if (capabilities.isTouchDevice) {
        SettingsCard(palette) {
            Text("触控手势与快捷操作说明", fontSize = 14.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
            val rows = listOf(
                "单指滑动" to "相对移动远端光标（触控板模式）",
                "单指轻点" to "鼠标左键单击",
                "双指轻点" to "鼠标右键单击",
                "长按震动后拖拽" to "左键拖选文字 / 拖动窗口",
                "双指上下滑动" to "平滑滚动鼠标滚轮",
                "双指捏合" to "本地无级缩放与平移画面",
                "外接蓝牙键鼠" to "自动透传原始 USB HID 扫描码与相对指针",
            )
            rows.forEachIndexed { idx, (gesture, desc) ->
                if (idx > 0) HorizontalDivider(color = palette.line)
                Row(
                    modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(gesture, fontSize = 13.sp, fontWeight = FontWeight.Medium, color = palette.ink)
                    Text(desc, fontSize = 12.sp, color = palette.muted)
                }
            }
        }
    }
}

@Composable
private fun NetworkSettingsTab(
    palette: PlayfastPalette,
    prefs: ServerPreferences,
    hasBuiltinServer: Boolean,
    builtinServerAddress: String,
    onSaveNetworkSettings: (String, String, Boolean, Boolean) -> Unit,
) {
    var addr by remember(prefs.customServerAddress) { mutableStateOf(prefs.customServerAddress) }
    var key by remember { mutableStateOf("") }
    var keyVisible by remember { mutableStateOf(false) }
    var forceRelay by remember(prefs.forceRelay) { mutableStateOf(prefs.forceRelay) }
    var feedback by remember { mutableStateOf("") }
    var feedbackTone by remember { mutableStateOf(palette.muted) }

    Text("网络", fontSize = 22.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
    SettingsCard(palette) {
        Text("信令与中转服务器", fontSize = 14.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        if (hasBuiltinServer) {
            Text(
                text = "当前客户端已内置默认信令中继（$builtinServerAddress，密钥已隐藏保护）。如需覆盖，请填写下方自定义服务器。",
                fontSize = 12.sp,
                color = palette.success,
            )
        } else {
            Text(
                text = "未内置默认中继服务器。填写自定义信令/中继服务器后即可通过 9 位控制码远程连接。",
                fontSize = 12.sp,
                color = palette.muted,
            )
        }

        OutlinedTextField(
            value = addr,
            onValueChange = { addr = it },
            label = { Text("服务器地址（支持 pfk_密钥@host:port）") },
            placeholder = { Text("relay.example.com:36881") },
            singleLine = true,
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )
        OutlinedTextField(
            value = key,
            onValueChange = { key = it },
            label = { Text("服务器 KEY") },
            placeholder = { Text(if (prefs.hasCustomServer) "已保存密钥，留空可保留" else "输入服务器密钥（如 pfk_...）") },
            singleLine = true,
            visualTransformation = if (keyVisible) VisualTransformation.None else PasswordVisualTransformation(),
            trailingIcon = {
                IconButton(onClick = { keyVisible = !keyVisible }) {
                    Icon(
                        if (keyVisible) Icons.Default.VisibilityOff else Icons.Default.Visibility,
                        contentDescription = if (keyVisible) "隐藏服务器 KEY" else "显示服务器 KEY",
                        tint = palette.muted,
                    )
                }
            },
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )

        if (feedback.isNotEmpty()) {
            Text(feedback, fontSize = 12.sp, color = feedbackTone)
        }

        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            if (prefs.hasCustomServer || addr.isNotEmpty()) {
                OutlinedButton(
                    onClick = {
                        addr = ""
                        key = ""
                        onSaveNetworkSettings("", "", true, forceRelay)
                        feedback = if (hasBuiltinServer) "已清除自定义配置，将使用内置中转服务" else "已清除中转服务配置"
                        feedbackTone = palette.muted
                    },
                    modifier = Modifier.weight(1f),
                ) {
                    Text("清空", color = palette.ink)
                }
            }
            Button(
                onClick = {
                    val trimmedAddr = addr.trim()
                    val trimmedKey = key.trim()
                    val (embeddedKey, _) = ServerAddressParser.splitKeyAndAddress(trimmedAddr)
                    if (trimmedAddr.isEmpty() && trimmedKey.isNotEmpty()) {
                        feedback = "请输入服务器地址"
                        feedbackTone = palette.warning
                        return@Button
                    }
                    if (trimmedAddr.isNotEmpty() && trimmedKey.isEmpty() && embeddedKey.isEmpty() && !prefs.hasCustomServer) {
                        feedback = "请输入服务器 KEY"
                        feedbackTone = palette.warning
                        return@Button
                    }
                    onSaveNetworkSettings(trimmedAddr, trimmedKey, trimmedAddr.isEmpty(), forceRelay)
                    key = ""
                    feedback = if (trimmedAddr.isEmpty()) "已清除中转服务配置" else "已保存"
                    feedbackTone = palette.success
                },
                colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                modifier = Modifier.weight(1f),
            ) {
                Text("保存", fontWeight = FontWeight.SemiBold)
            }
        }

        HorizontalDivider(color = palette.line)
        SettingsToggleRow(
            title = "默认强制经 4B UDP 中继连接",
            subtitle = "跳过 P2P 打洞，适用于严格对称 NAT 或调试中继链路；会话内也可随时一键切换。",
            checked = forceRelay,
            palette = palette,
            onCheckedChange = {
                forceRelay = it
                onSaveNetworkSettings(prefs.customServerAddress, "", false, it)
            },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun AboutSettingsTab(
    palette: PlayfastPalette,
    prefs: ServerPreferences,
    codecReport: HardwareCodecReport,
    appVersion: String,
    updateState: AppUpdateUiState,
    onSelectUpdateSource: (String, String) -> Unit,
    onCheckForUpdates: () -> Unit,
    onStartAppUpdate: () -> Unit,
    onCancelAppUpdate: () -> Unit,
    onInstallDownloadedUpdate: () -> Unit,
) {
    var customUrlText by remember(prefs.customUpdateUrl) { mutableStateOf(prefs.customUpdateUrl) }
    val statusColor = when {
        updateState.error -> palette.warning
        updateState.updateAvailable || updateState.readyToInstall -> palette.accent
        updateState.statusText.contains("最新") -> palette.success
        else -> palette.muted
    }

    Text("关于", fontSize = 22.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
    SettingsCard(palette) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            PlayfastLogoMark(size = 48.dp)
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                PlayfastWordmark(color = palette.ink, height = 14.dp)
                Text(
                    "追求低延迟与高画质的跨厂商硬件编解码远程桌面客户端",
                    fontSize = 12.sp,
                    color = palette.muted,
                )
            }
        }
        HorizontalDivider(color = palette.line)
        SpecRow("核心版本", "v$appVersion", palette)
        SpecRow("界面框架", "Jetpack Compose · Android NDK C++20", palette)
        SpecRow("视频管线", "AMediaCodec 纯硬解零拷贝直出 SurfaceView", palette)
        SpecRow("安全传输", "QUIC TLS 1.3 · SPAKE2 · AES-256-GCM", palette)
    }

    SettingsCard(palette) {
        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("版本更新", fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
            Text(
                text = updateState.statusText.ifEmpty { "当前版本 v$appVersion" },
                fontSize = 13.sp,
                color = statusColor,
                lineHeight = 18.sp,
            )
        }

        if (updateState.downloading) {
            LinearProgressIndicator(
                progress = { updateState.progress.coerceIn(0f, 1f) },
                modifier = Modifier
                    .fillMaxWidth()
                    .height(6.dp)
                    .clip(RoundedCornerShape(3.dp)),
                color = palette.accent,
                trackColor = palette.well,
            )
        }

        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            if (updateState.readyToInstall && !updateState.downloading) {
                Button(
                    onClick = onInstallDownloadedUpdate,
                    enabled = !updateState.checking,
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                ) {
                    Text(
                        if (updateState.latestVersion.isNotEmpty()) "安装 v${updateState.latestVersion}" else "立即安装",
                        fontWeight = FontWeight.SemiBold,
                    )
                }
            } else if (updateState.updateAvailable && !updateState.downloading) {
                Button(
                    onClick = onStartAppUpdate,
                    enabled = !updateState.checking,
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                ) {
                    Text(
                        if (updateState.latestVersion.isNotEmpty()) "立即更新 v${updateState.latestVersion}" else "立即更新",
                        fontWeight = FontWeight.SemiBold,
                    )
                }
            }

            if (updateState.downloading) {
                OutlinedButton(onClick = onCancelAppUpdate) {
                    Text("取消", color = palette.ink)
                }
            } else {
                OutlinedButton(
                    onClick = onCheckForUpdates,
                    enabled = !updateState.checking,
                ) {
                    Text(
                        when {
                            updateState.checking -> "检查中…"
                            updateState.updateAvailable -> "重新检查"
                            else -> "检查更新"
                        },
                        color = if (updateState.checking) palette.muted else palette.ink,
                    )
                }
            }
        }

        HorizontalDivider(color = palette.line)
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Text(
                text = "下载源：",
                fontSize = 12.sp,
                color = palette.muted,
                modifier = Modifier.padding(top = 6.dp, end = 2.dp),
            )
            AppUpdateLogic.SOURCE_PRESETS.forEach { preset ->
                val selected = prefs.updateSourceId == preset.id
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(13.dp))
                        .background(
                            if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.22f else 0.12f) else palette.inset,
                        )
                        .border(1.dp, if (selected) palette.accent else palette.line, RoundedCornerShape(13.dp))
                        .clickable(enabled = !updateState.checking && !updateState.downloading) {
                            onSelectUpdateSource(preset.id, customUrlText)
                        }
                        .padding(horizontal = 10.dp, vertical = 5.dp),
                ) {
                    Text(
                        text = preset.label,
                        fontSize = 12.sp,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        color = if (selected) palette.accent else palette.ink,
                    )
                }
            }
        }

        if (prefs.updateSourceId == "custom") {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                OutlinedTextField(
                    value = customUrlText,
                    onValueChange = { customUrlText = it },
                    singleLine = true,
                    enabled = !updateState.checking && !updateState.downloading,
                    placeholder = { Text("https://mirror.example.com/playfast/releases/latest/", fontSize = 12.sp, color = palette.muted) },
                    colors = textFieldColors(),
                    modifier = Modifier.weight(1f),
                )
                OutlinedButton(
                    enabled = !updateState.checking && !updateState.downloading,
                    onClick = { onSelectUpdateSource("custom", customUrlText) },
                ) {
                    Text("应用源", fontSize = 12.sp, color = palette.ink)
                }
            }
        }
    }

    SettingsCard(palette) {
        Text("本机已验证硬件解码器", fontSize = 14.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        Text(
            "严格过滤软解组件（c2.android.* / OMX.google.* 等），仅上报真实硬件解码能力。",
            fontSize = 12.sp,
            color = palette.muted,
        )
        SpecRow("AV1", codecReport.av1Decoder.ifEmpty { "不支持" }, palette, mono = true)
        SpecRow("HEVC (H.265)", codecReport.hevcDecoder.ifEmpty { "不支持" }, palette, mono = true)
        SpecRow("H.264 (AVC)", codecReport.h264Decoder.ifEmpty { "不支持" }, palette, mono = true)
    }

    SettingsCard(palette) {
        Text("开源许可说明", fontSize = 14.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        Text(
            "Android 端仅静态链接宽松许可原生库，不包含 Qt、SDL3 或 FFmpeg（libavcodec）：",
            fontSize = 12.sp,
            color = palette.muted,
        )
        Text(
            "• OpenSSL 3.6（Apache-2.0）\n• ngtcp2（MIT）\n• Opus（BSD-3-Clause）\n• AndroidX / Jetpack Compose（Apache-2.0）",
            fontSize = 12.sp,
            color = palette.ink,
            lineHeight = 19.sp,
        )
    }
}

@Composable
private fun SettingsCard(
    palette: PlayfastPalette,
    content: @Composable ColumnScope.() -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(palette.panel)
            .border(1.dp, palette.line, RoundedCornerShape(14.dp))
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
        content = content,
    )
}

@Composable
private fun SettingsToggleRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    palette: PlayfastPalette,
    onCheckedChange: (Boolean) -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, fontSize = 14.sp, fontWeight = FontWeight.Medium, color = palette.ink)
            Text(subtitle, fontSize = 12.sp, color = palette.muted, lineHeight = 16.sp)
        }
        Switch(checked = checked, onCheckedChange = onCheckedChange)
    }
}

@Composable
private fun SpecRow(label: String, value: String, palette: PlayfastPalette, mono: Boolean = false) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, fontSize = 13.sp, color = palette.muted)
        Text(
            text = value,
            fontSize = if (mono) 11.sp else 13.sp,
            fontFamily = if (mono) FontFamily.Monospace else FontFamily.Default,
            color = palette.ink,
        )
    }
}
