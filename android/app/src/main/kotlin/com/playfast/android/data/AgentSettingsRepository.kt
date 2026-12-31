package com.playfast.android.data

import android.content.Context
import com.playfast.android.nativebridge.PlayfastClientNative
import org.json.JSONObject

data class AgentSettings(
    val dialect: String = "deepseek", // deepseek | openai_realtime | gemini_live
    val url: String = "",
    val model: String = "",
    val encryptedApiKey: String = "",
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
    val clickHoverMs: Int = 30,
    val clickHoldMs: Int = 45,
    val remoteEscStop: Boolean = false,
) {
    val hasApiKey: Boolean get() = encryptedApiKey.isNotEmpty()
    val hasAsrApiKey: Boolean get() = encryptedAsrApiKey.isNotEmpty()
    val isConfigured: Boolean get() = hasApiKey || url.isNotBlank()
}

/**
 * Thin Kotlin wrapper backed by C++20 playfast::client_common (via PlayfastClientNative JNI).
 * API keys stay encrypted in Android Keystore and are wiped from temporary byte arrays after hydration.
 */
object AgentSettingsLogic {
    const val DIALECT_HTTP_VLM = "deepseek"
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
    const val MIN_CLICK_MS = 0
    const val MAX_CLICK_MS = 300

    fun normalizeDialect(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeDialect(PlayfastClientNative.utf8Bytes(raw)),
        )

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

    fun buildRemoteConfigPayload(
        settings: AgentSettings,
        plainApiKey: String,
        plainAsrApiKey: String,
        includeSecrets: Boolean = true,
    ): JSONObject {
        val keyBytes = PlayfastClientNative.utf8Bytes(plainApiKey)
        val asrKeyBytes = PlayfastClientNative.utf8Bytes(plainAsrApiKey)
        return try {
            val out = PlayfastClientNative.buildRemoteConfigPayloadJson(
                dialect = PlayfastClientNative.utf8Bytes(settings.dialect),
                url = PlayfastClientNative.utf8Bytes(settings.url),
                model = PlayfastClientNative.utf8Bytes(settings.model),
                plainApiKey = keyBytes,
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
                clickHoverMs = settings.clickHoverMs,
                clickHoldMs = settings.clickHoldMs,
                remoteEscStop = settings.remoteEscStop,
                includeSecrets = includeSecrets,
            )
            val str = PlayfastClientNative.fromUtf8Bytes(out)
            out.fill(0)
            JSONObject(str)
        } finally {
            keyBytes.fill(0)
            asrKeyBytes.fill(0)
        }
    }
}

class AgentSettingsRepository(context: Context) {
    private val prefs = context.getSharedPreferences("playfast_agent_prefs", Context.MODE_PRIVATE)

    fun load(): AgentSettings = AgentSettings(
        dialect = AgentSettingsLogic.normalizeDialect(prefs.getString("dialect", AgentSettingsLogic.DIALECT_HTTP_VLM) ?: ""),
        url = AgentSettingsLogic.cleanAsciiField(prefs.getString("url", "") ?: ""),
        model = AgentSettingsLogic.cleanAsciiField(prefs.getString("model", "") ?: ""),
        encryptedApiKey = prefs.getString("api_key_enc", "") ?: "",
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
        clickHoverMs = prefs.getInt("click_hover_ms", 30)
            .coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
        clickHoldMs = prefs.getInt("click_hold_ms", 45)
            .coerceIn(AgentSettingsLogic.MIN_CLICK_MS, AgentSettingsLogic.MAX_CLICK_MS),
        remoteEscStop = prefs.getBoolean("remote_esc_stop", false),
    )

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
        clickHoverMs: Int = load().clickHoverMs,
        clickHoldMs: Int = load().clickHoldMs,
        remoteEscStop: Boolean = load().remoteEscStop,
    ): AgentSettings {
        val current = load()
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

        prefs.edit()
            .putString("dialect", AgentSettingsLogic.normalizeDialect(dialect))
            .putString("url", AgentSettingsLogic.cleanAsciiField(url))
            .putString("model", AgentSettingsLogic.cleanAsciiField(model))
            .putString("api_key_enc", encKey)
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
    ): AgentSettings {
        val editor = prefs.edit()
        if (virtualCursor != null) editor.putBoolean("virtual_cursor", virtualCursor)
        if (routeRepliesToCaptions != null) editor.putBoolean("route_replies_to_captions", routeRepliesToCaptions)
        if (ttsEnabled != null) editor.putBoolean("tts_enabled", ttsEnabled)
        if (displayTarget != null) editor.putString("display_target", displayTarget.trim().ifEmpty { "auto" })
        editor.apply()
        return load()
    }

    fun buildHydratedPayload(snapshot: AgentSettings = load()): JSONObject {
        val plainKey = if (snapshot.hasApiKey) KeystoreCrypto.decrypt(snapshot.encryptedApiKey) else ""
        val plainAsrKey = if (snapshot.hasAsrApiKey) KeystoreCrypto.decrypt(snapshot.encryptedAsrApiKey) else ""
        return AgentSettingsLogic.buildRemoteConfigPayload(
            settings = snapshot,
            plainApiKey = plainKey,
            plainAsrApiKey = plainAsrKey,
            includeSecrets = true,
        )
    }
}
