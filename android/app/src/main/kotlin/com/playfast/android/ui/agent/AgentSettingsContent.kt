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
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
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
import com.playfast.android.data.AgentModelPoolOption
import com.playfast.android.data.AgentProviderChannelItem
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AgentSettingsLogic
import com.playfast.android.ui.home.textFieldColors
import com.playfast.android.ui.theme.LocalPlayfastPalette
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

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
    val channels: List<AgentProviderChannelItem>? = null,
    val channelPlainKeys: Map<String, String> = emptyMap(),
    val channelClearKeys: Set<String> = emptySet(),
    val fastProviderId: String = "",
    val fastModel: String = "",
    val slowMode: String = "follow_fast",
    val slowProviderId: String = "",
    val slowModel: String = "",
    val slowReasoningEffort: String = "low",
    val playbookEnabled: Boolean = true,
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
    playbookCount: Int = 0,
    canClearPlaybook: Boolean = true,
    onClearPlaybook: () -> Unit = {},
    onResolveSavedChannelKey: (String) -> String = { "" },
) {
    val palette = LocalPlayfastPalette.current
    val scope = rememberCoroutineScope()

    var channels by remember(settings) {
        mutableStateOf(
            if (settings.channels.isNotEmpty()) {
                settings.channels
            } else {
                listOf(
                    AgentProviderChannelItem(
                        id = "ch_default",
                        name = "默认渠道",
                        dialect = settings.dialect,
                        baseUrl = settings.url,
                        models = if (settings.model.isNotBlank()) listOf(settings.model) else emptyList(),
                        encryptedApiKey = settings.encryptedApiKey,
                        enabled = true,
                    ),
                )
            },
        )
    }
    var selectedChannelId by remember(settings) {
        mutableStateOf(
            settings.fastProviderId.ifEmpty { channels.firstOrNull()?.id ?: "ch_default" },
        )
    }
    var pendingPlainKeys by remember(settings) { mutableStateOf<Map<String, String>>(emptyMap()) }
    var pendingClearKeys by remember(settings) { mutableStateOf<Set<String>>(emptySet()) }
    var deletedChannelIds by remember(settings) { mutableStateOf<Set<String>>(emptySet()) }
    var showApiKey by remember { mutableStateOf(false) }
    var newModelInput by remember { mutableStateOf("") }

    var fetchingModels by remember { mutableStateOf(false) }
    var fetchStatus by remember { mutableStateOf("") }
    var fetchOk by remember { mutableStateOf(false) }
    var fetchedModels by remember { mutableStateOf<List<String>>(emptyList()) }
    var fetchJob by remember { mutableStateOf<Job?>(null) }

    DisposableEffect(Unit) {
        onDispose {
            fetchJob?.cancel()
            fetchJob = null
        }
    }

    var fastProviderId by remember(settings) {
        mutableStateOf(settings.fastProviderId.ifEmpty { channels.firstOrNull()?.id ?: "ch_default" })
    }
    var fastModel by remember(settings) {
        mutableStateOf(settings.fastModel.ifEmpty { settings.model })
    }
    var slowMode by remember(settings) { mutableStateOf(settings.slowMode) }
    var slowProviderId by remember(settings) { mutableStateOf(settings.slowProviderId) }
    var slowModel by remember(settings) { mutableStateOf(settings.slowModel) }
    var slowReasoningEffort by remember(settings) { mutableStateOf(settings.slowReasoningEffort) }
    var playbookEnabled by remember(settings) { mutableStateOf(settings.playbookEnabled) }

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

    val activeCh = channels.firstOrNull { it.id == selectedChannelId } ?: channels.first()
    val updateActiveChannel: (AgentProviderChannelItem.() -> AgentProviderChannelItem) -> Unit = { mut ->
        channels = channels.map { if (it.id == activeCh.id) it.mut() else it }
    }

    val draftSettings = remember(channels, fastProviderId, fastModel, slowMode, slowProviderId, slowModel) {
        settings.copy(
            channels = channels,
            fastProviderId = fastProviderId,
            fastModel = fastModel,
            slowMode = slowMode,
            slowProviderId = slowProviderId,
            slowModel = slowModel,
        )
    }
    val fastPool: List<AgentModelPoolOption> = remember(draftSettings) { draftSettings.fastModelPool() }
    val slowPool: List<AgentModelPoolOption> = remember(draftSettings) { draftSettings.slowModelPool() }
    val activeFastChannel = channels.firstOrNull { it.id == fastProviderId } ?: activeCh
    val activeFastIsRealtime = activeFastChannel.isRealtime

    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        // 1A. DSH-style Provider Channels & Model Pool
        SectionHeader("模型渠道与模型库")
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            channels.forEach { ch ->
                SelectPill(
                    label = "${ch.name.ifBlank { ch.id }} (${ch.models.size})",
                    selected = ch.id == activeCh.id,
                    onClick = {
                        if (selectedChannelId != ch.id) {
                            fetchJob?.cancel()
                            fetchJob = null
                            fetchingModels = false
                            selectedChannelId = ch.id
                            fetchedModels = emptyList()
                            fetchStatus = ""
                        }
                    },
                )
            }
            SelectPill(
                label = "+ 新增渠道",
                selected = false,
                onClick = {
                    fetchJob?.cancel()
                    fetchJob = null
                    fetchingModels = false
                    var displayIdx = channels.size + 1
                    val nextId = "ch_" + java.util.UUID.randomUUID().toString().replace("-", "").take(12)
                    val created = AgentProviderChannelItem(
                        id = nextId,
                        name = "渠道 $displayIdx",
                        dialect = AgentSettingsLogic.DIALECT_HTTP_VLM,
                    )
                    channels = channels + created
                    selectedChannelId = nextId
                    fetchedModels = emptyList()
                    fetchStatus = ""
                },
            )
        }

        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            OutlinedTextField(
                value = activeCh.name,
                onValueChange = { nextName -> updateActiveChannel { copy(name = nextName) } },
                label = { Text("渠道名称") },
                placeholder = { Text("例如：OpenRouter / 硅基流动") },
                singleLine = true,
                colors = textFieldColors(),
                modifier = Modifier.weight(1f),
            )
            if (channels.size > 1) {
                OutlinedButton(
                    onClick = {
                        val deletedId = activeCh.id
                        fetchJob?.cancel()
                        fetchJob = null
                        fetchingModels = false
                        fetchedModels = emptyList()
                        fetchStatus = ""
                        val remaining = channels.filterNot { it.id == deletedId }
                        channels = remaining
                        selectedChannelId = remaining.first().id
                        pendingPlainKeys = pendingPlainKeys - deletedId
                        pendingClearKeys = pendingClearKeys - deletedId
                        deletedChannelIds = deletedChannelIds + deletedId
                        if (fastProviderId == deletedId) {
                            fastProviderId = remaining.first().id
                            fastModel = remaining.first().models.firstOrNull().orEmpty()
                        }
                        if (slowProviderId == deletedId) {
                            slowMode = "follow_fast"
                            slowProviderId = ""
                            slowModel = ""
                        }
                    },
                ) {
                    Text("删除", color = palette.warning, fontSize = 12.sp)
                }
            }
        }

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
                    selected = activeCh.dialect == id,
                    onClick = {
                        val curModel = activeCh.models.firstOrNull().orEmpty()
                        val (nextUrl, nextModel) = AgentSettingsLogic.selectDialectPresets(activeCh.baseUrl, curModel, id)
                        updateActiveChannel {
                            val nextModels = if (models.isEmpty() && nextModel.isNotBlank()) listOf(nextModel) else models
                            copy(dialect = id, baseUrl = nextUrl, models = nextModels)
                        }
                    },
                )
            }
        }

        OutlinedTextField(
            value = activeCh.baseUrl,
            onValueChange = { nextUrl -> updateActiveChannel { copy(baseUrl = nextUrl) } },
            label = { Text("接口地址") },
            placeholder = {
                Text(if (activeCh.dialect == AgentSettingsLogic.DIALECT_HTTP_VLM) "https://api.example.com/v1" else "wss://...")
            },
            singleLine = true,
            colors = textFieldColors(),
            modifier = Modifier.fillMaxWidth(),
        )

        val draftKey = pendingPlainKeys[activeCh.id].orEmpty()
        val clearMarked = activeCh.id in pendingClearKeys
        val hasSavedChannelKey = activeCh.hasApiKey && !clearMarked

        OutlinedTextField(
            value = draftKey,
            onValueChange = { typed ->
                pendingPlainKeys = pendingPlainKeys + (activeCh.id to typed)
                if (typed.isNotEmpty()) pendingClearKeys = pendingClearKeys - activeCh.id
            },
            label = { Text("渠道 API 密钥") },
            placeholder = {
                Text(
                    if (hasSavedChannelKey) "该渠道已保存密钥，留空保留原密钥" else "输入该渠道 API 密钥（Keystore 加密）",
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
        if (hasSavedChannelKey) {
            OutlinedButton(
                onClick = {
                    pendingClearKeys = pendingClearKeys + activeCh.id
                    pendingPlainKeys = pendingPlainKeys - activeCh.id
                },
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("清除该渠道已保存的 API 密钥", color = palette.caution, fontSize = 12.sp)
            }
        }

        // Dual-support model list: manual add + `/models` fetch & toggle
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            OutlinedTextField(
                value = newModelInput,
                onValueChange = { newModelInput = it },
                label = { Text("添加启用模型") },
                placeholder = { Text("输入模型 ID") },
                singleLine = true,
                colors = textFieldColors(),
                modifier = Modifier.weight(1f),
            )
            OutlinedButton(
                onClick = {
                    val m = AgentSettingsLogic.cleanAsciiField(newModelInput)
                    if (m.isNotEmpty() && m !in activeCh.models) {
                        updateActiveChannel { copy(models = models + m) }
                        if (fastModel.isBlank()) {
                            fastProviderId = activeCh.id
                            fastModel = m
                        }
                    }
                    newModelInput = ""
                },
            ) {
                Text("添加", fontSize = 12.sp)
            }
            if (activeCh.dialect == AgentSettingsLogic.DIALECT_HTTP_VLM) {
                OutlinedButton(
                    enabled = !fetchingModels,
                    onClick = {
                        val reqChannelId = activeCh.id
                        val urlToUse = activeCh.baseUrl
                        val draftKeySnapshot = draftKey
                        val shouldResolveSaved = !clearMarked && draftKeySnapshot.isBlank()
                        fetchJob?.cancel()
                        fetchingModels = true
                        fetchStatus = "正在拉取模型列表…"
                        fetchOk = false
                        fetchJob = scope.launch {
                            val result = withContext(Dispatchers.IO) {
                                val keyToUse = if (shouldResolveSaved) {
                                    onResolveSavedChannelKey(reqChannelId)
                                } else {
                                    draftKeySnapshot
                                }
                                AgentSettingsLogic.fetchProviderModelsBlocking(urlToUse, keyToUse)
                            }
                            if (selectedChannelId != reqChannelId) return@launch
                            fetchingModels = false
                            result.onSuccess { list ->
                                fetchedModels = list
                                fetchOk = true
                                fetchStatus = "已拉取 ${list.size} 个模型，点击勾选启用"
                            }.onFailure { err ->
                                fetchOk = false
                                fetchStatus = err.message ?: "拉取模型失败"
                            }
                        }
                    },
                ) {
                    Text(if (fetchingModels) "拉取中…" else "拉取模型", fontSize = 12.sp)
                }
            }
        }

        if (activeCh.models.isNotEmpty()) {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                activeCh.models.forEach { mid ->
                    SelectPill(
                        label = "$mid  ✕",
                        selected = true,
                        onClick = {
                            updateActiveChannel { copy(models = models.filterNot { it == mid }) }
                        },
                    )
                }
            }
        }

        if (fetchStatus.isNotEmpty()) {
            Text(
                text = fetchStatus,
                color = if (fetchOk) palette.success else palette.warning,
                fontSize = 11.sp,
            )
        }
        if (fetchedModels.isNotEmpty()) {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                fetchedModels.take(40).forEach { mid ->
                    val enabledInCh = mid in activeCh.models
                    SelectPill(
                        label = (if (enabledInCh) "✓ " else "+ ") + mid,
                        selected = enabledInCh,
                        onClick = {
                            updateActiveChannel {
                                val next = if (mid in models) models.filterNot { it == mid } else (models + mid)
                                copy(models = next)
                            }
                        },
                    )
                }
            }
        }

        // 1B. Fast / Slow Dual-Brain Role Selector
        HorizontalDivider(color = palette.line)
        SectionHeader("快慢双脑角色分配")
        Text("⚡ 快脑（高频执行 / 主模型）", fontSize = 12.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
        if (fastPool.isEmpty()) {
            Text("请先在上方渠道添加至少一个可用模型。", fontSize = 11.sp, color = palette.muted)
        } else {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                fastPool.forEach { opt ->
                    SelectPill(
                        label = opt.label + if (opt.isRealtime) " · ${opt.badge}" else "",
                        selected = fastProviderId == opt.providerId && fastModel == opt.model,
                        onClick = {
                            fastProviderId = opt.providerId
                            fastModel = opt.model
                        },
                    )
                }
            }
        }

        if (activeFastIsRealtime) {
            Text(
                text = "当前主模型为全双工实时语音流（单脑端到端直连，自动收起慢脑规划配置）。",
                fontSize = 11.sp,
                color = palette.muted,
            )
        } else {
            Text("🧠 慢脑（规划、质检与纠偏模型）", fontSize = 12.sp, fontWeight = FontWeight.SemiBold, color = palette.ink)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                slowPool.forEach { opt ->
                    val picked = if (opt.mode == "follow_fast") {
                        slowMode != "custom"
                    } else {
                        slowMode == "custom" && slowProviderId == opt.providerId && slowModel == opt.model
                    }
                    SelectPill(
                        label = opt.label,
                        selected = picked,
                        onClick = {
                            slowMode = opt.mode
                            slowProviderId = opt.providerId
                            slowModel = opt.model
                        },
                    )
                }
            }

            Text("慢脑思考档位", fontSize = 12.sp, color = palette.ink)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                listOf(
                    "low" to "低（默认）",
                    "medium" to "中",
                    "high" to "高",
                    "disabled" to "关闭",
                ).forEach { (id, label) ->
                    SelectPill(
                        label = label,
                        selected = slowReasoningEffort == id,
                        onClick = { slowReasoningEffort = id },
                    )
                }
            }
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
        SectionHeader("单次任务步数上限与经验手册")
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

        val pbLabel = if (playbookCount > 0) "持久经验手册 (Playbook · 已存 $playbookCount 条)" else "持久经验手册 (Playbook)"
        AgentSwitchRow(pbLabel, playbookEnabled) { playbookEnabled = it }
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = if (canClearPlaybook) {
                    "仅在踩坑翻盘后由慢脑提炼或听从“记住：…”口令，按需唤醒，连续失灵自动淘汰。"
                } else {
                    "仅在踩坑翻盘后由慢脑提炼或听从“记住：…”口令，按需唤醒，连续失灵自动淘汰（清空经验需在已连接会话内操作）。"
                },
                fontSize = 11.sp,
                color = palette.muted,
                modifier = Modifier.weight(1f).padding(end = 8.dp),
            )
            OutlinedButton(
                enabled = canClearPlaybook,
                onClick = onClearPlaybook,
            ) {
                Text(if (canClearPlaybook) "清空经验" else "会话内可用", fontSize = 12.sp)
            }
        }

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
                val typedPendingModel = AgentSettingsLogic.cleanAsciiField(newModelInput)
                val finalChannels = if (typedPendingModel.isNotEmpty()) {
                    channels.map {
                        if (it.id == activeCh.id && typedPendingModel !in it.models) {
                            it.copy(models = it.models + typedPendingModel)
                        } else {
                            it
                        }
                    }
                } else {
                    channels
                }
                val effFastModel = fastModel.ifBlank { typedPendingModel }
                val primaryCh = finalChannels.firstOrNull { it.id == fastProviderId } ?: finalChannels.first()

                val insecureCh = finalChannels.firstOrNull { ch ->
                    val newKey = AgentSettingsLogic.cleanAsciiField(pendingPlainKeys[ch.id].orEmpty())
                    val chHasKey = ch.id !in pendingClearKeys && (newKey.isNotEmpty() || ch.hasApiKey)
                    AgentSettingsLogic.isInsecurePublicCleartextEndpoint(ch.baseUrl, chHasKey)
                }
                if (insecureCh != null) {
                    validationError =
                        "安全拦截：渠道「${insecureCh.name}」为公网地址且携带 API 密钥，须使用 HTTPS / WSS（仅本机或局域网支持明文 HTTP）。"
                    return@Button
                }
                val effAsrHasKey = !clearAsrApiKey && (asrApiKey.isNotBlank() || settings.hasAsrApiKey)
                if (asrMode == AgentSettingsLogic.ASR_MODE_HTTP &&
                    AgentSettingsLogic.isInsecurePublicCleartextEndpoint(asrEndpoint, effAsrHasKey)
                ) {
                    validationError = "安全拦截：公网 ASR 接口携带语音密钥时须使用 HTTPS（仅本机或局域网支持明文 HTTP）。"
                    return@Button
                }

                validationError = ""
                onSave(
                    AgentSettingsSaveRequest(
                        dialect = primaryCh.dialect,
                        url = primaryCh.baseUrl,
                        model = effFastModel,
                        apiKey = "",
                        clearApiKey = false,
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
                        channels = finalChannels,
                        channelPlainKeys = pendingPlainKeys,
                        channelClearKeys = pendingClearKeys + deletedChannelIds,
                        fastProviderId = fastProviderId,
                        fastModel = effFastModel,
                        slowMode = slowMode,
                        slowProviderId = slowProviderId,
                        slowModel = slowModel,
                        slowReasoningEffort = slowReasoningEffort,
                        playbookEnabled = playbookEnabled,
                    ),
                )
                newModelInput = ""
                pendingPlainKeys = emptyMap()
                pendingClearKeys = emptySet()
                deletedChannelIds = emptySet()
                asrApiKey = ""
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
    playbookCount: Int = 0,
    onClearPlaybook: () -> Unit = {},
    onResolveSavedChannelKey: (String) -> String = { "" },
) {
    val palette = LocalPlayfastPalette.current
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = palette.panel,
        title = { Text("AI 助手模型与语音设置", color = palette.ink, fontSize = 17.sp) },
        text = {
            Column(
                modifier = Modifier
                    .heightIn(max = 480.dp)
                    .verticalScroll(rememberScrollState()),
            ) {
                AgentSettingsForm(
                    settings = settings,
                    saveNotice = saveNotice,
                    saveNoticeOk = saveNoticeOk,
                    saving = saving,
                    onSave = onSave,
                    playbookCount = playbookCount,
                    onClearPlaybook = onClearPlaybook,
                    onResolveSavedChannelKey = onResolveSavedChannelKey,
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
