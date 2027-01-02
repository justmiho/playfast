package com.playfast.android.ui.agent

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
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
import com.playfast.android.ui.components.PfIconButton
import com.playfast.android.ui.components.PfIconName
import com.playfast.android.ui.components.PfInput
import com.playfast.android.ui.components.PfLinkButton
import com.playfast.android.ui.components.PfModalDialog
import com.playfast.android.ui.components.PfSectionTitle
import com.playfast.android.ui.components.PfSegmentedControl
import com.playfast.android.ui.components.PfSelect
import com.playfast.android.ui.components.PfSemanticKind
import com.playfast.android.ui.components.PfSwitch
import com.playfast.android.ui.components.PfTagPill
import com.playfast.android.ui.components.pfGlass
import com.playfast.android.ui.components.pfInset
import com.playfast.android.ui.theme.LocalPlayfastGlass
import com.playfast.android.ui.theme.PfControlRuleTokens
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

/**
 * 顶栏「保存」按钮与未保存离开拦截控制器（docs/design-system.md §3.2）。
 */
@Stable
class AgentSettingsFormController {
    var isDirty: Boolean by mutableStateOf(false)
        internal set
    var validationError: String by mutableStateOf("")
        internal set
    var savedTick: Boolean by mutableStateOf(false)
        internal set
    internal var saveAction: (() -> Boolean)? = null

    fun triggerSave(): Boolean = saveAction?.invoke() ?: false
}

@Composable
fun rememberAgentSettingsFormController(): AgentSettingsFormController =
    remember { AgentSettingsFormController() }

/**
 * 1:1 复刻原型 `D.aiUnsaved` 未保存修改离开确认弹窗（放弃修改 / 取消 / 保存）。
 */
@Composable
fun UnsavedAiChangesDialog(
    centered: Boolean = false,
    saving: Boolean = false,
    onDiscard: () -> Unit,
    onCancel: () -> Unit,
    onSaveAndLeave: () -> Unit,
) {
    PfModalDialog(
        title = "有未保存的修改",
        subtitle = "离开后当前修改将丢失。",
        onDismiss = onCancel,
        dismissEnabled = !saving,
        centered = centered,
        actions = {
            PfGlassButton(
                text = "放弃修改",
                size = PfButtonSize.SMALL,
                danger = true,
                enabled = !saving,
                onClick = onDiscard,
            )
            PfGlassButton(
                text = "取消",
                size = PfButtonSize.SMALL,
                enabled = !saving,
                onClick = onCancel,
            )
            PfCtaButton(
                text = "保存",
                size = PfButtonSize.SMALL,
                busy = saving,
                enabled = !saving,
                onClick = onSaveAndLeave,
            )
        },
    )
}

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

private fun buildBaselineChannels(settings: AgentSettings): List<AgentProviderChannelItem> =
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
    }

/**
 * 1:1 复刻 playfast_c_full_prototype.html `SET.ai1` + `SET.ai2`（v2 规范）：
 * - 废除底部 `.savebar`，统一由顶栏右侧「保存」按钮控制（无变化置灰、有修改高亮）；
 * - >= 4 项与动态列表全部采用 `PfSelect` 液态玻璃下拉框；
 * - 模型拉取候选采用固定最大高度内凹滚动列表，完整显示长模型 ID 与勾选框；
 * - 语音识别「识别方式」严格单行对齐，下方字段复用统一 `.fld` 间距。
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
    controller: AgentSettingsFormController? = null,
    playbookCount: Int = 0,
    canClearPlaybook: Boolean = false,
    onClearPlaybook: () -> Unit = {},
    onResolveSavedChannelKey: (String) -> String = { "" },
) {
    val g = LocalPlayfastGlass.current
    val scope = rememberCoroutineScope()

    val baselineChannels = remember(settings) { buildBaselineChannels(settings) }
    val baselineFastProviderId = remember(settings, baselineChannels) {
        settings.fastProviderId.ifEmpty { baselineChannels.firstOrNull()?.id ?: "ch_default" }
    }
    val baselineFastModel = remember(settings) { settings.fastModel.ifEmpty { settings.model } }
    val baselineContextKText = remember(settings) { ((settings.contextMaxTokens + 512) / 1024).toString() }

    var channels by remember(settings) { mutableStateOf(baselineChannels) }
    var selectedChannelId by remember(settings) { mutableStateOf(baselineFastProviderId) }
    var pendingPlainKeys by remember(settings) { mutableStateOf<Map<String, String>>(emptyMap()) }
    var pendingClearKeys by remember(settings) { mutableStateOf<Set<String>>(emptySet()) }
    var deletedChannelIds by remember(settings) { mutableStateOf<Set<String>>(emptySet()) }
    var showApiKey by remember { mutableStateOf(false) }
    var newModelInput by remember(settings) { mutableStateOf("") }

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

    var fastProviderId by remember(settings) { mutableStateOf(baselineFastProviderId) }
    var fastModel by remember(settings) { mutableStateOf(baselineFastModel) }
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
    var contextWindowKText by remember(settings) { mutableStateOf(baselineContextKText) }
    var remoteEscStop by remember(settings) { mutableStateOf(settings.remoteEscStop) }
    var validationError by remember(settings) { mutableStateOf("") }
    var localSavedTick by remember(settings) { mutableStateOf(false) }

    val activeCh = channels.firstOrNull { it.id == selectedChannelId } ?: channels.first()
    val updateActiveChannel: (AgentProviderChannelItem.() -> AgentProviderChannelItem) -> Unit = { mut ->
        channels = channels.map { if (it.id == activeCh.id) it.mut() else it }
        localSavedTick = false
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

    val isDirty = remember(
        channels,
        baselineChannels,
        pendingPlainKeys,
        pendingClearKeys,
        deletedChannelIds,
        newModelInput,
        fastProviderId,
        baselineFastProviderId,
        fastModel,
        baselineFastModel,
        fastReasoningEffort,
        slowMode,
        slowProviderId,
        slowModel,
        slowReasoningEffort,
        playbookEnabled,
        asrMode,
        asrProfile,
        asrEndpoint,
        asrModel,
        asrApiKey,
        clearAsrApiKey,
        virtualCursor,
        routeCaptions,
        ttsEnabled,
        maxStepsValue,
        contextWindowKText,
        baselineContextKText,
        remoteEscStop,
        settings,
    ) {
        channels != baselineChannels ||
            pendingPlainKeys.values.any { it.isNotBlank() } ||
            pendingClearKeys.isNotEmpty() ||
            deletedChannelIds.isNotEmpty() ||
            AgentSettingsLogic.cleanAsciiField(newModelInput).isNotEmpty() ||
            fastProviderId != baselineFastProviderId ||
            fastModel != baselineFastModel ||
            fastReasoningEffort != settings.fastReasoningEffort ||
            slowMode != settings.slowMode ||
            (slowMode == "custom" && (slowProviderId != settings.slowProviderId || slowModel != settings.slowModel)) ||
            slowReasoningEffort != settings.slowReasoningEffort ||
            playbookEnabled != settings.playbookEnabled ||
            asrMode != settings.asrMode ||
            asrProfile != settings.asrProfile ||
            asrEndpoint != settings.asrEndpoint ||
            asrModel != settings.asrModel ||
            asrApiKey.isNotBlank() ||
            clearAsrApiKey ||
            virtualCursor != settings.virtualCursor ||
            routeCaptions != settings.routeRepliesToCaptions ||
            ttsEnabled != settings.ttsEnabled ||
            maxStepsValue != settings.maxStepsPerTask ||
            contextWindowKText.trim() != baselineContextKText ||
            remoteEscStop != settings.remoteEscStop
    }

    val performSave: () -> Boolean = saveBlock@{
        val contextK = contextWindowKText.trim().toIntOrNull()
        if (contextK == null || contextK !in AgentSettingsLogic.MIN_CONTEXT_K..AgentSettingsLogic.MAX_CONTEXT_K) {
            validationError = "上下文上限范围为 16–1024K"
            return@saveBlock false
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
            return@saveBlock false
        }
        val effAsrHasKey = !clearAsrApiKey && (asrApiKey.isNotBlank() || settings.hasAsrApiKey)
        if (asrMode == AgentSettingsLogic.ASR_MODE_HTTP &&
            AgentSettingsLogic.isInsecurePublicCleartextEndpoint(asrEndpoint, effAsrHasKey)
        ) {
            validationError = "公网语音接口携带密钥时须使用 HTTPS"
            return@saveBlock false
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
        true
    }

    SideEffect {
        if (controller != null) {
            controller.isDirty = isDirty
            controller.validationError = validationError
            controller.savedTick = localSavedTick && !isDirty
            controller.saveAction = performSave
        }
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
        // 顶栏校验/保存错误提示横幅（仅在存在校验或远端保存错误时展示）
        val activeError = validationError.ifEmpty { if (!saveNoticeOk) saveNotice else "" }
        if (activeError.isNotEmpty()) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(bottom = 10.dp)
                    .clip(RoundedCornerShape(g.radii.banner))
                    .background(g.err.copy(alpha = 0.12f))
                    .border(1.dp, g.err.copy(alpha = 0.30f), RoundedCornerShape(g.radii.banner))
                    .padding(horizontal = 12.dp, vertical = 9.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                PfIcon(name = PfIconName.ALERT, tint = g.err, size = 15.dp)
                Text(
                    text = activeError,
                    color = g.err,
                    fontSize = g.type.label,
                    fontWeight = FontWeight.Medium,
                    modifier = Modifier.weight(1f),
                )
            }
        }

        // ───── 1. 模型渠道 (`SET.ai1(false)`)
        PfSectionTitle(title = "模型渠道", modifier = Modifier.padding(top = 0.dp))
        AiGlassCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 10.dp),
                verticalArrangement = Arrangement.spacedBy(13.dp),
            ) {
                // 渠道选择：PfSelect 下拉框 + 新建/删除操作
                Column {
                    PfFieldLabel(
                        label = "当前渠道",
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(12.dp),
                            ) {
                                if (channels.size > 1) {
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
                                PfLinkButton(
                                    text = "+ 新建",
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
                                        localSavedTick = false
                                    },
                                )
                            }
                        },
                    )
                    PfSelect(
                        items = channels.map { ch -> ch.id to ch.name.ifBlank { ch.id } },
                        selected = activeCh.id,
                        onSelect = { nextId ->
                            if (selectedChannelId != nextId) {
                                fetchJob?.cancel()
                                fetchJob = null
                                fetchingModels = false
                                selectedChannelId = nextId
                                fetchedModels = emptyList()
                                fetchStatus = ""
                            }
                        },
                    )
                }

                Column {
                    PfFieldLabel(label = "名称")
                    PfInput(
                        value = activeCh.name,
                        onValueChange = { nextName -> updateActiveChannel { copy(name = nextName) } },
                        placeholder = "默认渠道",
                        modifier = Modifier.fillMaxWidth(),
                    )
                }

                Column {
                    PfFieldLabel(label = "协议")
                    PfSelect(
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
                        if (tfOptions.size >= PfControlRuleTokens.SelectMinOptions) {
                            PfSelect(
                                items = tfOptions,
                                selected = activeCh.thinkingFormat,
                                onSelect = { tfId -> updateActiveChannel { copy(thinkingFormat = tfId) } },
                            )
                        } else {
                            val tfIdx = tfOptions.indexOfFirst { it.first == activeCh.thinkingFormat }.coerceAtLeast(0)
                            PfSegmentedControl(
                                options = tfOptions.map { it.second },
                                selectedIndex = tfIdx,
                                minItemWidth = 64.dp,
                                onSelect = { idx ->
                                    updateActiveChannel { copy(thinkingFormat = tfOptions[idx].first) }
                                },
                            )
                        }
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
                                localSavedTick = false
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
                                localSavedTick = false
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
                            onValueChange = {
                                newModelInput = it
                                localSavedTick = false
                            },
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

                    if (fetchStatus.isNotEmpty() && fetchedModels.isEmpty()) {
                        Text(
                            text = fetchStatus,
                            style = TextStyle(
                                color = if (fetchOk) g.ok else g.err,
                                fontSize = g.type.label,
                            ).tabular(),
                            modifier = Modifier.padding(start = 4.dp, top = 8.dp),
                        )
                    }

                    // 1:1 复刻原型 `.fetch-box` + `.fetch-list`（内凹纵向滚动列表，完整显示长模型 ID 与勾选态）
                    if (fetchedModels.isNotEmpty()) {
                        val fetchBoxShape = RoundedCornerShape(g.radii.input)
                        val itemShape = RoundedCornerShape(g.radii.badgeSm)
                        val checkShape = RoundedCornerShape(5.dp)
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(top = 10.dp)
                                .pfInset(shape = fetchBoxShape)
                                .padding(8.dp),
                        ) {
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(start = 6.dp, end = 6.dp, top = 2.dp, bottom = 7.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.SpaceBetween,
                            ) {
                                Text(
                                    text = fetchStatus.ifEmpty { "已拉取 ${fetchedModels.size} 个模型" },
                                    style = TextStyle(
                                        color = g.muted,
                                        fontSize = g.type.label,
                                    ).tabular(),
                                )
                                PfLinkButton(
                                    text = "收起",
                                    muted = true,
                                    onClick = {
                                        fetchedModels = emptyList()
                                        fetchStatus = ""
                                    },
                                )
                            }
                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .heightIn(max = PfControlRuleTokens.FetchModelListMaxHeight)
                                    .verticalScroll(rememberScrollState()),
                                verticalArrangement = Arrangement.spacedBy(3.dp),
                            ) {
                                fetchedModels.forEach { mid ->
                                    val enabledInCh = mid in activeCh.models
                                    Row(
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .clip(itemShape)
                                            .background(
                                                if (enabledInCh) g.accent.copy(alpha = 0.14f) else Color.Transparent,
                                            )
                                            .clickable {
                                                updateActiveChannel {
                                                    val next = if (mid in models) {
                                                        models.filterNot { it == mid }
                                                    } else {
                                                        models + mid
                                                    }
                                                    copy(models = next)
                                                }
                                                if (fastModel.isBlank() && !enabledInCh) {
                                                    fastProviderId = activeCh.id
                                                    fastModel = mid
                                                }
                                            }
                                            .padding(horizontal = 10.dp, vertical = 8.dp),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                                    ) {
                                        Box(
                                            modifier = Modifier
                                                .size(17.dp)
                                                .clip(checkShape)
                                                .background(if (enabledInCh) g.accent else g.field)
                                                .then(
                                                    if (enabledInCh) {
                                                        Modifier
                                                    } else {
                                                        Modifier.border(1.dp, g.hair, checkShape)
                                                    },
                                                ),
                                            contentAlignment = Alignment.Center,
                                        ) {
                                            if (enabledInCh) {
                                                PfIcon(
                                                    name = PfIconName.CHECK,
                                                    tint = g.onAccent,
                                                    size = 11.dp,
                                                )
                                            }
                                        }
                                        Text(
                                            text = mid,
                                            color = if (enabledInCh) g.accent else g.ink,
                                            fontSize = g.type.meta,
                                            fontWeight = if (enabledInCh) FontWeight.SemiBold else FontWeight.Medium,
                                            fontFamily = FontFamily.Monospace,
                                            modifier = Modifier.weight(1f),
                                        )
                                    }
                                }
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

        // ───── 2. 模型 (`SET.ai2(false)` — 执行模型 + 规划模型，全部走 PfSelect)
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
                    val selectedFastKey = fastPool.firstOrNull {
                        it.providerId == fastProviderId && it.model == fastModel
                    }?.key ?: fastPool.first().key
                    PfSelect(
                        items = fastPool.map { it.key to it.label },
                        selected = selectedFastKey,
                        onSelect = { pickedKey ->
                            val opt = fastPool.firstOrNull { it.key == pickedKey } ?: return@PfSelect
                            fastProviderId = opt.providerId
                            fastModel = opt.model
                            localSavedTick = false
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

                if (!activeFastIsRealtime && fastProfile.supportsThinking) {
                    Text(
                        text = "思考强度",
                        color = g.muted,
                        fontSize = g.type.label,
                        modifier = Modifier.padding(top = 12.dp, bottom = 8.dp),
                    )
                    val fastEffOptions = ALL_EFFORT_OPTIONS.filter { it.first in fastProfile.supportedEfforts }
                        .ifEmpty { ALL_EFFORT_OPTIONS }
                    PfSelect(
                        items = fastEffOptions,
                        selected = highlightedFastEffort,
                        onSelect = {
                            fastReasoningEffort = it
                            localSavedTick = false
                        },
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

                    val selectedSlowKey = if (slowMode != "custom") {
                        slowPool.firstOrNull { it.mode == "follow_fast" }?.key ?: "follow_fast"
                    } else {
                        slowPool.firstOrNull {
                            it.mode == "custom" && it.providerId == slowProviderId && it.model == slowModel
                        }?.key ?: (slowPool.firstOrNull()?.key ?: "follow_fast")
                    }
                    PfSelect(
                        items = slowPool.map { opt ->
                            val cleanLabel = if (opt.mode == "follow_fast") "同执行模型" else opt.label
                            opt.key to cleanLabel
                        },
                        selected = selectedSlowKey,
                        onSelect = { pickedKey ->
                            val opt = slowPool.firstOrNull { it.key == pickedKey } ?: return@PfSelect
                            slowMode = opt.mode
                            slowProviderId = opt.providerId
                            slowModel = opt.model
                            localSavedTick = false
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

                    if (slowProfile.supportsThinking) {
                        Text(
                            text = "思考强度",
                            color = g.muted,
                            fontSize = g.type.label,
                            modifier = Modifier.padding(top = 12.dp, bottom = 8.dp),
                        )
                        val slowEffOptions = ALL_EFFORT_OPTIONS.filter { it.first in slowProfile.supportedEfforts }
                            .ifEmpty { ALL_EFFORT_OPTIONS }
                        PfSelect(
                            items = slowEffOptions,
                            selected = highlightedSlowEffort,
                            onSelect = {
                                slowReasoningEffort = it
                                localSavedTick = false
                            },
                        )
                    }
                }
            }
        }

        // ───── 3. 语音识别 (`SET.ai2(false)` — 修正单行对齐与统一 .fld 间距)
        PfSectionTitle(title = "语音识别")
        AiGlassCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 10.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Text(
                        text = "识别方式",
                        color = g.ink,
                        fontSize = g.type.rowTitle,
                        fontWeight = FontWeight.SemiBold,
                    )
                    PfSegmentedControl(
                        options = listOf("本地", "远程"),
                        selectedIndex = if (asrMode == AgentSettingsLogic.ASR_MODE_HTTP) 1 else 0,
                        minItemWidth = 62.dp,
                        onSelect = { idx ->
                            asrMode = if (idx == 1) AgentSettingsLogic.ASR_MODE_HTTP else AgentSettingsLogic.ASR_MODE_LOCAL
                            validationError = ""
                            localSavedTick = false
                        },
                    )
                }
                PfHairline()
                if (asrMode == AgentSettingsLogic.ASR_MODE_LOCAL) {
                    Column {
                        PfFieldLabel(label = "模型")
                        PfSelect(
                            items = listOf(
                                "sensevoice-small" to "SenseVoice Small",
                                "paraformer-zh" to "Paraformer 中文",
                                "whisper-small" to "Whisper Small",
                                "whisper-base" to "Whisper Base",
                            ),
                            selected = asrProfile,
                            onSelect = {
                                asrProfile = it
                                localSavedTick = false
                            },
                        )
                    }
                } else {
                    val hasSavedAsrKey = settings.hasAsrApiKey && !clearAsrApiKey
                    Column(
                        modifier = Modifier.fillMaxWidth(),
                        verticalArrangement = Arrangement.spacedBy(13.dp),
                    ) {
                        Column {
                            PfFieldLabel(label = "接口地址")
                            PfInput(
                                value = asrEndpoint,
                                onValueChange = {
                                    asrEndpoint = it
                                    validationError = ""
                                    localSavedTick = false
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
                                onValueChange = {
                                    asrModel = it
                                    localSavedTick = false
                                },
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
                                        localSavedTick = false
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
                                            localSavedTick = false
                                        },
                                        modifier = Modifier.height(46.dp),
                                    )
                                }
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
                            localSavedTick = false
                        },
                    )
                    PfInput(
                        value = contextWindowKText,
                        onValueChange = {
                            contextWindowKText = it.filter(Char::isDigit).take(4)
                            validationError = ""
                            localSavedTick = false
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
                        localSavedTick = false
                    },
                )
            }
            PfHairline()
            AiRow(title = "被控端 Esc 停止 AI") {
                PfSwitch(
                    checked = remoteEscStop,
                    onCheckedChange = {
                        remoteEscStop = it
                        localSavedTick = false
                    },
                )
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
                    PfSwitch(
                        checked = playbookEnabled,
                        onCheckedChange = {
                            playbookEnabled = it
                            localSavedTick = false
                        },
                    )
                }
            }
            PfHairline()
            AiRow(title = "显示 AI 光标") {
                PfSwitch(
                    checked = virtualCursor,
                    onCheckedChange = {
                        virtualCursor = it
                        localSavedTick = false
                    },
                )
            }
            PfHairline()
            AiRow(title = "显示字幕") {
                PfSwitch(
                    checked = routeCaptions,
                    onCheckedChange = {
                        routeCaptions = it
                        localSavedTick = false
                    },
                )
            }
            PfHairline()
            AiRow(title = "朗读回复") {
                PfSwitch(
                    checked = ttsEnabled,
                    onCheckedChange = {
                        ttsEnabled = it
                        localSavedTick = false
                    },
                )
            }
        }
    }
}

/**
 * 会话内唤起的 AI 助手设置模态面板（同样遵循顶栏平级靠右 Dirty 保存 + 未保存关闭拦截）。
 */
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
    val g = LocalPlayfastGlass.current
    val controller = rememberAgentSettingsFormController()
    var confirmUnsaved by remember { mutableStateOf(false) }
    val requestDismiss = {
        if (controller.isDirty && !saving) {
            confirmUnsaved = true
        } else if (!saving) {
            onDismiss()
        }
    }
    BackHandler(onBack = requestDismiss)

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(g.scrim)
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                onClick = requestDismiss,
            )
            .navigationBarsPadding()
            .imePadding(),
        contentAlignment = Alignment.Center,
    ) {
        Column(
            modifier = Modifier
                .padding(horizontal = 16.dp, vertical = 12.dp)
                .widthIn(max = 540.dp)
                .fillMaxWidth()
                .heightIn(max = 360.dp)
                .pfGlass(shape = RoundedCornerShape(g.radii.dialog), strong = true)
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    onClick = {},
                )
                .padding(horizontal = 20.dp, vertical = 16.dp),
        ) {
            // 顶栏：AI 助手标题 + 右侧平级保存按钮 + 关闭图标
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(bottom = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Text(
                    text = "AI 助手",
                    color = g.ink,
                    fontSize = g.type.dialogTitle,
                    fontWeight = FontWeight.Bold,
                )
                if (!controller.isDirty && (controller.savedTick || (saveNoticeOk && saveNotice.isNotEmpty()))) {
                    Text(
                        text = "已保存",
                        color = g.ok,
                        fontSize = g.type.label,
                        fontWeight = FontWeight.SemiBold,
                    )
                }
                Spacer(Modifier.weight(1f))
                PfCtaButton(
                    text = if (saving) "保存中…" else "保存",
                    size = PfButtonSize.SMALL,
                    busy = saving,
                    enabled = controller.isDirty && !saving,
                    onClick = { controller.triggerSave() },
                )
                PfIconButton(
                    icon = PfIconName.X,
                    onClick = requestDismiss,
                    buttonSize = 34.dp,
                    iconSize = 17.dp,
                    contentDescription = "关闭",
                )
            }

            Column(
                modifier = Modifier
                    .weight(1f)
                    .verticalScroll(rememberScrollState()),
            ) {
                AgentSettingsForm(
                    settings = settings,
                    saveNotice = saveNotice,
                    saveNoticeOk = saveNoticeOk,
                    saving = saving,
                    onSave = onSave,
                    controller = controller,
                    playbookCount = playbookCount,
                    canClearPlaybook = true,
                    onClearPlaybook = onClearPlaybook,
                    onResolveSavedChannelKey = onResolveSavedChannelKey,
                )
            }
        }

        if (confirmUnsaved) {
            UnsavedAiChangesDialog(
                centered = true,
                saving = saving,
                onDiscard = {
                    confirmUnsaved = false
                    onDismiss()
                },
                onCancel = { confirmUnsaved = false },
                onSaveAndLeave = {
                    if (controller.triggerSave()) {
                        confirmUnsaved = false
                        onDismiss()
                    } else {
                        confirmUnsaved = false
                    }
                },
            )
        }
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
                    style = TextStyle(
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
    content: @Composable ColumnScope.() -> Unit,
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
