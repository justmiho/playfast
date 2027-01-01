package com.playfast.android.ui.agent

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.playfast.android.data.AgentModelPoolOption
import com.playfast.android.data.AgentProviderChannelItem
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AgentSettingsLogic
import com.playfast.android.ui.components.PfButtonSize
import com.playfast.android.ui.components.PfCtaButton
import com.playfast.android.ui.components.PfFieldLabel
import com.playfast.android.ui.components.PfGlassButton
import com.playfast.android.ui.components.PfHairline
import com.playfast.android.ui.components.PfIcon
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfInput
import com.playfast.android.ui.components.PfLinkButton
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.PfOptionPill
import com.playfast.android.ui.components.PfOptionPills
import com.playfast.android.ui.components.PfSectionTitle
import com.playfast.android.ui.components.PfSegmentedControl
import com.playfast.android.ui.components.PfSpinner
import com.playfast.android.ui.components.PfSwitch
import com.playfast.android.ui.components.PfTagPill
import com.playfast.android.ui.components.pfGlass
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.tabular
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
    val contextMaxTokens: Int = AgentSettingsLogic.DEFAULT_CONTEXT_TOKENS,
    val remoteEscStop: Boolean = false,
    val channels: List<AgentProviderChannelItem>? = null,
    val channelPlainKeys: Map<String, String> = emptyMap(),
    val channelClearKeys: Set<String> = emptySet(),
    val fastProviderId: String = "",
    val fastModel: String = "",
    val fastReasoningEffort: String = "disabled",
    val slowMode: String = "follow_fast",
    val slowProviderId: String = "",
    val slowModel: String = "",
    val slowReasoningEffort: String = "low",
    val playbookEnabled: Boolean = true,
)

private val ALL_EFFORT_OPTIONS: List<Pair<String, String>> = listOf(
    "disabled" to "关闭",
    "default" to "默认",
    "minimal" to "极低",
    "low" to "低",
    "medium" to "中",
    "high" to "高",
    "max" to "最高",
)

private val CONTEXT_PRESETS_K: List<Int> = listOf(64, 128, 200, 256)
private val MAX_STEPS_PRESETS: List<Int> = listOf(36, 160, 300)

/**
 * 1:1 复刻 playfast_c_full_prototype.html `SET.ai1(false)` + `SET.ai2(false)`：
 * 模型渠道 / 模型 / 语音识别 / 行为 四张液态玻璃卡片 + 底部 `.glass.strong.savebar`。
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun AgentSettingsForm(
    settings: AgentSettings,
    saveNotice: String,
    saveNoticeOk: Boolean,
    saving: Boolean,
    onSave: (AgentSettingsSaveRequest) -> Unit,
    modifier: Modifier = Modifier,
    saveButtonText: String = "保存",
    playbookCount: Int = 0,
    canClearPlaybook: Boolean = false,
    onClearPlaybook: () -> Unit = {},
    onResolveSavedChannelKey: (String) -> String = { "" },
) {
    val g = LocalPlayfastGlass.current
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
    var fastReasoningEffort by remember(settings) { mutableStateOf(settings.fastReasoningEffort) }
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

    var virtualCursor by remember(settings) { mutableStateOf(settings.virtualCursor) }
    var routeCaptions by remember(settings) { mutableStateOf(settings.routeRepliesToCaptions) }
    var ttsEnabled by remember(settings) { mutableStateOf(settings.ttsEnabled) }
    var maxStepsValue by remember(settings) { mutableStateOf(settings.maxStepsPerTask) }
    var contextWindowKText by remember(settings) {
        mutableStateOf(((settings.contextMaxTokens + 512) / 1024).toString())
    }
    var remoteEscStop by remember(settings) { mutableStateOf(settings.remoteEscStop) }
    var validationError by remember { mutableStateOf("") }
    var localSavedTick by remember(settings) { mutableStateOf(false) }

    val activeCh = channels.firstOrNull { it.id == selectedChannelId } ?: channels.first()
    val updateActiveChannel: (AgentProviderChannelItem.() -> AgentProviderChannelItem) -> Unit = { mut ->
        channels = channels.map { if (it.id == activeCh.id) it.mut() else it }
    }

    val draftSettings = remember(
        channels,
        fastProviderId,
        fastModel,
        fastReasoningEffort,
        slowMode,
        slowProviderId,
        slowModel,
        slowReasoningEffort,
    ) {
        settings.copy(
            channels = channels,
            fastProviderId = fastProviderId,
            fastModel = fastModel,
            fastReasoningEffort = fastReasoningEffort,
            slowMode = slowMode,
            slowProviderId = slowProviderId,
            slowModel = slowModel,
            slowReasoningEffort = slowReasoningEffort,
        )
    }
    val fastPool: List<AgentModelPoolOption> = remember(draftSettings) { draftSettings.fastModelPool() }
    val slowPool: List<AgentModelPoolOption> = remember(draftSettings) { draftSettings.slowModelPool() }
    val activeFastChannel = channels.firstOrNull { it.id == fastProviderId } ?: activeCh
    val activeFastIsRealtime = activeFastChannel.isRealtime
    val fastProfile = remember(fastModel, activeFastChannel.dialect, activeFastChannel.thinkingFormat, activeFastChannel.baseUrl) {
        AgentSettingsLogic.inferModelThinkingProfile(
            model = fastModel,
            dialect = activeFastChannel.dialect,
            thinkingFormat = activeFastChannel.thinkingFormat,
            baseUrl = activeFastChannel.baseUrl,
        )
    }
    val activeSlowChannel = if (slowMode == "custom" && slowProviderId.isNotBlank()) {
        channels.firstOrNull { it.id == slowProviderId } ?: activeFastChannel
    } else {
        activeFastChannel
    }
    val effSlowModel = if (slowMode == "custom" && slowModel.isNotBlank()) slowModel else fastModel
    val slowProfile = remember(effSlowModel, activeSlowChannel.dialect, activeSlowChannel.thinkingFormat, activeSlowChannel.baseUrl) {
        AgentSettingsLogic.inferModelThinkingProfile(
            model = effSlowModel,
            dialect = activeSlowChannel.dialect,
            thinkingFormat = activeSlowChannel.thinkingFormat,
            baseUrl = activeSlowChannel.baseUrl,
        )
    }
    val highlightedFastEffort = remember(fastReasoningEffort, fastProfile) {
        AgentSettingsLogic.snapEffortToProfile(fastReasoningEffort, fastProfile, isSlowSlot = false)
    }
    val highlightedSlowEffort = remember(slowReasoningEffort, slowProfile) {
        AgentSettingsLogic.snapEffortToProfile(slowReasoningEffort, slowProfile, isSlowSlot = true)
    }

    val addPendingModelToActiveChannel = {
        val m = AgentSettingsLogic.cleanAsciiField(newModelInput)
        if (m.isNotEmpty() && m !in activeCh.models) {
            updateActiveChannel { copy(models = models + m) }
            if (fastModel.isBlank()) {
                fastProviderId = activeCh.id
                fastModel = m
            }
        }
        newModelInput = ""
    }

    Column(modifier = modifier.fillMaxWidth()) {
        // ───── 1. 模型渠道 (`SET.ai1(false)`)
        PfSectionTitle(title = "模型渠道", modifier = Modifier.padding(top = 0.dp))
        AiGlassCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 10.dp),
                verticalArrangement = Arrangement.spacedBy(13.dp),
            ) {
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    channels.forEach { ch ->
                        PfOptionPill(
                            label = ch.name.ifBlank { ch.id },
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
                    PfLinkButton(
                        text = "＋ 新增",
                        onClick = {
                            fetchJob?.cancel()
                            fetchJob = null
                            fetchingModels = false
                            val displayIdx = channels.size + 1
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
                        modifier = Modifier.padding(start = 4.dp, top = 6.dp),
                    )
                }

                Column {
                    PfFieldLabel(
                        label = "名称",
                        trailing = if (channels.size > 1) {
                            {
                                PfLinkButton(
                                    text = "删除",
                                    muted = true,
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
                                )
                            }
                        } else {
                            null
                        },
                    )
                    PfInput(
                        value = activeCh.name,
                        onValueChange = { nextName -> updateActiveChannel { copy(name = nextName) } },
                        placeholder = "默认渠道",
                        modifier = Modifier.fillMaxWidth(),
                    )
                }

                Column {
                    PfFieldLabel(label = "协议")
                    PfOptionPills(
                        items = listOf(
                            AgentSettingsLogic.DIALECT_HTTP_VLM to "OpenAI 补全",
                            AgentSettingsLogic.DIALECT_OPENAI_RESPONSES to "OpenAI Responses",
                            AgentSettingsLogic.DIALECT_ANTHROPIC_MESSAGES to "Anthropic",
                            AgentSettingsLogic.DIALECT_OPENAI_REALTIME to "OpenAI Realtime",
                            AgentSettingsLogic.DIALECT_GEMINI_LIVE to "Gemini Live",
                        ),
                        selected = activeCh.dialect,
                        onSelect = { id ->
                            val curModel = activeCh.models.firstOrNull().orEmpty()
                            val (nextUrl, nextModel) = AgentSettingsLogic.selectDialectPresets(activeCh.baseUrl, curModel, id)
                            updateActiveChannel {
                                val nextModels = if (models.isEmpty() && nextModel.isNotBlank()) listOf(nextModel) else models
                                val nextTf = if (id != AgentSettingsLogic.DIALECT_HTTP_VLM && thinkingFormat !in listOf("auto", "none")) {
                                    "auto"
                                } else {
                                    thinkingFormat
                                }
                                copy(dialect = id, thinkingFormat = nextTf, baseUrl = nextUrl, models = nextModels)
                            }
                        },
                    )
                }

                if (!activeCh.isRealtime) {
                    Column {
                        PfFieldLabel(label = "思考方言")
                        val tfOptions = if (activeCh.dialect == AgentSettingsLogic.DIALECT_HTTP_VLM) {
                            listOf(
                                "auto" to "自动",
                                "openai" to "OpenAI",
                                "deepseek" to "DeepSeek",
                                "qwen" to "千问",
                                "zai" to "智谱 GLM",
                                "volcengine" to "火山方舟",
                                "vllm" to "vLLM",
                                "none" to "不思考",
                            )
                        } else {
                            listOf(
                                "auto" to "自动",
                                "none" to "不思考",
                            )
                        }
                        PfOptionPills(
                            items = tfOptions,
                            selected = activeCh.thinkingFormat,
                            onSelect = { tfId -> updateActiveChannel { copy(thinkingFormat = tfId) } },
                        )
                    }
                }

                Column {
                    PfFieldLabel(label = "接口地址")
                    PfInput(
                        value = activeCh.baseUrl,
                        onValueChange = { nextUrl ->
                            updateActiveChannel { copy(baseUrl = nextUrl) }
                            validationError = ""
                        },
                        placeholder = if (!activeCh.isRealtime) "https://api.example.com/v1" else "wss://api.openai.com/v1/realtime",
                        tabularNums = true,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                        modifier = Modifier.fillMaxWidth(),
                    )
                }

                val draftKey = pendingPlainKeys[activeCh.id].orEmpty()
                val clearMarked = activeCh.id in pendingClearKeys
                val hasSavedChannelKey = activeCh.hasApiKey && !clearMarked

                Column {
                    PfFieldLabel(label = "API 密钥")
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        PfInput(
                            value = draftKey,
                            onValueChange = { typed ->
                                pendingPlainKeys = pendingPlainKeys + (activeCh.id to typed)
                                if (typed.isNotEmpty()) pendingClearKeys = pendingClearKeys - activeCh.id
                                validationError = ""
                            },
                            placeholder = if (hasSavedChannelKey) "已保存" else "API 密钥",
                            leadingIcon = PfIconName.KEY,
                            isPassword = true,
                            passwordVisible = showApiKey,
                            onTogglePasswordVisible = { showApiKey = !showApiKey },
                            modifier = Modifier.weight(1f),
                        )
                        PfGlassButton(
                            text = "清除",
                            size = PfButtonSize.SMALL,
                            enabled = hasSavedChannelKey || draftKey.isNotEmpty(),
                            onClick = {
                                if (activeCh.hasApiKey) {
                                    pendingClearKeys = pendingClearKeys + activeCh.id
                                }
                                pendingPlainKeys = pendingPlainKeys - activeCh.id
                            },
                            modifier = Modifier.height(46.dp),
                        )
                    }
                }

                Column {
                    PfFieldLabel(label = "模型")
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        PfInput(
                            value = newModelInput,
                            onValueChange = { newModelInput = it },
                            placeholder = "模型 ID",
                            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
                            keyboardActions = KeyboardActions(onDone = { addPendingModelToActiveChannel() }),
                            modifier = Modifier.weight(1f),
                        )
                        PfGlassButton(
                            text = "添加",
                            size = PfButtonSize.SMALL,
                            onClick = addPendingModelToActiveChannel,
                            modifier = Modifier.height(46.dp),
                        )
                        if (!activeCh.isRealtime) {
                            PfGlassButton(
                                text = if (fetchingModels) "拉取中…" else "拉取",
                                size = PfButtonSize.SMALL,
                                busy = fetchingModels,
                                enabled = !fetchingModels,
                                onClick = {
                                    val reqChannelId = activeCh.id
                                    val urlToUse = activeCh.baseUrl
                                    val dialectToUse = activeCh.dialect
                                    val draftKeySnapshot = draftKey
                                    val shouldResolveSaved = !clearMarked && draftKeySnapshot.isBlank()
                                    fetchJob?.cancel()
                                    fetchingModels = true
                                    fetchStatus = ""
                                    fetchOk = false
                                    fetchJob = scope.launch {
                                        val result = withContext(Dispatchers.IO) {
                                            val keyToUse = if (shouldResolveSaved) {
                                                onResolveSavedChannelKey(reqChannelId)
                                            } else {
                                                draftKeySnapshot
                                            }
                                            AgentSettingsLogic.fetchProviderModelsBlocking(urlToUse, keyToUse, dialectToUse)
                                        }
                                        if (selectedChannelId != reqChannelId) return@launch
                                        fetchingModels = false
                                        result.onSuccess { list ->
                                            fetchedModels = list
                                            fetchOk = true
                                            fetchStatus = "已拉取 ${list.size} 个模型"
                                        }.onFailure {
                                            fetchOk = false
                                            fetchStatus = "拉取失败，请检查接口地址和密钥"
                                        }
                                    }
                                },
                                modifier = Modifier.height(46.dp),
                            )
                        }
                    }

                    if (fetchStatus.isNotEmpty()) {
                        Text(
                            text = fetchStatus,
                            style = androidx.compose.ui.text.TextStyle(
                                color = if (fetchOk) g.ok else g.err,
                                fontSize = g.type.label,
                            ).tabular(),
                            modifier = Modifier.padding(start = 4.dp, top = 8.dp),
                        )
                    }

                    if (fetchedModels.isNotEmpty()) {
                        FlowRow(
                            modifier = Modifier.padding(top = 8.dp),
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                            verticalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            fetchedModels.take(40).forEach { mid ->
                                val enabledInCh = mid in activeCh.models
                                PfOptionPill(
                                    label = mid,
                                    selected = enabledInCh,
                                    onClick = {
                                        updateActiveChannel {
                                            val next = if (mid in models) models.filterNot { it == mid } else (models + mid)
                                            copy(models = next)
                                        }
                                        if (fastModel.isBlank() && !enabledInCh) {
                                            fastProviderId = activeCh.id
                                            fastModel = mid
                                        }
                                    },
                                )
                            }
                        }
                    }

                    if (activeCh.models.isNotEmpty()) {
                        FlowRow(
                            modifier = Modifier.padding(top = 10.dp),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            activeCh.models.forEach { mid ->
                                PfTagPill(
                                    text = mid,
                                    onRemove = {
                                        updateActiveChannel { copy(models = models.filterNot { it == mid }) }
                                    },
                                )
                            }
                        }
                    }
                }
            }
        }

        // ───── 2. 模型 (`SET.ai2(false)` — 执行模型 + 规划模型)
        PfSectionTitle(title = "模型")
        AiGlassCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 10.dp),
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    modifier = Modifier.padding(bottom = 8.dp),
                ) {
                    PfIcon(name = PfIconName.BOLT, tint = g.accent, size = 16.dp)
                    Text(
                        text = "执行模型",
                        color = g.ink,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.SemiBold,
                    )
                }

                if (fastPool.isEmpty()) {
                    Text(
                        text = "请先在上方添加模型",
                        color = g.faint,
                        fontSize = g.type.label,
                    )
                } else {
                    FlowRow(
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        fastPool.forEach { opt ->
                            PfOptionPill(
                                label = opt.label,
                                selected = fastProviderId == opt.providerId && fastModel == opt.model,
                                onClick = {
                                    fastProviderId = opt.providerId
                                    fastModel = opt.model
                                    val ch = channels.firstOrNull { it.id == opt.providerId }
                                    val nextProf = AgentSettingsLogic.inferModelThinkingProfile(
                                        model = opt.model,
                                        dialect = ch?.dialect ?: opt.dialect,
                                        thinkingFormat = ch?.thinkingFormat ?: opt.thinkingFormat,
                                        baseUrl = ch?.baseUrl.orEmpty(),
                                    )
                                    fastReasoningEffort = AgentSettingsLogic.snapEffortToProfile(fastReasoningEffort, nextProf, false)
                                    if (slowMode != "custom") {
                                        slowReasoningEffort = AgentSettingsLogic.snapEffortToProfile(slowReasoningEffort, nextProf, true)
                                    }
                                },
                            )
                        }
                    }
                }

                if (!activeFastIsRealtime && fastProfile.supportsThinking) {
                    Text(
                        text = "思考",
                        color = g.muted,
                        fontSize = g.type.label,
                        modifier = Modifier.padding(top = 12.dp, bottom = 8.dp),
                    )
                    val fastEffOptions = ALL_EFFORT_OPTIONS.filter { it.first in fastProfile.supportedEfforts }
                        .ifEmpty { ALL_EFFORT_OPTIONS }
                    PfOptionPills(
                        items = fastEffOptions,
                        selected = highlightedFastEffort,
                        onSelect = { fastReasoningEffort = it },
                    )
                }

                if (!activeFastIsRealtime) {
                    PfHairline(modifier = Modifier.padding(vertical = 16.dp))

                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        modifier = Modifier.padding(bottom = 8.dp),
                    ) {
                        PfIcon(name = PfIconName.BRAIN, tint = g.slowBrainTint, size = 16.dp)
                        Text(
                            text = "规划模型",
                            color = g.ink,
                            fontSize = g.type.rowTitle,
                            fontWeight = FontWeight.SemiBold,
                        )
                    }

                    FlowRow(
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        slowPool.forEach { opt ->
                            val picked = if (opt.mode == "follow_fast") {
                                slowMode != "custom"
                            } else {
                                slowMode == "custom" && slowProviderId == opt.providerId && slowModel == opt.model
                            }
                            PfOptionPill(
                                label = opt.label,
                                selected = picked,
                                onClick = {
                                    slowMode = opt.mode
                                    slowProviderId = opt.providerId
                                    slowModel = opt.model
                                    val targetCh = if (opt.mode == "custom" && opt.providerId.isNotBlank()) {
                                        channels.firstOrNull { it.id == opt.providerId } ?: activeFastChannel
                                    } else {
                                        activeFastChannel
                                    }
                                    val targetModel = if (opt.mode == "custom" && opt.model.isNotBlank()) opt.model else fastModel
                                    val nextSlowProf = AgentSettingsLogic.inferModelThinkingProfile(
                                        model = targetModel,
                                        dialect = targetCh.dialect,
                                        thinkingFormat = targetCh.thinkingFormat,
                                        baseUrl = targetCh.baseUrl,
                                    )
                                    slowReasoningEffort = AgentSettingsLogic.snapEffortToProfile(slowReasoningEffort, nextSlowProf, true)
                                },
                            )
                        }
                    }

                    if (slowProfile.supportsThinking) {
                        Text(
                            text = "思考",
                            color = g.muted,
                            fontSize = g.type.label,
                            modifier = Modifier.padding(top = 12.dp, bottom = 8.dp),
                        )
                        val slowEffOptions = ALL_EFFORT_OPTIONS.filter { it.first in slowProfile.supportedEfforts }
                            .ifEmpty { ALL_EFFORT_OPTIONS }
                        PfOptionPills(
                            items = slowEffOptions,
                            selected = highlightedSlowEffort,
                            onSelect = { slowReasoningEffort = it },
                        )
                    }
                }
            }
        }

        // ───── 3. 语音识别 (`SET.ai2(false)`)
        PfSectionTitle(title = "语音识别")
        AiGlassCard {
            AiRow(title = "识别方式") {
                PfSegmentedControl(
                    options = listOf("本地", "远程"),
                    selectedIndex = if (asrMode == AgentSettingsLogic.ASR_MODE_HTTP) 1 else 0,
                    minItemWidth = 60.dp,
                    onSelect = { idx ->
                        asrMode = if (idx == 1) AgentSettingsLogic.ASR_MODE_HTTP else AgentSettingsLogic.ASR_MODE_LOCAL
                        validationError = ""
                    },
                )
            }
            PfHairline()
            if (asrMode == AgentSettingsLogic.ASR_MODE_LOCAL) {
                AiBlockRow(title = "模型") {
                    PfOptionPills(
                        items = listOf(
                            "sensevoice-small" to "SenseVoice",
                            "paraformer-zh" to "Paraformer",
                            "whisper-small" to "Whisper",
                        ),
                        selected = asrProfile,
                        onSelect = { asrProfile = it },
                    )
                }
            } else {
                val hasSavedAsrKey = settings.hasAsrApiKey && !clearAsrApiKey
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 12.dp, bottom = 10.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    Column {
                        PfFieldLabel(label = "接口地址")
                        PfInput(
                            value = asrEndpoint,
                            onValueChange = {
                                asrEndpoint = it
                                validationError = ""
                            },
                            placeholder = "https://api.example.com/v1/audio",
                            tabularNums = true,
                            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                    Column {
                        PfFieldLabel(label = "模型")
                        PfInput(
                            value = asrModel,
                            onValueChange = { asrModel = it },
                            placeholder = "whisper-1",
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                    Column {
                        PfFieldLabel(label = "API 密钥")
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            PfInput(
                                value = asrApiKey,
                                onValueChange = {
                                    asrApiKey = it
                                    if (it.isNotEmpty()) clearAsrApiKey = false
                                    validationError = ""
                                },
                                placeholder = if (hasSavedAsrKey) "已保存" else "API 密钥",
                                leadingIcon = PfIconName.KEY,
                                isPassword = true,
                                passwordVisible = showAsrApiKey,
                                onTogglePasswordVisible = { showAsrApiKey = !showAsrApiKey },
                                modifier = Modifier.weight(1f),
                            )
                            if (hasSavedAsrKey || asrApiKey.isNotEmpty()) {
                                PfGlassButton(
                                    text = "清除",
                                    size = PfButtonSize.SMALL,
                                    onClick = {
                                        if (settings.hasAsrApiKey) clearAsrApiKey = true
                                        asrApiKey = ""
                                    },
                                    modifier = Modifier.height(46.dp),
                                )
                            }
                        }
                    }
                }
            }
        }

        // ───── 4. 行为 (`SET.ai2(false)`)
        PfSectionTitle(title = "行为")
        AiGlassCard {
            AiBlockRow(title = "上下文上限") {
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    val curK = contextWindowKText.trim().toIntOrNull()
                    val presetIdx = CONTEXT_PRESETS_K.indexOf(curK)
                    PfSegmentedControl(
                        options = listOf("64K", "128K", "200K", "256K"),
                        selectedIndex = presetIdx,
                        minItemWidth = 50.dp,
                        onSelect = { idx ->
                            contextWindowKText = CONTEXT_PRESETS_K[idx].toString()
                            validationError = ""
                        },
                    )
                    PfInput(
                        value = contextWindowKText,
                        onValueChange = {
                            contextWindowKText = it.filter(Char::isDigit).take(4)
                            validationError = ""
                        },
                        placeholder = "128",
                        tabularNums = true,
                        height = 36.dp,
                        cornerRadius = 12.dp,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                        modifier = Modifier.width(100.dp),
                    )
                }
            }
            PfHairline()
            AiBlockRow(title = "单次任务步数上限") {
                val stepIdx = MAX_STEPS_PRESETS.indexOf(maxStepsValue).let { if (it >= 0) it else 1 }
                PfSegmentedControl(
                    options = MAX_STEPS_PRESETS.map { it.toString() },
                    selectedIndex = stepIdx,
                    minItemWidth = 58.dp,
                    onSelect = { idx ->
                        maxStepsValue = MAX_STEPS_PRESETS[idx]
                        validationError = ""
                    },
                )
            }
            PfHairline()
            AiRow(title = "被控端 Esc 停止 AI") {
                PfSwitch(checked = remoteEscStop, onCheckedChange = { remoteEscStop = it })
            }
            PfHairline()
            AiRow(
                title = "经验手册",
                subtitle = "已记住 $playbookCount 条",
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    if (canClearPlaybook && playbookCount > 0) {
                        PfGlassButton(
                            text = "清空",
                            size = PfButtonSize.MINI,
                            onClick = onClearPlaybook,
                        )
                    }
                    PfSwitch(checked = playbookEnabled, onCheckedChange = { playbookEnabled = it })
                }
            }
            PfHairline()
            AiRow(title = "显示 AI 光标") {
                PfSwitch(checked = virtualCursor, onCheckedChange = { virtualCursor = it })
            }
            PfHairline()
            AiRow(title = "显示字幕") {
                PfSwitch(checked = routeCaptions, onCheckedChange = { routeCaptions = it })
            }
            PfHairline()
            AiRow(title = "朗读回复") {
                PfSwitch(checked = ttsEnabled, onCheckedChange = { ttsEnabled = it })
            }
        }

        // ───── 5. 底部悬浮保存栏 (`.glass.strong.savebar`)
        Spacer(Modifier.height(10.dp))
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .pfGlass(shape = RoundedCornerShape(g.radii.pill), strong = true)
                .padding(start = 20.dp, end = 14.dp, top = 12.dp, bottom = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Row(
                modifier = Modifier.weight(1f),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                when {
                    saving -> {
                        PfSpinner(size = 14.dp)
                        Text(
                            text = "正在保存…",
                            color = g.muted,
                            fontSize = g.type.meta,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    validationError.isNotEmpty() -> {
                        PfIcon(name = PfIconName.ALERT, tint = g.err, size = 14.dp)
                        Text(
                            text = validationError,
                            color = g.err,
                            fontSize = g.type.meta,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    saveNotice.isNotEmpty() && !saveNoticeOk -> {
                        PfIcon(name = PfIconName.ALERT, tint = g.err, size = 14.dp)
                        Text(
                            text = saveNotice,
                            color = g.err,
                            fontSize = g.type.meta,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    saveNoticeOk && (saveNotice.isNotEmpty() || localSavedTick || settings.isConfigured) -> {
                        PfIcon(name = PfIconName.CHECK, tint = g.ok, size = 14.dp)
                        Text(
                            text = "已保存",
                            color = g.ok,
                            fontSize = g.type.meta,
                            fontWeight = FontWeight.Medium,
                        )
                    }
                }
            }
            PfCtaButton(
                text = saveButtonText,
                size = PfButtonSize.SMALL,
                enabled = !saving,
                onClick = {
                    val contextK = contextWindowKText.trim().toIntOrNull()
                    if (contextK == null || contextK !in AgentSettingsLogic.MIN_CONTEXT_K..AgentSettingsLogic.MAX_CONTEXT_K) {
                        validationError = "上下文上限范围为 16–1024K"
                        return@PfCtaButton
                    }
                    val maxSteps = maxStepsValue.coerceIn(
                        AgentSettingsLogic.MIN_MAX_STEPS,
                        AgentSettingsLogic.MAX_MAX_STEPS,
                    )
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
                        validationError = "公网接口携带密钥时须使用 HTTPS"
                        return@PfCtaButton
                    }
                    val effAsrHasKey = !clearAsrApiKey && (asrApiKey.isNotBlank() || settings.hasAsrApiKey)
                    if (asrMode == AgentSettingsLogic.ASR_MODE_HTTP &&
                        AgentSettingsLogic.isInsecurePublicCleartextEndpoint(asrEndpoint, effAsrHasKey)
                    ) {
                        validationError = "公网语音接口携带密钥时须使用 HTTPS"
                        return@PfCtaButton
                    }

                    validationError = ""
                    localSavedTick = true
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
                            captureMaxEdge = settings.captureMaxEdge,
                            captureJpegQuality = settings.captureJpegQuality,
                            virtualCursor = virtualCursor,
                            routeRepliesToCaptions = routeCaptions,
                            ttsEnabled = ttsEnabled,
                            deviceTarget = settings.deviceTarget,
                            displayTarget = settings.displayTarget,
                            maxStepsPerTask = maxSteps,
                            contextMaxTokens = AgentSettingsLogic.clampContextMaxTokens(contextK * 1024),
                            remoteEscStop = remoteEscStop,
                            channels = finalChannels,
                            channelPlainKeys = pendingPlainKeys,
                            channelClearKeys = pendingClearKeys + deletedChannelIds,
                            fastProviderId = fastProviderId,
                            fastModel = effFastModel,
                            fastReasoningEffort = highlightedFastEffort,
                            slowMode = slowMode,
                            slowProviderId = slowProviderId,
                            slowModel = slowModel,
                            slowReasoningEffort = highlightedSlowEffort,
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
            )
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
    PfModalDialog(
        title = "AI 助手",
        onDismiss = onDismiss,
        centered = true,
        maxWidth = 520.dp,
        actions = {
            PfGlassButton(
                text = "关闭",
                size = PfButtonSize.SMALL,
                onClick = onDismiss,
            )
        },
    ) {
        Spacer(Modifier.height(10.dp))
        AgentSettingsForm(
            settings = settings,
            saveNotice = saveNotice,
            saveNoticeOk = saveNoticeOk,
            saving = saving,
            onSave = onSave,
            playbookCount = playbookCount,
            canClearPlaybook = true,
            onClearPlaybook = onClearPlaybook,
            onResolveSavedChannelKey = onResolveSavedChannelKey,
        )
    }
}

@Composable
private fun AiGlassCard(
    content: @Composable ColumnScope.() -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .pfGlass(shape = RoundedCornerShape(g.radii.card), strong = false)
            .padding(horizontal = 16.dp, vertical = 4.dp),
        content = content,
    )
}

@Composable
private fun AiRow(
    title: String,
    subtitle: String = "",
    trailing: @Composable () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 13.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = title,
                color = g.ink,
                fontSize = g.type.rowTitle,
                fontWeight = FontWeight.SemiBold,
            )
            if (subtitle.isNotEmpty()) {
                Text(
                    text = subtitle,
                    style = androidx.compose.ui.text.TextStyle(
                        color = g.muted,
                        fontSize = g.type.label,
                    ).tabular(),
                    modifier = Modifier.padding(top = 2.dp),
                )
            }
        }
        trailing()
    }
}

@Composable
private fun AiBlockRow(
    title: String,
    content: @Composable () -> Unit,
) {
    val g = LocalPlayfastGlass.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 13.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(
            text = title,
            color = g.ink,
            fontSize = g.type.rowTitle,
            fontWeight = FontWeight.SemiBold,
        )
        content()
    }
}
