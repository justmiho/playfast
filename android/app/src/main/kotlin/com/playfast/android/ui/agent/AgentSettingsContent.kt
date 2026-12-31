package com.playfast.android.ui.agent

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AgentSettingsLogic
import com.playfast.android.ui.home.textFieldColors
import com.playfast.android.ui.theme.LocalPlayfastPalette

data class AgentSettingsSaveRequest(
    val dialect: String,
    val url: String,
    val model: String,
    val apiKey: String,
    val clearApiKey: Boolean,
    val asrMode: String,
    val asrProfile: String,
    val asrEndpoint: String,
    val asrModel: String,
    val asrApiKey: String,
    val clearAsrApiKey: Boolean,
    val captureMaxEdge: Int,
    val captureJpegQuality: Int,
    val virtualCursor: Boolean,
    val routeRepliesToCaptions: Boolean,
    val ttsEnabled: Boolean,
    val deviceTarget: String,
    val displayTarget: String,
    val maxStepsPerTask: Int = 160,
    val remoteEscStop: Boolean = false,
)

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun AgentSettingsForm(
    settings: AgentSettings,
    saveNotice: String,
    saveNoticeOk: Boolean,
    saving: Boolean,
    onSave: (AgentSettingsSaveRequest) -> Unit,
    modifier: Modifier = Modifier,
    saveButtonText: String = "保存并应用",
) {
    val palette = LocalPlayfastPalette.current
    var dialect by remember(settings) { mutableStateOf(settings.dialect) }
    var url by remember(settings) { mutableStateOf(settings.url) }
    var model by remember(settings) { mutableStateOf(settings.model) }
    var apiKey by remember(settings) { mutableStateOf("") }
    var showApiKey by remember { mutableStateOf(false) }
    var clearApiKey by remember(settings) { mutableStateOf(false) }

    var asrMode by remember(settings) { mutableStateOf(settings.asrMode) }
    var asrProfile by remember(settings) { mutableStateOf(settings.asrProfile) }
    var asrEndpoint by remember(settings) { mutableStateOf(settings.asrEndpoint) }
    var asrModel by remember(settings) { mutableStateOf(settings.asrModel) }
    var asrApiKey by remember(settings) { mutableStateOf("") }
    var showAsrApiKey by remember { mutableStateOf(false) }
    var clearAsrApiKey by remember(settings) { mutableStateOf(false) }

    var maxEdgeText by remember(settings) { mutableStateOf(settings.captureMaxEdge.toString()) }
    var jpegQualityText by remember(settings) { mutableStateOf(settings.captureJpegQuality.toString()) }
    var virtualCursor by remember(settings) { mutableStateOf(settings.virtualCursor) }
    var routeCaptions by remember(settings) { mutableStateOf(settings.routeRepliesToCaptions) }
    var ttsEnabled by remember(settings) { mutableStateOf(settings.ttsEnabled) }
    var maxStepsText by remember(settings) { mutableStateOf(settings.maxStepsPerTask.toString()) }
    var remoteEscStop by remember(settings) { mutableStateOf(settings.remoteEscStop) }
    var validationError by remember { mutableStateOf("") }

    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        SectionHeader("视觉模型与实时接口")
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            listOf(
                AgentSettingsLogic.DIALECT_HTTP_VLM to "HTTP VLM",
                AgentSettingsLogic.DIALECT_OPENAI_REALTIME to "OpenAI Realtime",
                AgentSettingsLogic.DIALECT_GEMINI_LIVE to "Gemini Live",
            ).forEach { (id, label) ->
                SelectPill(
                    label = label,
                    selected = dialect == id,
                    onClick = {
                        val (nextUrl, nextModel) = AgentSettingsLogic.selectDialectPresets(url, model, id)
                        dialect = id
                        url = nextUrl
                        model = nextModel
                    },
                )
            }
        }

        OutlinedTextField(
            value = url,
            onValueChange = { url = it },
            label = { Text("接口地址") },
            placeholder = {
                Text(if (dialect == AgentSettingsLogic.DIALECT_HTTP_VLM) "https://api.example.com/v1" else "wss://...")
            },
            singleLine = true,
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )
        OutlinedTextField(
            value = model,
            onValueChange = { model = it },
            label = { Text("模型名称") },
            placeholder = { Text("输入模型 ID") },
            singleLine = true,
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )
        OutlinedTextField(
            value = apiKey,
            onValueChange = {
                apiKey = it
                if (it.isNotEmpty()) clearApiKey = false
            },
            label = { Text("API 密钥") },
            placeholder = {
                Text(
                    if (settings.hasApiKey && !clearApiKey) "已保存密钥，留空可保留原密钥" else "输入 API 密钥",
                )
            },
            singleLine = true,
            visualTransformation = if (showApiKey) VisualTransformation.None else PasswordVisualTransformation(),
            trailingIcon = {
                IconButton(onClick = { showApiKey = !showApiKey }) {
                    Icon(
                        if (showApiKey) Icons.Default.VisibilityOff else Icons.Default.Visibility,
                        contentDescription = if (showApiKey) "隐藏密钥" else "显示密钥",
                        tint = palette.muted,
                    )
                }
            },
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )
        if (settings.hasApiKey && !clearApiKey) {
            OutlinedButton(
                onClick = {
                    clearApiKey = true
                    apiKey = ""
                },
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("清除已保存的 API 密钥", color = palette.caution, fontSize = 12.sp)
            }
        } else if (clearApiKey) {
            Text("保存后将清除已存储的 API 密钥。", color = palette.caution, fontSize = 11.sp)
        }

        HorizontalDivider(color = palette.line)
        SectionHeader("语音识别 (ASR)")
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            SelectPill(
                label = "本地离线识别",
                selected = asrMode == AgentSettingsLogic.ASR_MODE_LOCAL,
                onClick = { asrMode = AgentSettingsLogic.ASR_MODE_LOCAL },
            )
            SelectPill(
                label = "远程 HTTP 接口",
                selected = asrMode == AgentSettingsLogic.ASR_MODE_HTTP,
                onClick = { asrMode = AgentSettingsLogic.ASR_MODE_HTTP },
            )
        }

        if (asrMode == AgentSettingsLogic.ASR_MODE_LOCAL) {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                listOf(
                    "sensevoice-small" to "SenseVoice",
                    "paraformer-zh" to "Paraformer",
                    "whisper-small" to "Whisper",
                ).forEach { (id, label) ->
                    SelectPill(
                        label = label,
                        selected = asrProfile == id,
                        onClick = { asrProfile = id },
                    )
                }
            }
            Text(
                text = "由被控电脑本地离线识别语音，无需语音密钥（需被控端安装离线语音包）。",
                style = MaterialTheme.typography.bodySmall,
            )
        } else {
            OutlinedTextField(
                value = asrEndpoint,
                onValueChange = { asrEndpoint = it },
                label = { Text("ASR 接口地址") },
                placeholder = { Text("https://...") },
                singleLine = true,
                colors = textFieldColors(),
                modifier = Modifier.fillMaxWidth(),
            )
            OutlinedTextField(
                value = asrModel,
                onValueChange = { asrModel = it },
                label = { Text("ASR 模型") },
                placeholder = { Text("whisper-1") },
                singleLine = true,
                colors = textFieldColors(),
                modifier = Modifier.fillMaxWidth(),
            )
            OutlinedTextField(
                value = asrApiKey,
                onValueChange = {
                    asrApiKey = it
                    if (it.isNotEmpty()) clearAsrApiKey = false
                },
                label = { Text("ASR 语音密钥") },
                placeholder = {
                    Text(
                        if (settings.hasAsrApiKey && !clearAsrApiKey) "已保存，留空可保留原密钥" else "输入语音密钥",
                    )
                },
                singleLine = true,
                visualTransformation = if (showAsrApiKey) VisualTransformation.None else PasswordVisualTransformation(),
                trailingIcon = {
                    IconButton(onClick = { showAsrApiKey = !showAsrApiKey }) {
                        Icon(
                            if (showAsrApiKey) Icons.Default.VisibilityOff else Icons.Default.Visibility,
                            contentDescription = if (showAsrApiKey) "隐藏语音密钥" else "显示语音密钥",
                            tint = palette.muted,
                        )
                    }
                },
                colors = textFieldColors(),
                modifier = Modifier.fillMaxWidth(),
            )
            if (settings.hasAsrApiKey && !clearAsrApiKey) {
                OutlinedButton(
                    onClick = {
                        clearAsrApiKey = true
                        asrApiKey = ""
                    },
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Text("清除已保存的语音密钥", color = palette.caution, fontSize = 12.sp)
                }
            }
        }

        HorizontalDivider(color = palette.line)
        SectionHeader("截图质量与交互")
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            OutlinedTextField(
                value = maxEdgeText,
                onValueChange = { maxEdgeText = it.filter(Char::isDigit).take(4) },
                label = { Text("最长边 (640-3840)") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                colors = textFieldColors(),
                modifier = Modifier.weight(1f),
            )
            OutlinedTextField(
                value = jpegQualityText,
                onValueChange = { jpegQualityText = it.filter(Char::isDigit).take(2) },
                label = { Text("JPEG 质量 (30-95)") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                colors = textFieldColors(),
                modifier = Modifier.weight(1f),
            )
        }

        AgentSwitchRow("显示虚拟 AI 光标", virtualCursor) { virtualCursor = it }
        AgentSwitchRow("简短回复与语音转写显示为字幕", routeCaptions) { routeCaptions = it }
        AgentSwitchRow("手机端朗读回复 (TTS)", ttsEnabled) { ttsEnabled = it }

        HorizontalDivider(color = palette.line)
        SectionHeader("单次任务步数上限")
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            listOf(36, 160, 300).forEach { preset ->
                SelectPill(
                    label = preset.toString(),
                    selected = maxStepsText.trim().toIntOrNull() == preset,
                    onClick = { maxStepsText = preset.toString() },
                )
            }
            OutlinedTextField(
                value = maxStepsText,
                onValueChange = { maxStepsText = it.filter(Char::isDigit).take(4) },
                label = { Text("步数 (10-1000)") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                colors = textFieldColors(),
                modifier = Modifier.weight(1f),
            )
        }
        AgentSwitchRow("被控端物理 Esc 急停", remoteEscStop) { remoteEscStop = it }

        val notice = validationError.ifEmpty { saveNotice }
        val noticeColor = when {
            validationError.isNotEmpty() -> palette.warning
            saveNoticeOk -> palette.success
            else -> palette.warning
        }
        if (notice.isNotEmpty()) {
            Text(text = notice, color = noticeColor, fontSize = 12.sp)
        }

        Button(
            enabled = !saving,
            onClick = {
                val edge = maxEdgeText.trim().toIntOrNull()
                val quality = jpegQualityText.trim().toIntOrNull()
                val maxSteps = maxStepsText.trim().toIntOrNull()
                if (edge == null || edge !in AgentSettingsLogic.MIN_CAPTURE_EDGE..AgentSettingsLogic.MAX_CAPTURE_EDGE ||
                    quality == null || quality !in AgentSettingsLogic.MIN_JPEG_QUALITY..AgentSettingsLogic.MAX_JPEG_QUALITY ||
                    maxSteps == null || maxSteps !in AgentSettingsLogic.MIN_MAX_STEPS..AgentSettingsLogic.MAX_MAX_STEPS
                ) {
                    validationError = "请输入有效整数：最长边 640–3840，JPEG 质量 30–95，步数 10–1000。"
                    return@Button
                }
                validationError = ""
                onSave(
                    AgentSettingsSaveRequest(
                        dialect = dialect,
                        url = url,
                        model = model,
                        apiKey = apiKey,
                        clearApiKey = clearApiKey,
                        asrMode = asrMode,
                        asrProfile = asrProfile,
                        asrEndpoint = asrEndpoint,
                        asrModel = asrModel,
                        asrApiKey = asrApiKey,
                        clearAsrApiKey = clearAsrApiKey,
                        captureMaxEdge = edge,
                        captureJpegQuality = quality,
                        virtualCursor = virtualCursor,
                        routeRepliesToCaptions = routeCaptions,
                        ttsEnabled = ttsEnabled,
                        deviceTarget = settings.deviceTarget,
                        displayTarget = settings.displayTarget,
                        maxStepsPerTask = maxSteps,
                        remoteEscStop = remoteEscStop,
                    ),
                )
                apiKey = ""
                asrApiKey = ""
                clearApiKey = false
                clearAsrApiKey = false
            },
            colors = ButtonDefaults.buttonColors(containerColor = palette.accent, contentColor = palette.onAccent),
            shape = RoundedCornerShape(10.dp),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text(if (saving) "正在同步…" else saveButtonText, fontWeight = FontWeight.SemiBold)
        }
    }
}

@Composable
fun AgentSettingsDialog(
    settings: AgentSettings,
    saveNotice: String,
    saveNoticeOk: Boolean,
    saving: Boolean,
    onDismiss: () -> Unit,
    onSave: (AgentSettingsSaveRequest) -> Unit,
) {
    val palette = LocalPlayfastPalette.current
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = palette.panel,
        title = { Text("AI 助手模型与语音设置", color = palette.ink, fontSize = 17.sp) },
        text = {
            Column(
                modifier = Modifier
                    .heightIn(max = 460.dp)
                    .verticalScroll(rememberScrollState()),
            ) {
                AgentSettingsForm(
                    settings = settings,
                    saveNotice = saveNotice,
                    saveNoticeOk = saveNoticeOk,
                    saving = saving,
                    onSave = onSave,
                )
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text("关闭", color = palette.muted)
            }
        },
    )
}

@Composable
private fun SectionHeader(title: String) {
    val palette = LocalPlayfastPalette.current
    Text(
        text = title,
        fontSize = 12.sp,
        fontWeight = FontWeight.SemiBold,
        color = palette.accent,
    )
}

@Composable
private fun SelectPill(label: String, selected: Boolean, onClick: () -> Unit) {
    val palette = LocalPlayfastPalette.current
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(50))
            .background(if (selected) palette.accent.copy(alpha = if (palette.isDark) 0.22f else 0.14f) else palette.inset)
            .border(1.dp, if (selected) palette.accent else palette.line, RoundedCornerShape(50))
            .clickable(onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 6.dp),
    ) {
        Text(
            text = label,
            fontSize = 12.sp,
            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
            color = if (selected) palette.accent else palette.ink,
        )
    }
}

@Composable
private fun AgentSwitchRow(label: String, checked: Boolean, onCheckedChange: (Boolean) -> Unit) {
    val palette = LocalPlayfastPalette.current
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(label, style = MaterialTheme.typography.bodySmall.copy(color = palette.ink), modifier = Modifier.weight(1f))
        Switch(checked = checked, onCheckedChange = onCheckedChange)
    }
}
