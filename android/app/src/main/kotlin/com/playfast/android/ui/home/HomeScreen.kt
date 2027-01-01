package com.playfast.android.ui.home

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Key
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AppUpdateUiState
import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.data.SavedDevice
import com.playfast.android.data.ServerPreferences
import com.playfast.android.nativebridge.HardwareCodecReport
import com.playfast.android.ui.components.PlatformGlyphIcon
import com.playfast.android.ui.components.PlayfastLogoMark
import com.playfast.android.ui.components.PlayfastWordmark
import com.playfast.android.ui.theme.LocalPlayfastPalette
import com.playfast.android.ui.theme.PlayfastPalette
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

data class HomeUiState(
    val serverPrefs: ServerPreferences,
    val hasBuiltinServer: Boolean,
    val builtinServerAddress: String,
    val codecReport: HardwareCodecReport,
    val devices: List<SavedDevice>,
    val connecting: Boolean = false,
    val errorMessage: String = "",
    val authRetryDevice: SavedDevice? = null,
    val agentSettings: AgentSettings = AgentSettings(),
    val agentSaveNotice: String = "",
    val agentSaveNoticeOk: Boolean = true,
    val settingsOpen: Boolean = false,
    val settingsTab: String = "display",
    val appVersion: String = "0.1.0",
    val appUpdate: AppUpdateUiState = AppUpdateUiState(),
)

@OptIn(ExperimentalFoundationApi::class, ExperimentalLayoutApi::class)
@Composable
fun HomeScreen(
    state: HomeUiState,
    onConnect: (target: String, accessCode: String, serverMode: Boolean, certFingerprint: String) -> Unit,
    onQuickConnectDevice: (SavedDevice) -> Unit,
    onUpdateDeviceCode: (SavedDevice, String) -> Unit,
    onDismissAuthRetry: () -> Unit,
    onRemoveDevice: (SavedDevice) -> Unit,
    onSaveDeviceUnlock: (deviceId: String, plainSecret: String, unlockKind: String, autoUnlock: Boolean) -> Unit = { _, _, _, _ -> },
    onClearDeviceUnlock: (deviceId: String) -> Unit = {},
    onOpenSettings: (tab: String) -> Unit,
    onClearError: () -> Unit,
) {
    val palette = LocalPlayfastPalette.current
    val serverAvailable = state.serverPrefs.hasCustomServer || state.hasBuiltinServer
    var directIpMode by remember(serverAvailable, state.serverPrefs.serverMode) {
        mutableStateOf(if (serverAvailable) !state.serverPrefs.serverMode else true)
    }
    var targetInput by remember { mutableStateOf("") }
    var codeInput by remember { mutableStateOf("") }
    var showCode by remember { mutableStateOf(false) }
    var editingDevice by remember { mutableStateOf<SavedDevice?>(null) }
    var unlockEditDevice by remember { mutableStateOf<SavedDevice?>(null) }
    var pendingDeleteDevice by remember { mutableStateOf<SavedDevice?>(null) }

    val targetReady = if (!directIpMode) {
        DeviceHistoryLogic.normalizeDeviceId(targetInput).length >= 9 && serverAvailable
    } else {
        targetInput.trim().isNotEmpty()
    }
    val canSubmit = !state.connecting && targetReady && DeviceHistoryLogic.isValidAccessCode(codeInput)

    val triggerConnect = {
        if (canSubmit) {
            val cleanTarget = if (!directIpMode) {
                DeviceHistoryLogic.normalizeDeviceId(targetInput)
            } else {
                targetInput.trim()
            }
            onConnect(cleanTarget, codeInput.uppercase(Locale.ROOT), !directIpMode, "")
        }
    }

    Surface(modifier = Modifier.fillMaxSize(), color = palette.bg) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .systemBarsPadding(),
        ) {
            // 顶部栏：严格对齐桌面 CustomTitleBar.qml（仅保留左侧品牌标识 + 右侧单个设置按钮）
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(44.dp)
                    .padding(horizontal = 16.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween,
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    PlayfastLogoMark(size = 20.dp)
                    PlayfastWordmark(color = palette.ink, height = 12.dp)
                }
                IconButton(
                    onClick = { onOpenSettings("display") },
                    modifier = Modifier
                        .size(34.dp)
                        .clip(RoundedCornerShape(6.dp)),
                ) {
                    Icon(
                        imageVector = Icons.Default.Settings,
                        contentDescription = "设置",
                        tint = palette.ink,
                        modifier = Modifier.size(18.dp),
                    )
                }
            }

            // 居中主内容区（对齐桌面 HomePage.qml）
            val scrollState = rememberScrollState()
            LaunchedEffect(state.errorMessage) {
                if (state.errorMessage.isNotEmpty() && scrollState.value > 0) {
                    scrollState.animateScrollTo(0)
                }
            }
            BoxWithConstraints(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
                    .verticalScroll(scrollState),
                contentAlignment = Alignment.TopCenter,
            ) {
                val wide = maxWidth >= 640.dp
                Column(
                    modifier = Modifier
                        .widthIn(max = 760.dp)
                        .fillMaxWidth()
                        .padding(horizontal = if (wide) 28.dp else 18.dp, vertical = 18.dp),
                ) {
                    // 远控伙伴设备卡片（对齐 HomePage.qml:670-909）
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(16.dp))
                            .background(palette.panel)
                            .border(1.dp, palette.line, RoundedCornerShape(16.dp))
                            .padding(22.dp),
                    ) {
                        Text("远程控制", fontSize = 12.sp, color = palette.muted)
                        Spacer(Modifier.height(2.dp))
                        Text(
                            text = "远控伙伴设备",
                            fontSize = 20.sp,
                            fontWeight = FontWeight.SemiBold,
                            color = palette.ink,
                        )

                        Spacer(Modifier.height(15.dp))
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            Text(
                                text = if (directIpMode) "伙伴的 IP 地址" else "伙伴的控制码",
                                fontSize = 12.sp,
                                color = palette.muted,
                            )
                            val dotTint = if (!serverAvailable) palette.caution else palette.accent
                            Row(
                                modifier = Modifier
                                    .height(24.dp)
                                    .clip(RoundedCornerShape(12.dp))
                                    .background(
                                        if (directIpMode) dotTint.copy(alpha = if (palette.isDark) 0.16f else 0.14f)
                                        else palette.well,
                                    )
                                    .border(
                                        1.dp,
                                        if (directIpMode) dotTint else palette.line,
                                        RoundedCornerShape(12.dp),
                                    )
                                    .clickable(enabled = !state.connecting && serverAvailable) {
                                        directIpMode = !directIpMode
                                        targetInput = ""
                                        onClearError()
                                    }
                                    .padding(horizontal = 9.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(5.dp),
                            ) {
                                if (directIpMode) {
                                    Box(
                                        modifier = Modifier
                                            .size(6.dp)
                                            .clip(CircleShape)
                                            .background(dotTint),
                                    )
                                }
                                Text(
                                    text = "IP 直连",
                                    fontSize = 12.sp,
                                    fontWeight = if (directIpMode) FontWeight.SemiBold else FontWeight.Normal,
                                    color = if (directIpMode) palette.ink else palette.muted,
                                )
                            }
                        }

                        Spacer(Modifier.height(6.dp))
                        DesktopInputField(
                            value = targetInput,
                            onValueChange = { raw ->
                                onClearError()
                                targetInput = if (!directIpMode) {
                                    raw.filter(Char::isDigit).take(12)
                                } else {
                                    raw.trim()
                                }
                            },
                            placeholder = if (directIpMode) "192.168.1.10（可选 :端口）" else "输入 9 位控制码",
                            palette = palette,
                            keyboardOptions = KeyboardOptions(
                                keyboardType = if (!directIpMode) KeyboardType.Number else KeyboardType.Uri,
                                imeAction = ImeAction.Next,
                            ),
                        )

                        Spacer(Modifier.height(14.dp))
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            Text("伙伴的配对码", fontSize = 12.sp, color = palette.muted)
                            IconButton(
                                onClick = { showCode = !showCode },
                                modifier = Modifier.size(26.dp),
                            ) {
                                Icon(
                                    imageVector = if (showCode) Icons.Default.Visibility else Icons.Default.VisibilityOff,
                                    contentDescription = if (showCode) "隐藏伙伴配对码" else "显示伙伴配对码",
                                    tint = palette.muted,
                                    modifier = Modifier.size(16.dp),
                                )
                            }
                        }

                        Spacer(Modifier.height(6.dp))
                        DesktopInputField(
                            value = codeInput,
                            onValueChange = { raw ->
                                onClearError()
                                codeInput = raw
                                    .filter { it in '0'..'9' || it in 'a'..'z' || it in 'A'..'Z' }
                                    .uppercase(Locale.ROOT)
                                    .take(8)
                            },
                            placeholder = "输入伙伴设备的八位配对码",
                            palette = palette,
                            visualTransformation = if (showCode) VisualTransformation.None else PasswordVisualTransformation(),
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Ascii,
                                imeAction = ImeAction.Done,
                            ),
                            keyboardActions = KeyboardActions(onDone = { triggerConnect() }),
                        )

                        if (state.errorMessage.isNotEmpty()) {
                            Spacer(Modifier.height(8.dp))
                            Text(
                                text = state.errorMessage,
                                color = palette.warning,
                                fontSize = 12.sp,
                                lineHeight = 16.sp,
                            )
                        }

                        Spacer(Modifier.height(18.dp))
                        Box(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(42.dp)
                                .clip(RoundedCornerShape(10.dp))
                                .background(if (canSubmit) palette.accent else palette.well)
                                .border(
                                    1.dp,
                                    if (canSubmit) palette.accent else palette.line,
                                    RoundedCornerShape(10.dp),
                                )
                                .clickable(enabled = canSubmit, onClick = triggerConnect),
                            contentAlignment = Alignment.Center,
                        ) {
                            if (state.connecting) {
                                Row(
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                ) {
                                    CircularProgressIndicator(
                                        strokeWidth = 2.dp,
                                        color = palette.muted,
                                        modifier = Modifier.size(16.dp),
                                    )
                                    Text(
                                        text = "正在连接…",
                                        fontSize = 15.sp,
                                        fontWeight = FontWeight.SemiBold,
                                        color = palette.muted,
                                    )
                                }
                            } else {
                                Text(
                                    text = "连接",
                                    fontSize = 15.sp,
                                    fontWeight = FontWeight.SemiBold,
                                    color = if (canSubmit) palette.onAccent else palette.muted,
                                )
                            }
                        }
                    }

                    // 我的设备区（严格对齐 HomePage.qml:912-1020）
                    Spacer(Modifier.height(28.dp))
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Text(
                            text = "我的设备",
                            fontSize = 18.sp,
                            fontWeight = FontWeight.SemiBold,
                            color = palette.ink,
                        )
                        Box(
                            modifier = Modifier
                                .height(22.dp)
                                .widthIn(min = 22.dp)
                                .clip(RoundedCornerShape(11.dp))
                                .background(palette.panel)
                                .border(1.dp, palette.line, RoundedCornerShape(11.dp))
                                .padding(horizontal = 6.dp),
                            contentAlignment = Alignment.Center,
                        ) {
                            Text(
                                text = state.devices.size.toString(),
                                fontSize = 12.sp,
                                color = palette.muted,
                            )
                        }
                        Spacer(Modifier.weight(1f))
                        if (wide) {
                            Text(
                                text = "成功连接的设备会保存在这里，点击可再次连接，长按可删除",
                                fontSize = 12.sp,
                                color = palette.muted,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }

                    if (state.devices.isEmpty()) {
                        Spacer(Modifier.height(15.dp))
                        Text(
                            text = "暂无成功连接的设备",
                            fontSize = 13.sp,
                            color = palette.muted,
                        )
                    } else {
                        Spacer(Modifier.height(13.dp))
                        FlowRow(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(10.dp),
                            verticalArrangement = Arrangement.spacedBy(10.dp),
                        ) {
                            state.devices.forEach { device ->
                                DeviceHistoryTile(
                                    device = device,
                                    palette = palette,
                                    enabled = !state.connecting,
                                    modifier = if (wide) Modifier.width(252.dp) else Modifier.fillMaxWidth(),
                                    onConnect = {
                                        if (device.hasSavedCode) onQuickConnectDevice(device)
                                        else editingDevice = device
                                    },
                                    onEditCode = { editingDevice = device },
                                    onEditUnlock = { unlockEditDevice = device },
                                    onRequestDelete = { pendingDeleteDevice = device },
                                )
                            }
                        }
                    }

                    Spacer(Modifier.height(24.dp))
                }
            }
        }
    }

    unlockEditDevice?.let { dev ->
        var secretInput by remember(dev.deviceId) { mutableStateOf("") }
        var showSecret by remember(dev.deviceId) { mutableStateOf(false) }
        var kind by remember(dev.deviceId) { mutableStateOf(dev.unlockKind.ifBlank { "password" }) }
        var autoUnlock by remember(dev.deviceId) { mutableStateOf(dev.autoUnlock) }
        var errMsg by remember(dev.deviceId) { mutableStateOf("") }
        AlertDialog(
            onDismissRequest = { unlockEditDevice = null },
            containerColor = palette.panel,
            title = {
                Text(
                    "远程解锁设置 · ${dev.hostName.ifBlank { dev.formattedId }}",
                    color = palette.ink,
                    fontWeight = FontWeight.SemiBold,
                    fontSize = 17.sp,
                )
            },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    Text(
                        "密码仅通过 Android Keystore 硬件加密保存在本机并绑定该设备证书指纹，绝不上传或留在被控端。被控端需运行 SYSTEM 系统服务。",
                        fontSize = 12.sp,
                        color = palette.muted,
                        lineHeight = 18.sp,
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        listOf("password" to "系统密码（回车）", "pin" to "Windows PIN").forEach { (id, label) ->
                            val selected = kind == id
                            Box(
                                modifier = Modifier
                                    .weight(1f)
                                    .clip(RoundedCornerShape(8.dp))
                                    .background(if (selected) palette.accent.copy(alpha = 0.18f) else palette.inset)
                                    .border(
                                        width = if (selected) 1.5.dp else 1.dp,
                                        color = if (selected) palette.accent else palette.line,
                                        shape = RoundedCornerShape(8.dp),
                                    )
                                    .clickable { kind = id }
                                    .padding(vertical = 8.dp),
                                contentAlignment = Alignment.Center,
                            ) {
                                Text(
                                    label,
                                    fontSize = 12.sp,
                                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                                    color = if (selected) palette.accent else palette.ink,
                                )
                            }
                        }
                    }
                    OutlinedTextField(
                        value = secretInput,
                        onValueChange = { secretInput = it.take(256); errMsg = "" },
                        singleLine = true,
                        label = {
                            Text(
                                if (dev.hasUnlockSecret) "留空保持原密码，或输入新密码/PIN"
                                else if (kind == "pin") "输入远端 Windows PIN 码"
                                else "输入远端 Windows 登录密码",
                            )
                        },
                        visualTransformation = if (showSecret) VisualTransformation.None else PasswordVisualTransformation(),
                        trailingIcon = {
                            IconButton(onClick = { showSecret = !showSecret }) {
                                Icon(
                                    if (showSecret) Icons.Default.Visibility else Icons.Default.VisibilityOff,
                                    contentDescription = "切换可见性",
                                    tint = palette.muted,
                                )
                            }
                        },
                        colors = textFieldColors(),
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text("连上锁屏时自动解锁", fontSize = 13.sp, fontWeight = FontWeight.Medium, color = palette.ink)
                            Text("单次锁屏最多自动尝试 1 次防锁死", fontSize = 11.sp, color = palette.muted)
                        }
                        Switch(checked = autoUnlock, onCheckedChange = { autoUnlock = it })
                    }
                    if (errMsg.isNotEmpty()) {
                        Text(errMsg, fontSize = 12.sp, color = palette.dangerInk)
                    }
                }
            },
            confirmButton = {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (dev.hasUnlockSecret) {
                        TextButton(onClick = {
                            onClearDeviceUnlock(dev.deviceId)
                            unlockEditDevice = null
                        }) {
                            Text("清除", color = palette.dangerInk)
                        }
                    }
                    Button(
                        onClick = {
                            if (secretInput.isEmpty() && !dev.hasUnlockSecret) {
                                errMsg = "请输入解锁密码或 PIN 码"
                                return@Button
                            }
                            if (secretInput.isNotEmpty()) {
                                val utf8Bytes = secretInput.toByteArray(Charsets.UTF_8).size
                                if (utf8Bytes > 128) {
                                    errMsg = "解锁密码/PIN UTF-8 长度不能超过 128 字节（当前 $utf8Bytes 字节）"
                                    return@Button
                                }
                                if (!DeviceHistoryLogic.isValidUnlockSecret(secretInput)) {
                                    errMsg = "解锁密码/PIN 格式无效（不可包含换行或控制字符，且不超过 128 字节）"
                                    return@Button
                                }
                            }
                            onSaveDeviceUnlock(dev.deviceId, secretInput, kind, autoUnlock)
                            unlockEditDevice = null
                        },
                        colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                    ) {
                        Text("保存")
                    }
                }
            },
            dismissButton = {
                TextButton(onClick = { unlockEditDevice = null }) {
                    Text("取消", color = palette.muted)
                }
            },
        )
    }

    // 删除设备二次确认弹窗（严格对齐桌面 HomePage.qml deleteConfirmDialog）
    pendingDeleteDevice?.let { device ->
        AlertDialog(
            onDismissRequest = { pendingDeleteDevice = null },
            containerColor = palette.panel,
            title = { Text("删除设备", color = palette.ink) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    Text(
                        text = "确定要从“我的设备”中删除以下设备吗？删除后将不再保留该设备的连接记录和已保存的配对码。",
                        fontSize = 13.sp,
                        color = palette.muted,
                    )
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .background(palette.inset)
                            .border(1.dp, palette.line, RoundedCornerShape(10.dp))
                            .padding(12.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        PlatformGlyphIcon(platform = device.platform, tint = palette.ink, modifier = Modifier.size(22.dp))
                        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                            Text(
                                text = device.hostName.ifBlank { "远程设备" },
                                fontSize = 14.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = palette.ink,
                            )
                            Text(
                                text = device.formattedId,
                                fontSize = 12.sp,
                                fontFamily = FontFamily.Monospace,
                                color = palette.muted,
                            )
                        }
                    }
                }
            },
            confirmButton = {
                Button(
                    onClick = {
                        pendingDeleteDevice = null
                        onRemoveDevice(device)
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.dangerFill, contentColor = Color.White),
                ) {
                    Text("删除")
                }
            },
            dismissButton = {
                TextButton(onClick = { pendingDeleteDevice = null }) {
                    Text("取消", color = palette.muted)
                }
            },
        )
    }

    val promptDevice = state.authRetryDevice ?: editingDevice
    if (promptDevice != null) {
        var newCode by remember(promptDevice.deviceId) { mutableStateOf("") }
        AlertDialog(
            onDismissRequest = {
                editingDevice = null
                onDismissAuthRetry()
            },
            containerColor = palette.panel,
            title = {
                Text(
                    if (state.authRetryDevice != null) "配对码已失效，请重新输入" else "更新设备配对码",
                    color = palette.ink,
                )
            },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        "${promptDevice.hostName.ifBlank { "远程设备" }}  (${promptDevice.formattedId})",
                        fontSize = 12.sp,
                        color = palette.muted,
                    )
                    if (state.authRetryDevice != null) {
                        Text(
                            "认证被拒后已自动清除缓存的旧配对码，不会自动重试。",
                            color = palette.caution,
                            fontSize = 12.sp,
                        )
                    }
                    OutlinedTextField(
                        value = newCode,
                        onValueChange = { raw ->
                            newCode = raw.filter { it in '0'..'9' || it in 'a'..'z' || it in 'A'..'Z' }.take(8)
                        },
                        label = { Text("伙伴的配对码") },
                        singleLine = true,
                        colors = textFieldColors(),
                    )
                }
            },
            confirmButton = {
                Button(
                    enabled = DeviceHistoryLogic.isValidAccessCode(newCode),
                    onClick = {
                        val dev = promptDevice
                        editingDevice = null
                        onDismissAuthRetry()
                        onUpdateDeviceCode(dev, newCode.uppercase(Locale.ROOT))
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
                ) {
                    Text("保存并连接")
                }
            },
            dismissButton = {
                TextButton(
                    onClick = {
                        editingDevice = null
                        onDismissAuthRetry()
                    },
                ) {
                    Text("取消", color = palette.muted)
                }
            },
        )
    }
}

@Composable
private fun DesktopInputField(
    value: String,
    onValueChange: (String) -> Unit,
    placeholder: String,
    palette: PlayfastPalette,
    visualTransformation: VisualTransformation = VisualTransformation.None,
    keyboardOptions: KeyboardOptions = KeyboardOptions.Default,
    keyboardActions: KeyboardActions = KeyboardActions.Default,
) {
    val interactionSource = remember { MutableInteractionSource() }
    val focused by interactionSource.collectIsFocusedAsState()

    Box(
        modifier = Modifier
            .fillMaxWidth()
            .height(46.dp)
            .clip(RoundedCornerShape(10.dp))
            .background(palette.well)
            .border(
                width = 1.dp,
                color = if (focused) palette.accent else palette.line,
                shape = RoundedCornerShape(10.dp),
            )
            .padding(horizontal = 14.dp),
        contentAlignment = Alignment.CenterStart,
    ) {
        if (value.isEmpty()) {
            Text(
                text = placeholder,
                color = palette.muted.copy(alpha = 0.72f),
                fontSize = 15.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
        BasicTextField(
            value = value,
            onValueChange = onValueChange,
            singleLine = true,
            textStyle = TextStyle(
                color = palette.ink,
                fontSize = 16.sp,
                fontFamily = FontFamily.Monospace,
            ),
            cursorBrush = SolidColor(palette.accent),
            visualTransformation = visualTransformation,
            keyboardOptions = keyboardOptions,
            keyboardActions = keyboardActions,
            interactionSource = interactionSource,
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun DeviceHistoryTile(
    device: SavedDevice,
    palette: PlayfastPalette,
    enabled: Boolean,
    modifier: Modifier = Modifier,
    onConnect: () -> Unit,
    onEditCode: () -> Unit,
    onEditUnlock: () -> Unit,
    onRequestDelete: () -> Unit,
) {
    var menuOpen by remember { mutableStateOf(false) }
    val timeText = remember(device.lastConnectedEpochMs) {
        if (device.lastConnectedEpochMs <= 0L) "从未"
        else SimpleDateFormat("MM-dd HH:mm", Locale.getDefault()).format(Date(device.lastConnectedEpochMs))
    }

    Box(modifier = modifier) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .heightIn(min = 82.dp)
                .clip(RoundedCornerShape(12.dp))
                .background(palette.panel)
                .border(
                    width = 1.dp,
                    color = if (menuOpen) palette.accent else palette.line,
                    shape = RoundedCornerShape(12.dp),
                )
                .combinedClickable(
                    enabled = enabled,
                    onClick = onConnect,
                    onLongClick = { menuOpen = true },
                )
                .padding(horizontal = 13.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(11.dp),
        ) {
            Box(
                modifier = Modifier
                    .size(38.dp)
                    .clip(RoundedCornerShape(10.dp))
                    .background(palette.well)
                    .border(1.dp, palette.line, RoundedCornerShape(10.dp)),
                contentAlignment = Alignment.Center,
            ) {
                PlatformGlyphIcon(
                    platform = device.platform,
                    tint = palette.ink,
                    modifier = Modifier.size(18.dp),
                )
            }
            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Text(
                    text = device.hostName.ifBlank { "远程设备" },
                    fontSize = 15.sp,
                    lineHeight = 19.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = palette.ink,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = device.formattedId,
                    fontSize = 12.sp,
                    lineHeight = 16.sp,
                    fontWeight = FontWeight.Medium,
                    color = palette.ink.copy(alpha = 0.78f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = "上次连接 · $timeText",
                    fontSize = 11.sp,
                    lineHeight = 14.sp,
                    color = palette.muted,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            Box(
                modifier = Modifier
                    .size(28.dp)
                    .clip(RoundedCornerShape(7.dp))
                    .background(if (device.hasUnlockSecret) palette.accent.copy(alpha = 0.14f) else Color.Transparent)
                    .clickable(onClick = onEditUnlock),
                contentAlignment = Alignment.Center,
            ) {
                Icon(
                    imageVector = Icons.Default.Key,
                    contentDescription = "远程解锁密码",
                    tint = if (device.hasUnlockSecret) palette.accent else palette.muted,
                    modifier = Modifier.size(16.dp),
                )
            }
        }

        DropdownMenu(
            expanded = menuOpen,
            onDismissRequest = { menuOpen = false },
            containerColor = palette.panel,
        ) {
            DropdownMenuItem(
                text = { Text("远程解锁密码…", color = palette.ink) },
                onClick = {
                    menuOpen = false
                    onEditUnlock()
                },
            )
            DropdownMenuItem(
                text = { Text("更新配对码", color = palette.ink) },
                onClick = {
                    menuOpen = false
                    onEditCode()
                },
            )
            DropdownMenuItem(
                text = { Text("删除设备", color = palette.dangerInk) },
                onClick = {
                    menuOpen = false
                    onRequestDelete()
                },
            )
        }
    }
}

@Composable
internal fun textFieldColors() = LocalPlayfastPalette.current.let { p ->
    OutlinedTextFieldDefaults.colors(
        focusedBorderColor = p.accent,
        unfocusedBorderColor = p.line,
        focusedLabelColor = p.accent,
        unfocusedLabelColor = p.muted,
        cursorColor = p.accent,
        focusedTextColor = p.ink,
        unfocusedTextColor = p.ink,
        focusedContainerColor = p.well,
        unfocusedContainerColor = p.well,
        focusedPlaceholderColor = p.muted.copy(alpha = 0.72f),
        unfocusedPlaceholderColor = p.muted.copy(alpha = 0.72f),
    )
}
