package com.playfast.android.agent

import com.playfast.android.nativebridge.PlayfastClientNative
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.atomic.AtomicLong

data class AgentInkPoint(val x: Float, val y: Float)

data class AgentInkItem(
    val shape: String,
    val colorHex: String,
    val width: Float,
    val text: String,
    val points: List<AgentInkPoint>,
    val nx: Float?,
    val ny: Float?,
    val expiresAtMs: Long,
)

data class AgentRipple(
    val nx: Float,
    val ny: Float,
    val startedAtMs: Long,
    val expiresAtMs: Long,
)

data class AgentTaskRow(
    val key: String,
    val taskId: String,
    val title: String,
    val state: String,
    val notes: List<String>,
)

data class AgentRemoteDisplay(
    val id: String,
    val device: String,
    val width: Int,
    val height: Int,
)

data class AgentUiState(
    val hostAvailable: Boolean = false,
    val sessionConnected: Boolean = false,
    val barVisible: Boolean = true,
    val barExpanded: Boolean = false,
    val activeDrawer: String = "", // "" | "tasks" | "ink"
    val liveOn: Boolean = false,
    val pttRecording: Boolean = false,
    val awaitingVoiceAsr: Boolean = false,
    val awaitingVoiceDeadlineMs: Long = 0L,
    val pendingCommandDeadlineMs: Long = 0L,
    val isConfigured: Boolean = false,
    val statusLabel: String = "Offline",
    val statusDetail: String = "",
    val sessionId: String = "",
    val replyText: String = "",
    val replyRole: String = "ai",
    val replySeq: Int = 0,
    val replyWarning: Boolean = false,
    val replyVoice: Boolean = false,
    val replyExpiryMs: Long = 0L,
    val captionText: String = "",
    val captionRole: String = "ai",
    val captionSeq: Int = 0,
    val captionExpiryMs: Long = 0L,
    val goalText: String = "",
    val goalState: String = "", // "" | "running" | "paused" | "done"
    val goalRound: Int = 0,
    val cursorVisible: Boolean = false,
    val cursorNx: Float = 0.5f,
    val cursorNy: Float = 0.5f,
    val cursorVerb: String = "move",
    val cursorExpiryMs: Long = 0L,
    val inkItems: List<AgentInkItem> = emptyList(),
    val ripples: List<AgentRipple> = emptyList(),
    val tasks: List<AgentTaskRow> = emptyList(),
    val ttsEnabled: Boolean = false,
    val virtualCursorEnabled: Boolean = true,
    val routeRepliesToCaptions: Boolean = true,
    val displayTarget: String = "auto",
    val remoteDisplays: List<AgentRemoteDisplay> = emptyList(),
    val savingConfig: Boolean = false,
    val saveNotice: String = "",
    val saveNoticeOk: Boolean = true,
    val playbookToastId: String = "",
    val playbookToastLabel: String = "",
    val playbookToastRule: String = "",
    val playbookToastExpiryMs: Long = 0L,
    val playbookCount: Int = 0,
    private val nativeBusy: Boolean? = null,
    private val nativeStatusBadge: String? = null,
) {
    val hasPlaybookToast: Boolean get() = playbookToastId.isNotEmpty() && playbookToastRule.isNotEmpty()
    val hasGoal: Boolean get() = goalText.isNotEmpty()
    val goalRunning: Boolean get() = goalText.isNotEmpty() && goalState == "running"

    val busy: Boolean
        get() {
            if (nativeBusy != null) return nativeBusy
            if (goalRunning || awaitingVoiceAsr || pendingCommandDeadlineMs > 0L) return true
            if (tasks.any { it.state == "active" }) return true
            val label = statusLabel.trim().lowercase()
            val detail = statusDetail.trim().lowercase()
            val work = setOf("working", "thinking", "planning", "action", "search", "tool", "hearing")
            return label in work || detail in work
        }

    val statusBadge: String
        get() {
            if (nativeStatusBadge != null) return nativeStatusBadge
            val raw = statusDetail.ifBlank { statusLabel }.trim().lowercase()
            return when (raw) {
                "listening" -> "监听中"
                "live" -> "在线"
                "hearing" -> "识别中"
                "thinking" -> "思考中"
                "planning" -> "规划中"
                "working", "action" -> "执行中"
                "search" -> "检索中"
                "tool" -> "工具"
                "paused" -> "已暂停"
                "idle" -> "待机"
                "connecting" -> "同步中"
                "reconnecting" -> "重连中"
                else -> if (!hostAvailable) "离线" else if (liveOn) "监听中" else "已暂停"
            }
        }
}

sealed interface AgentSideEffect {
    data class SendTunnel(val kind: Int, val json: String) : AgentSideEffect
    data class SetMicActive(val on: Boolean) : AgentSideEffect
    data class SpeakTts(val text: String, val rate: Float) : AgentSideEffect
    data object StopTts : AgentSideEffect
}

/**
 * Thin Kotlin wrapper backed 100% by C++20 pf::client::AgentProtocolReducer (via PlayfastClientNative JNI).
 * Keeps zero duplicated protocol logic and zero long-lived plaintext secrets in C++ memory.
 */
class AgentProtocolReducer(
    private val msgWsJson: Int = 1,
    private val msgRpcRequest: Int = 3,
    private val msgRpcResponse: Int = 4,
    private val msgHostStatus: Int = 5,
    private val configProvider: () -> Pair<JSONObject, String> = {
        JSONObject().put("virtual_cursor", true) to "windows"
    },
) : AutoCloseable {
    private val nativeHandle = AtomicLong(
        PlayfastClientNative.agentReducerCreate(msgWsJson, msgRpcRequest, msgRpcResponse, msgHostStatus),
    )

    @Volatile
    var state: AgentUiState = AgentUiState()
        private set

    init {
        val h = nativeHandle.get()
        if (h != 0L) {
            state = parseState(PlayfastClientNative.fromUtf8Bytes(PlayfastClientNative.agentReducerGetStateJson(h)))
        }
    }

    companion object {
        fun sanitizeModelDisplayText(raw: String): String =
            PlayfastClientNative.fromUtf8Bytes(
                PlayfastClientNative.sanitizeModelDisplayText(PlayfastClientNative.utf8Bytes(raw)),
            )

        fun inkColorHex(name: String): String =
            PlayfastClientNative.fromUtf8Bytes(
                PlayfastClientNative.inkColorHex(PlayfastClientNative.utf8Bytes(name)),
            )
    }

    override fun close() {
        val h = nativeHandle.getAndSet(0L)
        if (h != 0L) {
            PlayfastClientNative.agentReducerDestroy(h)
        }
    }

    // Compatible with minSdk = 30 / MuMu API 32 (java.lang.ref.Cleaner requires API 33).
    @Suppress("removal", "DEPRECATION")
    protected fun finalize() {
        close()
    }

    private fun handleOrZero(): Long = nativeHandle.get()

    private fun consumeEnvelope(rawBytes: ByteArray?): List<AgentSideEffect> {
        if (rawBytes == null) return emptyList()
        val env = JSONObject(PlayfastClientNative.fromUtf8Bytes(rawBytes))
        val fx = mutableListOf<AgentSideEffect>()
        parseEffects(env.optJSONArray("effects"), fx)
        var latestStateJson = env.optString("stateJson")

        if (env.optBoolean("needHydrate", false)) {
            val h = handleOrZero()
            if (h != 0L) {
                val (cfgObj, deviceTarget) = configProvider()
                val cfgBytes = PlayfastClientNative.utf8Bytes(cfgObj.toString())
                val devBytes = PlayfastClientNative.utf8Bytes(deviceTarget)
                val hydRaw = try {
                    PlayfastClientNative.agentReducerFulfillHydrate(h, cfgBytes, devBytes)
                } finally {
                    cfgBytes.fill(0)
                }
                val hydEnv = JSONObject(PlayfastClientNative.fromUtf8Bytes(hydRaw))
                parseEffects(hydEnv.optJSONArray("effects"), fx)
                latestStateJson = hydEnv.optString("stateJson", latestStateJson)
            }
        }

        if (latestStateJson.isNotEmpty()) {
            state = parseState(latestStateJson)
        }
        return fx
    }

    private fun parseEffects(arr: JSONArray?, out: MutableList<AgentSideEffect>) {
        if (arr == null) return
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            when (o.optString("type")) {
                "send_tunnel" -> out.add(AgentSideEffect.SendTunnel(o.optInt("kind"), o.optString("json")))
                "set_mic" -> out.add(AgentSideEffect.SetMicActive(o.optBoolean("on", false)))
                "speak_tts" -> out.add(
                    AgentSideEffect.SpeakTts(
                        text = o.optString("text"),
                        rate = o.optDouble("rate", 1.0).toFloat(),
                    ),
                )
                "stop_tts" -> out.add(AgentSideEffect.StopTts)
            }
        }
    }

    private fun parseState(jsonText: String): AgentUiState {
        val o = JSONObject(jsonText)
        val inkArr = o.optJSONArray("inkItems") ?: JSONArray()
        val ink = buildList {
            for (i in 0 until inkArr.length()) {
                val io = inkArr.optJSONObject(i) ?: continue
                val ptsArr = io.optJSONArray("points") ?: JSONArray()
                val pts = buildList {
                    for (j in 0 until ptsArr.length()) {
                        val po = ptsArr.optJSONObject(j) ?: continue
                        add(AgentInkPoint(po.optDouble("x", 0.0).toFloat(), po.optDouble("y", 0.0).toFloat()))
                    }
                }
                val hasXy = io.has("nx") && io.has("ny")
                add(
                    AgentInkItem(
                        shape = io.optString("shape"),
                        colorHex = io.optString("colorHex", "#38BDF8"),
                        width = io.optDouble("width", 4.0).toFloat(),
                        text = io.optString("text"),
                        points = pts,
                        nx = if (hasXy) io.optDouble("nx", 0.0).toFloat() else null,
                        ny = if (hasXy) io.optDouble("ny", 0.0).toFloat() else null,
                        expiresAtMs = io.optLong("expiresAtMs", 0L),
                    ),
                )
            }
        }

        val ripArr = o.optJSONArray("ripples") ?: JSONArray()
        val ripples = buildList {
            for (i in 0 until ripArr.length()) {
                val ro = ripArr.optJSONObject(i) ?: continue
                add(
                    AgentRipple(
                        nx = ro.optDouble("nx", 0.0).toFloat(),
                        ny = ro.optDouble("ny", 0.0).toFloat(),
                        startedAtMs = ro.optLong("startedAtMs", 0L),
                        expiresAtMs = ro.optLong("expiresAtMs", 0L),
                    ),
                )
            }
        }

        val tasksArr = o.optJSONArray("tasks") ?: JSONArray()
        val tasks = buildList {
            for (i in 0 until tasksArr.length()) {
                val to = tasksArr.optJSONObject(i) ?: continue
                val notesArr = to.optJSONArray("notes") ?: JSONArray()
                val notes = buildList {
                    for (j in 0 until notesArr.length()) {
                        add(notesArr.optString(j))
                    }
                }
                add(
                    AgentTaskRow(
                        key = to.optString("key"),
                        taskId = to.optString("taskId"),
                        title = to.optString("title"),
                        state = to.optString("state", "active"),
                        notes = notes,
                    ),
                )
            }
        }

        val dispArr = o.optJSONArray("remoteDisplays") ?: JSONArray()
        val displays = buildList {
            for (i in 0 until dispArr.length()) {
                val dObj = dispArr.optJSONObject(i) ?: continue
                add(
                    AgentRemoteDisplay(
                        id = dObj.optString("id"),
                        device = dObj.optString("device"),
                        width = dObj.optInt("width", 0),
                        height = dObj.optInt("height", 0),
                    ),
                )
            }
        }

        return AgentUiState(
            hostAvailable = o.optBoolean("hostAvailable", false),
            sessionConnected = o.optBoolean("sessionConnected", false),
            barVisible = o.optBoolean("barVisible", true),
            barExpanded = o.optBoolean("barExpanded", false),
            activeDrawer = o.optString("activeDrawer"),
            liveOn = o.optBoolean("liveOn", false),
            pttRecording = o.optBoolean("pttRecording", false),
            awaitingVoiceAsr = o.optBoolean("awaitingVoiceAsr", false),
            awaitingVoiceDeadlineMs = o.optLong("awaitingVoiceDeadlineMs", 0L),
            pendingCommandDeadlineMs = o.optLong("pendingCommandDeadlineMs", 0L),
            isConfigured = o.optBoolean("isConfigured", false),
            statusLabel = o.optString("statusLabel", "Offline"),
            statusDetail = o.optString("statusDetail"),
            sessionId = o.optString("sessionId"),
            replyText = o.optString("replyText"),
            replyRole = o.optString("replyRole", "ai"),
            replySeq = o.optInt("replySeq", 0),
            replyWarning = o.optBoolean("replyWarning", false),
            replyVoice = o.optBoolean("replyVoice", false),
            replyExpiryMs = o.optLong("replyExpiryMs", 0L),
            captionText = o.optString("captionText"),
            captionRole = o.optString("captionRole", "ai"),
            captionSeq = o.optInt("captionSeq", 0),
            captionExpiryMs = o.optLong("captionExpiryMs", 0L),
            goalText = o.optString("goalText"),
            goalState = o.optString("goalState"),
            goalRound = o.optInt("goalRound", 0),
            cursorVisible = o.optBoolean("cursorVisible", false),
            cursorNx = o.optDouble("cursorNx", 0.5).toFloat(),
            cursorNy = o.optDouble("cursorNy", 0.5).toFloat(),
            cursorVerb = o.optString("cursorVerb", "move"),
            cursorExpiryMs = o.optLong("cursorExpiryMs", 0L),
            inkItems = ink,
            ripples = ripples,
            tasks = tasks,
            ttsEnabled = o.optBoolean("ttsEnabled", false),
            virtualCursorEnabled = o.optBoolean("virtualCursorEnabled", true),
            routeRepliesToCaptions = o.optBoolean("routeRepliesToCaptions", true),
            displayTarget = o.optString("displayTarget", "auto"),
            remoteDisplays = displays,
            savingConfig = o.optBoolean("savingConfig", false),
            saveNotice = o.optString("saveNotice"),
            saveNoticeOk = o.optBoolean("saveNoticeOk", true),
            playbookToastId = o.optString("playbookToastId"),
            playbookToastLabel = o.optString("playbookToastLabel"),
            playbookToastRule = o.optString("playbookToastRule"),
            playbookToastExpiryMs = o.optLong("playbookToastExpiryMs", 0L),
            playbookCount = o.optInt("playbookCount", 0),
            nativeBusy = o.optBoolean("busy", false),
            nativeStatusBadge = o.optString("statusBadge"),
        )
    }

    fun updateSettingsMeta(
        isConfigured: Boolean,
        virtualCursor: Boolean,
        routeRepliesToCaptions: Boolean,
        ttsEnabled: Boolean,
        displayTarget: String,
    ) {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(
            PlayfastClientNative.agentReducerUpdateSettingsMeta(
                h, isConfigured, virtualCursor, routeRepliesToCaptions, ttsEnabled,
                PlayfastClientNative.utf8Bytes(displayTarget),
            ),
        )
    }

    fun onTunnelMessage(kind: Int, jsonUtf8: String, nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerOnTunnelMessage(h, kind, PlayfastClientNative.utf8Bytes(jsonUtf8), nowMs),
        )
    }

    fun onToolbarAiClicked(): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerOnToolbarAiClicked(h))
    }

    fun setBarVisible(visible: Boolean) {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerSetBarVisible(h, visible))
    }

    fun setBarExpanded(expanded: Boolean): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerSetBarExpanded(h, expanded))
    }

    fun toggleDrawer(kind: String) {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerToggleDrawer(h, PlayfastClientNative.utf8Bytes(kind)))
    }

    fun syncUpdatedConfig(@Suppress("UNUSED_PARAMETER") nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerSyncUpdatedConfig(h))
    }

    fun pushPartialConfig(patch: JSONObject): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerPushPartialConfig(h, PlayfastClientNative.utf8Bytes(patch.toString())),
        )
    }

    fun setLive(on: Boolean, nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerSetLive(h, on, nowMs))
    }

    fun startPushToTalk(nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerStartPushToTalk(h, nowMs))
    }

    fun finishPushToTalk(nowMs: Long, cancelled: Boolean = false): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerFinishPushToTalk(h, nowMs, cancelled))
    }

    fun onMicSilenceDetected(nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerOnMicSilenceDetected(h, nowMs))
    }

    fun onMicError(nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerOnMicError(h, nowMs))
    }

    fun sendText(text: String, nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerSendText(h, PlayfastClientNative.utf8Bytes(text), nowMs),
        )
    }

    fun setGoal(text: String, startNow: Boolean = true, nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerSetGoal(h, PlayfastClientNative.utf8Bytes(text), startNow, nowMs),
        )
    }

    fun pauseGoal(): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerPauseGoal(h))
    }

    fun resumeGoal(nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerResumeGoal(h, nowMs))
    }

    fun toggleGoalRunning(nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerToggleGoalRunning(h, nowMs))
    }

    fun clearGoal(): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerClearGoal(h))
    }

    fun rerunTask(title: String, nowMs: Long): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerRerunTask(h, PlayfastClientNative.utf8Bytes(title), nowMs),
        )
    }

    fun clearCompletedTasks() {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerClearCompletedTasks(h))
    }

    fun clearReply() {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerClearReply(h))
    }

    fun clearInk() {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerClearInk(h))
    }

    fun onTtsSpeakingChanged(speaking: Boolean): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerOnTtsSpeakingChanged(h, speaking))
    }

    fun stopTask(pauseLive: Boolean, nowMs: Long = 0L): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerStopTask(h, pauseLive, nowMs))
    }

    fun tickExpiry(nowMs: Long) {
        val h = handleOrZero()
        if (h == 0L) return
        val raw = PlayfastClientNative.agentReducerTickExpiry(h, nowMs) ?: return
        consumeEnvelope(raw)
    }

    fun reset() {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerReset(h))
    }

    fun undoPlaybookEntry(entryId: String = ""): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(
            PlayfastClientNative.agentReducerUndoPlaybookEntry(h, PlayfastClientNative.utf8Bytes(entryId)),
        )
    }

    fun clearPlaybook(): List<AgentSideEffect> {
        val h = handleOrZero()
        if (h == 0L) return emptyList()
        return consumeEnvelope(PlayfastClientNative.agentReducerClearPlaybook(h))
    }

    fun dismissPlaybookToast() {
        val h = handleOrZero()
        if (h == 0L) return
        consumeEnvelope(PlayfastClientNative.agentReducerDismissPlaybookToast(h))
    }
}
