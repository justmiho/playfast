package com.playfast.android.data

import android.content.Context
import com.playfast.android.nativebridge.PlayfastClientNative
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL

data class AgentProviderChannelItem(
    val id: String = "ch_default",
    val name: String = "默认渠道",
    val dialect: String = "deepseek", // deepseek | openai_responses | anthropic_messages | openai_realtime | gemini_live
    val thinkingFormat: String = "auto", // auto | openai | deepseek | qwen | zai | volcengine | vllm | none
    val baseUrl: String = "",
    val models: List<String> = emptyList(),
    val encryptedApiKey: String = "",
    val enabled: Boolean = true,
) {
    val hasApiKey: Boolean get() = encryptedApiKey.isNotEmpty()
    val isRealtime: Boolean get() = dialect == "openai_realtime" || dialect == "gemini_live"
}

data class AgentModelThinkingProfile(
    val resolvedProtocol: String = "deepseek",
    val resolvedFormat: String = "openai",
    val supportsThinking: Boolean = true,
    val supportsDisable: Boolean = true,
    val minEnabledEffort: String = "low",
    val supportedEfforts: List<String> = listOf("disabled", "default", "minimal", "low", "medium", "high", "max"),
)

data class AgentModelPoolOption(
    val key: String,
    val mode: String = "custom",
    val providerId: String,
    val providerName: String,
    val dialect: String,
    val thinkingFormat: String = "auto",
    val badge: String,
    val model: String,
    val label: String,
    val isRealtime: Boolean,
)

data class AgentSettings(
    val dialect: String = "deepseek", // deepseek | openai_responses | anthropic_messages | openai_realtime | gemini_live
    val url: String = "",
    val model: String = "",
    val encryptedApiKey: String = "",
    val channels: List<AgentProviderChannelItem> = emptyList(),
    val fastProviderId: String = "",
    val fastModel: String = "",
    val fastReasoningEffort: String = "disabled", // disabled | default | minimal | low | medium | high | max
    val slowMode: String = "follow_fast", // follow_fast | custom
    val slowProviderId: String = "",
    val slowModel: String = "",
    val slowReasoningEffort: String = "low", // disabled | default | minimal | low | medium | high | max
    val playbookEnabled: Boolean = true,
    val asrMode: String = "local", // local | http
    val asrProfile: String = "sensevoice-small", // sensevoice-small | paraformer-zh | whisper-small
    val asrEndpoint: String = "",
    val asrModel: String = "",
    val encryptedAsrApiKey: String = "",
    val captureMaxEdge: Int = 1280,
    val captureJpegQuality: Int = 58,
    val deviceTarget: String = "windows", // windows | android
    val displayTarget: String = "auto",
    val virtualCursor: Boolean = true,
    val routeRepliesToCaptions: Boolean = true,
    val ttsEnabled: Boolean = false,
    val maxStepsPerTask: Int = 160,
    val contextMaxTokens: Int = AgentSettingsLogic.DEFAULT_CONTEXT_TOKENS,
    val clickHoverMs: Int = 30,
    val clickHoldMs: Int = 45,
    val remoteEscStop: Boolean = false,
) {
    val hasApiKey: Boolean
        get() = encryptedApiKey.isNotEmpty() || channels.any { it.id == fastProviderId && it.hasApiKey }
    val hasAsrApiKey: Boolean get() = encryptedAsrApiKey.isNotEmpty()
    val fastIsRealtime: Boolean get() = dialect == "openai_realtime" || dialect == "gemini_live"
    val isConfigured: Boolean
        get() = hasApiKey || url.isNotBlank() || channels.any { it.enabled && (it.hasApiKey || it.baseUrl.isNotBlank()) }

    fun fastModelPool(): List<AgentModelPoolOption> = buildList {
        val multiChannel = channels.count { it.enabled } > 1
        for (ch in channels) {
            if (!ch.enabled) continue
            val badge = when (ch.dialect) {
                "openai_realtime" -> "Realtime"
                "gemini_live" -> "Live"
                "openai_responses" -> "Responses"
                "anthropic_messages" -> "Anthropic"
                else -> "VLM"
            }
            val modelsList = if (ch.models.isEmpty() && ch.isRealtime) {
                val pm = if (ch.dialect == "gemini_live") "gemini-2.0-flash-live-001" else "gpt-4o-realtime-preview"
                listOf(pm)
            } else {
                ch.models
            }
            for (m in modelsList) {
                if (m.isBlank()) continue
                add(
                    AgentModelPoolOption(
                        key = "${ch.id}/$m",
                        mode = "custom",
                        providerId = ch.id,
                        providerName = ch.name,
                        dialect = ch.dialect,
                        thinkingFormat = ch.thinkingFormat,
                        badge = badge,
                        model = m,
                        label = if (multiChannel) "${ch.name} / $m" else m,
                        isRealtime = ch.isRealtime,
                    ),
                )
            }
        }
    }

    fun slowModelPool(): List<AgentModelPoolOption> = buildList {
        val multiChannel = channels.count { it.enabled && !it.isRealtime } > 1
        add(
            AgentModelPoolOption(
                key = "follow_fast",
                mode = "follow_fast",
                providerId = "",
                providerName = "",
                dialect = "deepseek",
                thinkingFormat = "auto",
                badge = "VLM",
                model = "",
                label = "同执行模型",
                isRealtime = false,
            ),
        )
        for (ch in channels) {
            if (!ch.enabled || ch.isRealtime) continue
            val badge = when (ch.dialect) {
                "openai_responses" -> "Responses"
                "anthropic_messages" -> "Anthropic"
                else -> "VLM"
            }
            for (m in ch.models) {
                if (m.isBlank()) continue
                add(
                    AgentModelPoolOption(
                        key = "${ch.id}/$m",
                        mode = "custom",
                        providerId = ch.id,
                        providerName = ch.name,
                        dialect = ch.dialect,
                        thinkingFormat = ch.thinkingFormat,
                        badge = badge,
                        model = m,
                        label = if (multiChannel) "${ch.name} / $m" else m,
                        isRealtime = false,
                    ),
                )
            }
        }
    }
}

data class NormalizedBrainResolution(
    val settings: AgentSettings,
    val fastEncryptedApiKey: String,
    val fastIsRealtime: Boolean,
    val slowEnabled: Boolean,
    val slowEncryptedApiKey: String,
    val slowInheritKey: Boolean,
)

/**
 * Thin Kotlin wrapper backed by C++20 playfast::client_common (via PlayfastClientNative JNI).
 * API keys stay encrypted in Android Keystore and are wiped from temporary byte arrays after hydration.
 */
object AgentSettingsLogic {
    const val DIALECT_HTTP_VLM = "deepseek"
    const val DIALECT_OPENAI_RESPONSES = "openai_responses"
    const val DIALECT_ANTHROPIC_MESSAGES = "anthropic_messages"
    const val DIALECT_OPENAI_REALTIME = "openai_realtime"
    const val DIALECT_GEMINI_LIVE = "gemini_live"

    const val ASR_MODE_LOCAL = "local"
    const val ASR_MODE_HTTP = "http"

    const val MIN_CAPTURE_EDGE = 640
    const val MAX_CAPTURE_EDGE = 3840
    const val MIN_JPEG_QUALITY = 30
    const val MAX_JPEG_QUALITY = 95

    const val MIN_MAX_STEPS = 10
    const val MAX_MAX_STEPS = 1000
    const val MIN_CONTEXT_TOKENS = 16384
    const val MAX_CONTEXT_TOKENS = 1048576
    const val DEFAULT_CONTEXT_TOKENS = 131072
    const val MIN_CONTEXT_K = 16
    const val MAX_CONTEXT_K = 1024
    const val MIN_CLICK_MS = 0
    const val MAX_CLICK_MS = 300

    fun clampContextMaxTokens(tokens: Int): Int =
        PlayfastClientNative.clampContextMaxTokens(tokens)

    fun normalizeDialect(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeDialect(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun normalizeThinkingFormat(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeThinkingFormat(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun normalizeFastReasoningEffort(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeFastReasoningEffort(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun normalizeSlowReasoningEffort(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeSlowReasoningEffort(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun inferModelThinkingProfile(
        model: String,
        dialect: String = DIALECT_HTTP_VLM,
        thinkingFormat: String = "auto",
        baseUrl: String = "",
    ): AgentModelThinkingProfile {
        val raw = PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.inferModelThinkingProfileJson(
                PlayfastClientNative.utf8Bytes(model),
                PlayfastClientNative.utf8Bytes(dialect),
                PlayfastClientNative.utf8Bytes(thinkingFormat),
                PlayfastClientNative.utf8Bytes(baseUrl),
            ),
        )
        val o = runCatching { JSONObject(raw) }.getOrNull() ?: return AgentModelThinkingProfile()
        val arr = o.optJSONArray("supportedEfforts") ?: JSONArray()
        val effs = List(arr.length()) { arr.optString(it) }.filter { it.isNotEmpty() }
        return AgentModelThinkingProfile(
            resolvedProtocol = o.optString("resolvedProtocol", dialect),
            resolvedFormat = o.optString("resolvedFormat", "openai"),
            supportsThinking = o.optBoolean("supportsThinking", true),
            supportsDisable = o.optBoolean("supportsDisable", true),
            minEnabledEffort = o.optString("minEnabledEffort", "low"),
            supportedEfforts = effs,
        )
    }

    fun snapEffortToProfile(
        effort: String,
        profile: AgentModelThinkingProfile,
        isSlowSlot: Boolean = false,
    ): String {
        val supportedJson = org.json.JSONArray(profile.supportedEfforts).toString()
        return PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.snapEffortToProfile(
                effort = PlayfastClientNative.utf8Bytes(effort),
                supportsThinking = profile.supportsThinking,
                minEnabledEffort = PlayfastClientNative.utf8Bytes(profile.minEnabledEffort.ifEmpty { "low" }),
                supportedEffortsJson = PlayfastClientNative.utf8Bytes(supportedJson),
                isSlowSlot = isSlowSlot,
            ),
        )
    }

    fun buildOpenAiModelsUrl(baseUrl: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.buildOpenAiModelsUrl(PlayfastClientNative.utf8Bytes(baseUrl)),
        )

    fun isInsecurePublicCleartextEndpoint(endpointUrl: String, hasApiKey: Boolean): Boolean =
        PlayfastClientNative.isInsecurePublicCleartextEndpoint(
            PlayfastClientNative.utf8Bytes(endpointUrl),
            hasApiKey,
        )

    fun parseOpenAiModelsResponse(bodyJson: String): List<String> {
        val raw = PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.parseOpenAiModelsResponseJson(PlayfastClientNative.utf8Bytes(bodyJson)),
        )
        val arr = runCatching { JSONArray(raw) }.getOrNull() ?: return emptyList()
        return List(arr.length()) { arr.optString(it) }.filter { it.isNotEmpty() }
    }

    fun normalizeAsrMode(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeAsrMode(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun normalizeAsrProfile(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeAsrProfile(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun cleanAsciiField(raw: String): String {
        val bytes = PlayfastClientNative.utf8Bytes(raw)
        return try {
            val out = PlayfastClientNative.cleanAsciiField(bytes)
            val str = PlayfastClientNative.fromUtf8Bytes(out)
            out.fill(0)
            str
        } finally {
            bytes.fill(0)
        }
    }

    fun selectDialectPresets(
        currentUrl: String,
        currentModel: String,
        nextDialect: String,
    ): Pair<String, String> {
        val pair = PlayfastClientNative.selectDialectPresets(
            PlayfastClientNative.utf8Bytes(currentUrl),
            PlayfastClientNative.utf8Bytes(currentModel),
            PlayfastClientNative.utf8Bytes(nextDialect),
        )
        return PlayfastClientNative.fromUtf8Bytes(pair[0]) to PlayfastClientNative.fromUtf8Bytes(pair[1])
    }

    fun channelsToJsonArray(channels: List<AgentProviderChannelItem>): JSONArray {
        val arr = JSONArray()
        for (ch in channels) {
            val mArr = JSONArray()
            ch.models.forEach { mArr.put(it) }
            arr.put(
                JSONObject()
                    .put("id", ch.id)
                    .put("name", ch.name)
                    .put("dialect", ch.dialect)
                    .put("thinkingFormat", ch.thinkingFormat)
                    .put("baseUrl", ch.baseUrl)
                    .put("models", mArr)
                    .put("encryptedApiKey", ch.encryptedApiKey)
                    .put("enabled", ch.enabled),
            )
        }
        return arr
    }

    fun channelsFromJsonArray(arr: JSONArray?): List<AgentProviderChannelItem> {
        if (arr == null) return emptyList()
        return buildList {
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                val mArr = o.optJSONArray("models") ?: JSONArray()
                val models = List(mArr.length()) { mArr.optString(it) }.filter { it.isNotEmpty() }
                add(
                    AgentProviderChannelItem(
                        id = o.optString("id", "ch_${i + 1}"),
                        name = o.optString("name", "默认渠道"),
                        dialect = o.optString("dialect", DIALECT_HTTP_VLM),
                        thinkingFormat = o.optString("thinkingFormat", "auto"),
                        baseUrl = o.optString("baseUrl"),
                        models = models,
                        encryptedApiKey = o.optString("encryptedApiKey"),
                        enabled = o.optBoolean("enabled", true),
                    ),
                )
            }
        }
    }

    fun normalizeAndResolve(raw: AgentSettings): NormalizedBrainResolution {
        val env = JSONObject()
            .put("dialect", raw.dialect)
            .put("url", raw.url)
            .put("model", raw.model)
            .put("legacyEncryptedApiKey", raw.encryptedApiKey)
            .put("channels", channelsToJsonArray(raw.channels))
            .put("fastProviderId", raw.fastProviderId)
            .put("fastModel", raw.fastModel)
            .put("fastReasoningEffort", raw.fastReasoningEffort)
            .put("slowMode", raw.slowMode)
            .put("slowProviderId", raw.slowProviderId)
            .put("slowModel", raw.slowModel)
            .put("slowReasoningEffort", raw.slowReasoningEffort)
            .put("playbookEnabled", raw.playbookEnabled)
            .put("contextMaxTokens", raw.contextMaxTokens)
        val outJson = PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeAgentSettingsJson(PlayfastClientNative.utf8Bytes(env.toString())),
        )
        val o = JSONObject(outJson)
        val normChannels = channelsFromJsonArray(o.optJSONArray("channels"))
        val fastEnc = o.optString("fastEncryptedApiKey")
        val normalized = raw.copy(
            dialect = o.optString("dialect", raw.dialect),
            url = o.optString("url", raw.url),
            model = o.optString("model", raw.model),
            encryptedApiKey = fastEnc,
            channels = normChannels,
            fastProviderId = o.optString("fastProviderId"),
            fastModel = o.optString("fastModel"),
            fastReasoningEffort = o.optString("fastReasoningEffort", "disabled"),
            slowMode = o.optString("slowMode", "follow_fast"),
            slowProviderId = o.optString("slowProviderId"),
            slowModel = o.optString("slowModel"),
            slowReasoningEffort = o.optString("slowReasoningEffort", "low"),
            playbookEnabled = o.optBoolean("playbookEnabled", true),
            contextMaxTokens = clampContextMaxTokens(o.optInt("contextMaxTokens", raw.contextMaxTokens)),
        )
        return NormalizedBrainResolution(
            settings = normalized,
            fastEncryptedApiKey = fastEnc,
            fastIsRealtime = o.optBoolean("fastIsRealtime", false),
            slowEnabled = o.optBoolean("slowEnabled", false),
            slowEncryptedApiKey = o.optString("slowEncryptedApiKey"),
            slowInheritKey = o.optBoolean("slowInheritKey", true),
        )
    }

    fun buildRemoteConfigPayload(
        settings: AgentSettings,
        plainApiKey: String,
        plainAsrApiKey: String,
        includeSecrets: Boolean = true,
        plainSlowApiKey: String = "",
    ): JSONObject {
        val fastKeyBytes = PlayfastClientNative.utf8Bytes(plainApiKey)
        val slowKeyBytes = PlayfastClientNative.utf8Bytes(plainSlowApiKey)
        val asrKeyBytes = PlayfastClientNative.utf8Bytes(plainAsrApiKey)
        val chJsonBytes = PlayfastClientNative.utf8Bytes(channelsToJsonArray(settings.channels).toString())
        return try {
            val out = PlayfastClientNative.buildRemoteConfigPayloadV4Json(
                dialect = PlayfastClientNative.utf8Bytes(settings.dialect),
                url = PlayfastClientNative.utf8Bytes(settings.url),
                model = PlayfastClientNative.utf8Bytes(settings.model),
                channelsJson = chJsonBytes,
                fastProviderId = PlayfastClientNative.utf8Bytes(settings.fastProviderId),
                fastModel = PlayfastClientNative.utf8Bytes(settings.fastModel),
                fastReasoningEffort = PlayfastClientNative.utf8Bytes(settings.fastReasoningEffort),
                slowMode = PlayfastClientNative.utf8Bytes(settings.slowMode),
                slowProviderId = PlayfastClientNative.utf8Bytes(settings.slowProviderId),
                slowModel = PlayfastClientNative.utf8Bytes(settings.slowModel),
                slowReasoningEffort = PlayfastClientNative.utf8Bytes(settings.slowReasoningEffort),
                playbookEnabled = settings.playbookEnabled,
                plainFastApiKey = fastKeyBytes,
                plainSlowApiKey = slowKeyBytes,
                asrMode = PlayfastClientNative.utf8Bytes(settings.asrMode),
                asrProfile = PlayfastClientNative.utf8Bytes(settings.asrProfile),
                asrEndpoint = PlayfastClientNative.utf8Bytes(settings.asrEndpoint),
                asrModel = PlayfastClientNative.utf8Bytes(settings.asrModel),
                plainAsrApiKey = asrKeyBytes,
                captureMaxEdge = settings.captureMaxEdge,
                captureJpegQuality = settings.captureJpegQuality,
                deviceTarget = PlayfastClientNative.utf8Bytes(settings.deviceTarget),
                displayTarget = PlayfastClientNative.utf8Bytes(settings.displayTarget),
                virtualCursor = settings.virtualCursor,
                routeRepliesToCaptions = settings.routeRepliesToCaptions,
                ttsEnabled = settings.ttsEnabled,
                maxStepsPerTask = settings.maxStepsPerTask,
                contextMaxTokens = settings.contextMaxTokens,
                clickHoverMs = settings.clickHoverMs,
                clickHoldMs = settings.clickHoldMs,
                remoteEscStop = settings.remoteEscStop,
                includeSecrets = includeSecrets,
            )
            val str = PlayfastClientNative.fromUtf8Bytes(out)
            out.fill(0)
            JSONObject(str)
        } finally {
            fastKeyBytes.fill(0)
            slowKeyBytes.fill(0)
            asrKeyBytes.fill(0)
        }
    }

    internal const val MAX_MODELS_RESPONSE_BYTES = 2 * 1024 * 1024

    internal fun isGoogleApiHost(urlStr: String): Boolean {
        val host = runCatching { URL(urlStr).host.lowercase() }.getOrDefault("")
        return host == "googleapis.com" || host.endsWith(".googleapis.com") || "generativelanguage" in host
    }

    internal fun isAnthropicApiHost(urlStr: String): Boolean {
        val host = runCatching { URL(urlStr).host.lowercase() }.getOrDefault("")
        return host == "anthropic.com" || host.endsWith(".anthropic.com")
    }

    internal fun readStreamBoundedUtf8(stream: InputStream, maxBytes: Int = MAX_MODELS_RESPONSE_BYTES): String {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(8192)
        var total = 0
        while (true) {
            val n = stream.read(buf)
            if (n <= 0) break
            total += n
            if (total > maxBytes) {
                error("模型列表响应体超过 ${maxBytes / (1024 * 1024)} MB 上限")
            }
            out.write(buf, 0, n)
        }
        return out.toString(Charsets.UTF_8.name())
    }

    fun fetchProviderModelsBlocking(
        baseUrl: String,
        plainApiKey: String,
        dialect: String = DIALECT_HTTP_VLM,
    ): Result<List<String>> = runCatching {
        val cleanKey = cleanAsciiField(plainApiKey)
        require(!isInsecurePublicCleartextEndpoint(baseUrl, cleanKey.isNotEmpty())) {
            "安全拦截：公网接口携带 API 密钥时须使用 HTTPS（仅本机或局域网支持明文 HTTP）"
        }
        val modelsUrl = buildOpenAiModelsUrl(baseUrl)
        require(modelsUrl.isNotEmpty()) { "请先填写有效的 HTTP(S) 接口地址" }
        val wantAnthropicAuth =
            normalizeDialect(dialect) == DIALECT_ANTHROPIC_MESSAGES || isAnthropicApiHost(modelsUrl)
        val conn = (URL(modelsUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"
            connectTimeout = 8000
            readTimeout = 12000
            setRequestProperty("Accept", "application/json")
            if (cleanKey.isNotEmpty()) {
                setRequestProperty("Authorization", "Bearer $cleanKey")
                if (isGoogleApiHost(modelsUrl)) {
                    setRequestProperty("x-goog-api-key", cleanKey)
                }
                if (wantAnthropicAuth) {
                    setRequestProperty("x-api-key", cleanKey)
                    setRequestProperty("anthropic-version", "2023-06-01")
                }
            }
        }
        try {
            val code = conn.responseCode
            if (code !in 200..299) {
                error("拉取失败 (HTTP $code)")
            }
            val declaredLen = conn.contentLengthLong
            if (declaredLen > MAX_MODELS_RESPONSE_BYTES.toLong()) {
                error("模型列表响应体超过 ${MAX_MODELS_RESPONSE_BYTES / (1024 * 1024)} MB 上限")
            }
            val body = conn.inputStream?.use { readStreamBoundedUtf8(it, MAX_MODELS_RESPONSE_BYTES) }.orEmpty()
            val models = parseOpenAiModelsResponse(body)
            require(models.isNotEmpty()) { "接口返回为空，请手动添加模型 ID" }
            models
        } finally {
            conn.disconnect()
        }
    }
}

class AgentSettingsRepository(context: Context) {
    private val prefs = context.getSharedPreferences("playfast_agent_prefs", Context.MODE_PRIVATE)

    fun load(): AgentSettings {
        val rawChannels = runCatching {
            JSONArray(prefs.getString("channels_json", "[]") ?: "[]")
        }.getOrNull()
        val raw = AgentSettings(
            dialect = AgentSettingsLogic.normalizeDialect(prefs.getString("dialect", AgentSettingsLogic.DIALECT_HTTP_VLM) ?: ""),
            url = AgentSettingsLogic.cleanAsciiField(prefs.getString("url", "") ?: ""),
            model = AgentSettingsLogic.cleanAsciiField(prefs.getString("model", "") ?: ""),
            encryptedApiKey = prefs.getString("api_key_enc", "") ?: "",
            channels = AgentSettingsLogic.channelsFromJsonArray(rawChannels),
            fastProviderId = prefs.getString("fast_provider_id", "") ?: "",
            fastModel = AgentSettingsLogic.cleanAsciiField(prefs.getString("fast_model", "") ?: ""),
            fastReasoningEffort = AgentSettingsLogic.normalizeFastReasoningEffort(
                prefs.getString("fast_reasoning_effort", "disabled") ?: "disabled",
            ),
            slowMode = prefs.getString("slow_mode", "follow_fast") ?: "follow_fast",
            slowProviderId = prefs.getString("slow_provider_id", "") ?: "",
            slowModel = AgentSettingsLogic.cleanAsciiField(prefs.getString("slow_model", "") ?: ""),
            slowReasoningEffort = AgentSettingsLogic.normalizeSlowReasoningEffort(
                prefs.getString("slow_reasoning_effort", "low") ?: "low",
            ),
            playbookEnabled = prefs.getBoolean("playbook_enabled", true),
            asrMode = AgentSettingsLogic.normalizeAsrMode(prefs.getString("asr_mode", AgentSettingsLogic.ASR_MODE_LOCAL) ?: ""),
            asrProfile = AgentSettingsLogic.normalizeAsrProfile(prefs.getString("asr_profile", "sensevoice-small") ?: ""),
            asrEndpoint = AgentSettingsLogic.cleanAsciiField(prefs.getString("asr_endpoint", "") ?: ""),
            asrModel = AgentSettingsLogic.cleanAsciiField(prefs.getString("asr_model", "") ?: ""),
            encryptedAsrApiKey = prefs.getString("asr_api_key_enc", "") ?: "",
            captureMaxEdge = prefs.getInt("capture_max_edge", 1280)
                .coerceIn(AgentSettingsLogic.MIN_CAPTURE_EDGE, AgentSettingsLogic.MAX_CAPTURE_EDGE),
            captureJpegQuality = prefs.getInt("capture_jpeg_quality", 58)
                .coerceIn(AgentSettingsLogic.MIN_JPEG_QUALITY, AgentSettingsLogic.MAX_JPEG_QUALITY),
            deviceTarget = if (prefs.getString("device_target", "windows") == "android") "android" else "windows",
            displayTarget = (prefs.getString("display_target", "auto") ?: "auto").trim().ifEmpty { "auto" },
            virtualCursor = prefs.getBoolean("virtual_cursor", true),
            routeRepliesToCaptions = prefs.getBoolean("route_replies_to_captions", true),
            ttsEnabled = prefs.getBoolean("tts_enabled", false),
            maxStepsPerTask = prefs.getInt("max_steps_per_task", 160)
                .coerceIn(AgentSettingsLogic.MIN_MAX_STEPS, AgentSettingsLogic.MAX_MAX_STEPS),
            contextMaxTokens = AgentSettingsLogic.clampContextMaxTokens(
                prefs.getInt("context_max_tokens", AgentSettingsLogic.DEFAULT_CONTEXT_TOKENS),
            ),
            clickHoverMs = prefs.getInt("click_hover_ms", 30)
                .coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
            clickHoldMs = prefs.getInt("click_hold_ms", 45)
                .coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
            remoteEscStop = prefs.getBoolean("remote_esc_stop", false),
        )
        return AgentSettingsLogic.normalizeAndResolve(raw).settings
    }

    fun decryptChannelApiKey(channelId: String): String {
        val snap = load()
        val enc = snap.channels.firstOrNull { it.id == channelId }?.encryptedApiKey.orEmpty()
            .ifEmpty { if (channelId.isEmpty()) snap.encryptedApiKey else "" }
        return if (enc.isNotEmpty()) KeystoreCrypto.decrypt(enc) else ""
    }

    fun save(
        dialect: String,
        url: String,
        model: String,
        plainApiKey: String,
        clearApiKey: Boolean,
        asrMode: String,
        asrProfile: String,
        asrEndpoint: String,
        asrModel: String,
        plainAsrApiKey: String,
        clearAsrApiKey: Boolean,
        captureMaxEdge: Int,
        captureJpegQuality: Int,
        virtualCursor: Boolean,
        routeRepliesToCaptions: Boolean,
        ttsEnabled: Boolean,
        deviceTarget: String = "windows",
        displayTarget: String = "auto",
        maxStepsPerTask: Int = load().maxStepsPerTask,
        contextMaxTokens: Int = load().contextMaxTokens,
        clickHoverMs: Int = load().clickHoverMs,
        clickHoldMs: Int = load().clickHoldMs,
        remoteEscStop: Boolean = load().remoteEscStop,
        channels: List<AgentProviderChannelItem>? = null,
        channelPlainKeys: Map<String, String> = emptyMap(),
        channelClearKeys: Set<String> = emptySet(),
        fastProviderId: String? = null,
        fastModel: String? = null,
        fastReasoningEffort: String? = null,
        slowMode: String? = null,
        slowProviderId: String? = null,
        slowModel: String? = null,
        slowReasoningEffort: String? = null,
        playbookEnabled: Boolean? = null,
    ): AgentSettings {
        val current = load()
        val existingById = current.channels.associateBy { it.id }

        val updatedChannels = if (channels != null) {
            channels.map { draft ->
                val cleanNewKey = AgentSettingsLogic.cleanAsciiField(channelPlainKeys[draft.id].orEmpty())
                val enc = when {
                    draft.id in channelClearKeys -> ""
                    cleanNewKey.isNotEmpty() -> KeystoreCrypto.encrypt(cleanNewKey)
                    draft.encryptedApiKey.isNotEmpty() -> draft.encryptedApiKey
                    else -> existingById[draft.id]?.encryptedApiKey.orEmpty()
                }
                draft.copy(encryptedApiKey = enc)
            }
        } else {
            current.channels
        }

        val cleanKey = AgentSettingsLogic.cleanAsciiField(plainApiKey)
        val encKey = when {
            clearApiKey -> ""
            cleanKey.isNotEmpty() -> KeystoreCrypto.encrypt(cleanKey)
            else -> current.encryptedApiKey
        }
        val cleanAsrKey = AgentSettingsLogic.cleanAsciiField(plainAsrApiKey)
        val encAsrKey = when {
            clearAsrApiKey -> ""
            cleanAsrKey.isNotEmpty() -> KeystoreCrypto.encrypt(cleanAsrKey)
            else -> current.encryptedAsrApiKey
        }

        val candidate = current.copy(
            dialect = AgentSettingsLogic.normalizeDialect(dialect),
            url = AgentSettingsLogic.cleanAsciiField(url),
            model = AgentSettingsLogic.cleanAsciiField(model),
            encryptedApiKey = encKey,
            channels = updatedChannels,
            fastProviderId = fastProviderId ?: current.fastProviderId,
            fastModel = fastModel ?: current.fastModel,
            fastReasoningEffort = fastReasoningEffort ?: current.fastReasoningEffort,
            slowMode = slowMode ?: current.slowMode,
            slowProviderId = slowProviderId ?: current.slowProviderId,
            slowModel = slowModel ?: current.slowModel,
            slowReasoningEffort = slowReasoningEffort ?: current.slowReasoningEffort,
            playbookEnabled = playbookEnabled ?: current.playbookEnabled,
            contextMaxTokens = AgentSettingsLogic.clampContextMaxTokens(contextMaxTokens),
        )
        val resolved = AgentSettingsLogic.normalizeAndResolve(candidate).settings

        prefs.edit()
            .putString("dialect", resolved.dialect)
            .putString("url", resolved.url)
            .putString("model", resolved.model)
            .putString("api_key_enc", resolved.encryptedApiKey)
            .putString("channels_json", AgentSettingsLogic.channelsToJsonArray(resolved.channels).toString())
            .putString("fast_provider_id", resolved.fastProviderId)
            .putString("fast_model", resolved.fastModel)
            .putString("fast_reasoning_effort", resolved.fastReasoningEffort)
            .putString("slow_mode", resolved.slowMode)
            .putString("slow_provider_id", resolved.slowProviderId)
            .putString("slow_model", resolved.slowModel)
            .putString("slow_reasoning_effort", resolved.slowReasoningEffort)
            .putBoolean("playbook_enabled", resolved.playbookEnabled)
            .putString("asr_mode", AgentSettingsLogic.normalizeAsrMode(asrMode))
            .putString("asr_profile", AgentSettingsLogic.normalizeAsrProfile(asrProfile))
            .putString("asr_endpoint", AgentSettingsLogic.cleanAsciiField(asrEndpoint))
            .putString("asr_model", AgentSettingsLogic.cleanAsciiField(asrModel))
            .putString("asr_api_key_enc", encAsrKey)
            .putInt(
                "capture_max_edge",
                captureMaxEdge.coerceIn(AgentSettingsLogic.MIN_CAPTURE_EDGE, AgentSettingsLogic.MAX_CAPTURE_EDGE),
            )
            .putInt(
                "capture_jpeg_quality",
                captureJpegQuality.coerceIn(AgentSettingsLogic.MIN_JPEG_QUALITY, AgentSettingsLogic.MAX_JPEG_QUALITY),
            )
            .putBoolean("virtual_cursor", virtualCursor)
            .putBoolean("route_replies_to_captions", routeRepliesToCaptions)
            .putBoolean("tts_enabled", ttsEnabled)
            .putString("device_target", if (deviceTarget == "android") "android" else "windows")
            .putString("display_target", displayTarget.trim().ifEmpty { "auto" })
            .putInt(
                "max_steps_per_task",
                maxStepsPerTask.coerceIn(AgentSettingsLogic.MIN_MAX_STEPS, AgentSettingsLogic.MAX_MAX_STEPS),
            )
            .putInt(
                "context_max_tokens",
                AgentSettingsLogic.clampContextMaxTokens(contextMaxTokens),
            )
            .putInt(
                "click_hover_ms",
                clickHoverMs.coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
            )
            .putInt(
                "click_hold_ms",
                clickHoldMs.coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
            )
            .putBoolean("remote_esc_stop", remoteEscStop)
            .apply()
        return load()
    }

    fun updateQuickToggle(
        virtualCursor: Boolean? = null,
        routeRepliesToCaptions: Boolean? = null,
        ttsEnabled: Boolean? = null,
        displayTarget: String? = null,
        playbookEnabled: Boolean? = null,
    ): AgentSettings {
        val editor = prefs.edit()
        if (virtualCursor != null) editor.putBoolean("virtual_cursor", virtualCursor)
        if (routeRepliesToCaptions != null) editor.putBoolean("route_replies_to_captions", routeRepliesToCaptions)
        if (ttsEnabled != null) editor.putBoolean("tts_enabled", ttsEnabled)
        if (displayTarget != null) editor.putString("display_target", displayTarget.trim().ifEmpty { "auto" })
        if (playbookEnabled != null) editor.putBoolean("playbook_enabled", playbookEnabled)
        editor.apply()
        return load()
    }

    fun buildHydratedPayload(snapshot: AgentSettings = load()): JSONObject {
        val res = AgentSettingsLogic.normalizeAndResolve(snapshot)
        val plainFastKey = if (res.fastEncryptedApiKey.isNotEmpty()) {
            KeystoreCrypto.decrypt(res.fastEncryptedApiKey)
        } else {
            ""
        }
        val plainSlowKey = if (res.slowEnabled && !res.slowInheritKey && res.slowEncryptedApiKey.isNotEmpty()) {
            KeystoreCrypto.decrypt(res.slowEncryptedApiKey)
        } else {
            ""
        }
        val plainAsrKey = if (snapshot.hasAsrApiKey) KeystoreCrypto.decrypt(snapshot.encryptedAsrApiKey) else ""
        return AgentSettingsLogic.buildRemoteConfigPayload(
            settings = res.settings,
            plainApiKey = plainFastKey,
            plainSlowApiKey = plainSlowKey,
            plainAsrApiKey = plainAsrKey,
            includeSecrets = true,
        )
    }
}
