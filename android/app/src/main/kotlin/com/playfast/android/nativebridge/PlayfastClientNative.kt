package com.playfast.android.nativebridge

import org.json.JSONObject

data class SessionFailureInfo(
    val category: String,
    val userMessage: String,
    val shouldInvalidateSavedCode: Boolean,
)

data class ParsedServerBundle(
    val ok: Boolean,
    val useTls: Boolean = true,
    val host: String = "",
    val port: Int = 443,
    val normalizedAddress: String = "",
    val inviteCode: String = "",
    val errorMessage: String = "",
)

/**
 * Pure JVM + Android JNI bridge to C++20 playfast::client_common (zero android.* imports).
 * All arbitrary UTF-8 strings and JSON payloads cross JNI as ByteArray (standard UTF-8)
 * to avoid Android CheckJNI Modified-UTF-8 aborts on 4-byte emojis (e.g. U+1F399).
 */
object PlayfastClientNative {
    init {
        val explicitPath = System.getProperty("playfast.client.jni.path")?.trim().orEmpty()
        if (explicitPath.isNotEmpty()) {
            System.load(explicitPath)
        } else {
            System.loadLibrary("playfast_jni")
        }
    }

    fun utf8Bytes(s: String): ByteArray = s.toByteArray(Charsets.UTF_8)
    fun fromUtf8Bytes(b: ByteArray): String = String(b, Charsets.UTF_8)

    // Item 2: Validation & Device History
    @JvmStatic external fun isValidDeviceIdInput(raw: ByteArray): Boolean
    @JvmStatic external fun normalizeDeviceId(raw: ByteArray): ByteArray
    @JvmStatic external fun formatDeviceId(raw: ByteArray): ByteArray
    @JvmStatic external fun isValidAccessCode(raw: ByteArray): Boolean
    @JvmStatic external fun isValidFingerprint(raw: ByteArray): Boolean

    // Item 4: Stream Resolution Mode & Bitrate Preferences
    @JvmStatic external fun normalizeResolutionMode(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeBitrateMode(raw: ByteArray): ByteArray
    @JvmStatic external fun clampStreamBitrateKbps(bitrateKbps: Int): Int
    @JvmStatic external fun computeEffectiveViewSize(
        modeUtf8: ByteArray,
        viewportW: Int,
        viewportH: Int,
        remotePhysW: Int,
        remotePhysH: Int,
    ): IntArray?

    fun normalizeResolutionModeStr(raw: String): String = fromUtf8Bytes(normalizeResolutionMode(utf8Bytes(raw)))
    fun normalizeBitrateModeStr(raw: String): String = fromUtf8Bytes(normalizeBitrateMode(utf8Bytes(raw)))
    fun computeEffectiveViewPair(
        mode: String,
        viewportW: Int,
        viewportH: Int,
        remotePhysW: Int = 0,
        remotePhysH: Int = 0,
    ): Pair<Int, Int> {
        val arr = computeEffectiveViewSize(utf8Bytes(mode), viewportW, viewportH, remotePhysW, remotePhysH)
            ?: return 0 to 0
        return (arr.getOrElse(0) { 0 }) to (arr.getOrElse(1) { 0 })
    }
    @JvmStatic external fun normalizePlatform(raw: ByteArray, fallback: ByteArray): ByteArray
    @JvmStatic external fun splitServerKeyAndAddress(raw: ByteArray): Array<ByteArray>
    @JvmStatic external fun isValidServerKey(raw: ByteArray): Boolean

    @JvmStatic external fun deviceHistoryUpsertJson(
        listJson: ByteArray,
        deviceId: ByteArray,
        hostName: ByteArray,
        platform: ByteArray,
        certFingerprint: ByteArray,
        encryptedAccessCode: ByteArray,
        nowMs: Long,
        preferredCodec: Int,
        directAddress: ByteArray,
    ): ByteArray

    @JvmStatic external fun deviceHistoryInvalidateCodeJson(listJson: ByteArray, deviceId: ByteArray): ByteArray
    @JvmStatic external fun deviceHistoryRemoveJson(listJson: ByteArray, deviceId: ByteArray): ByteArray
    @JvmStatic external fun deviceHistoryNormalizeJson(listJson: ByteArray): ByteArray
    @JvmStatic external fun isValidUnlockSecret(raw: ByteArray): Boolean
    @JvmStatic external fun normalizeUnlockKind(raw: ByteArray): ByteArray
    @JvmStatic external fun deviceHistorySetUnlockJson(
        listJson: ByteArray,
        deviceId: ByteArray,
        encryptedUnlockSecret: ByteArray,
        unlockKind: ByteArray,
        autoUnlock: Boolean,
    ): ByteArray
    @JvmStatic external fun deviceHistoryClearUnlockJson(listJson: ByteArray, deviceId: ByteArray): ByteArray

    // Item 3: Update URLs, SemVer, manifest.json & SHA-256
    @JvmStatic external fun normalizeBaseUrl(raw: ByteArray): ByteArray
    @JvmStatic external fun resolveUpdateBaseUrl(sourceId: ByteArray, customUrl: ByteArray): ByteArray
    @JvmStatic external fun joinUpdateUrl(baseUrl: ByteArray, relOrAbs: ByteArray): ByteArray
    @JvmStatic external fun isValidSha256Hex(raw: ByteArray): Boolean
    @JvmStatic external fun sanitizeApkFileName(raw: ByteArray): ByteArray
    @JvmStatic external fun compareVersions(lhs: ByteArray, rhs: ByteArray): Int
    @JvmStatic external fun checkAndroidManifestJson(
        manifestJson: ByteArray,
        baseUrl: ByteArray,
        currentVersion: ByteArray,
    ): ByteArray
    @JvmStatic external fun sha256FileHex(utf8Path: ByteArray): ByteArray?
    @JvmStatic external fun shouldSweepCachedApk(fileName: ByteArray, currentVersion: ByteArray): Boolean

    // Item 1: Agent Settings & Protocol Reducer
    @JvmStatic external fun clampContextMaxTokens(tokens: Int): Int
    @JvmStatic external fun cleanAsciiField(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeDialect(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeThinkingFormat(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeFastReasoningEffort(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeSlowReasoningEffort(raw: ByteArray): ByteArray
    @JvmStatic external fun inferModelThinkingProfileJson(
        model: ByteArray,
        dialect: ByteArray,
        thinkingFormat: ByteArray,
        baseUrl: ByteArray,
    ): ByteArray
    @JvmStatic external fun buildOpenAiModelsUrl(baseUrl: ByteArray): ByteArray
    @JvmStatic external fun isInsecurePublicCleartextEndpoint(endpointUrl: ByteArray, hasApiKey: Boolean): Boolean
    @JvmStatic external fun parseOpenAiModelsResponseJson(bodyUtf8: ByteArray): ByteArray
    @JvmStatic external fun normalizeAgentSettingsJson(inputJsonUtf8: ByteArray): ByteArray
    @JvmStatic external fun normalizeAsrMode(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeAsrProfile(raw: ByteArray): ByteArray
    @JvmStatic external fun selectDialectPresets(
        currentUrl: ByteArray,
        currentModel: ByteArray,
        nextDialect: ByteArray,
    ): Array<ByteArray>

    @JvmStatic external fun snapEffortToProfile(
        effort: ByteArray,
        supportsThinking: Boolean,
        minEnabledEffort: ByteArray,
        supportedEffortsJson: ByteArray,
        isSlowSlot: Boolean,
    ): ByteArray

    @JvmStatic external fun buildRemoteConfigPayloadV4Json(
        dialect: ByteArray,
        url: ByteArray,
        model: ByteArray,
        channelsJson: ByteArray,
        fastProviderId: ByteArray,
        fastModel: ByteArray,
        fastReasoningEffort: ByteArray,
        slowMode: ByteArray,
        slowProviderId: ByteArray,
        slowModel: ByteArray,
        slowReasoningEffort: ByteArray,
        playbookEnabled: Boolean,
        plainFastApiKey: ByteArray,
        plainSlowApiKey: ByteArray,
        asrMode: ByteArray,
        asrProfile: ByteArray,
        asrEndpoint: ByteArray,
        asrModel: ByteArray,
        plainAsrApiKey: ByteArray,
        captureMaxEdge: Int,
        captureJpegQuality: Int,
        deviceTarget: ByteArray,
        displayTarget: ByteArray,
        virtualCursor: Boolean,
        routeRepliesToCaptions: Boolean,
        ttsEnabled: Boolean,
        maxStepsPerTask: Int,
        contextMaxTokens: Int,
        clickHoverMs: Int,
        clickHoldMs: Int,
        remoteEscStop: Boolean,
        includeSecrets: Boolean,
    ): ByteArray

    @JvmStatic external fun sanitizeModelDisplayText(raw: ByteArray): ByteArray
    @JvmStatic external fun inkColorHex(raw: ByteArray): ByteArray

    @JvmStatic external fun agentReducerCreate(
        msgWsJson: Int,
        msgRpcRequest: Int,
        msgRpcResponse: Int,
        msgHostStatus: Int,
    ): Long
    @JvmStatic external fun agentReducerDestroy(handle: Long)
    @JvmStatic external fun agentReducerUpdateSettingsMeta(
        handle: Long,
        isConfigured: Boolean,
        virtualCursor: Boolean,
        routeRepliesToCaptions: Boolean,
        ttsEnabled: Boolean,
        displayTarget: ByteArray,
    ): ByteArray
    @JvmStatic external fun agentReducerOnTunnelMessage(
        handle: Long,
        kind: Int,
        jsonUtf8: ByteArray,
        nowMs: Long,
    ): ByteArray
    @JvmStatic external fun agentReducerFulfillHydrate(
        handle: Long,
        cfgPayloadJson: ByteArray,
        deviceTarget: ByteArray,
    ): ByteArray
    @JvmStatic external fun agentReducerOnToolbarAiClicked(handle: Long): ByteArray
    @JvmStatic external fun agentReducerSetBarVisible(handle: Long, visible: Boolean): ByteArray
    @JvmStatic external fun agentReducerSetBarExpanded(handle: Long, expanded: Boolean): ByteArray
    @JvmStatic external fun agentReducerToggleDrawer(handle: Long, drawer: ByteArray): ByteArray
    @JvmStatic external fun agentReducerSyncUpdatedConfig(handle: Long): ByteArray
    @JvmStatic external fun agentReducerPushPartialConfig(handle: Long, patchJson: ByteArray): ByteArray
    @JvmStatic external fun agentReducerSetLive(handle: Long, on: Boolean, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerStartPushToTalk(handle: Long, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerFinishPushToTalk(handle: Long, nowMs: Long, cancelled: Boolean): ByteArray
    @JvmStatic external fun agentReducerOnMicSilenceDetected(handle: Long, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerOnMicError(handle: Long, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerSendText(handle: Long, text: ByteArray, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerSetGoal(
        handle: Long,
        text: ByteArray,
        startNow: Boolean,
        nowMs: Long,
    ): ByteArray
    @JvmStatic external fun agentReducerPauseGoal(handle: Long): ByteArray
    @JvmStatic external fun agentReducerResumeGoal(handle: Long, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerToggleGoalRunning(handle: Long, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerClearGoal(handle: Long): ByteArray
    @JvmStatic external fun agentReducerRerunTask(handle: Long, title: ByteArray, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerClearCompletedTasks(handle: Long): ByteArray
    @JvmStatic external fun agentReducerClearReply(handle: Long): ByteArray
    @JvmStatic external fun agentReducerClearInk(handle: Long): ByteArray
    @JvmStatic external fun agentReducerOnTtsSpeakingChanged(handle: Long, speaking: Boolean): ByteArray
    @JvmStatic external fun agentReducerStopTask(handle: Long, pauseLive: Boolean, nowMs: Long): ByteArray
    @JvmStatic external fun agentReducerTickExpiry(handle: Long, nowMs: Long): ByteArray?
    @JvmStatic external fun agentReducerReset(handle: Long): ByteArray
    @JvmStatic external fun agentReducerUndoPlaybookEntry(handle: Long, entryIdUtf8: ByteArray): ByteArray
    @JvmStatic external fun agentReducerClearPlaybook(handle: Long): ByteArray
    @JvmStatic external fun agentReducerDismissPlaybookToast(handle: Long): ByteArray
    @JvmStatic external fun agentReducerGetStateJson(handle: Long): ByteArray

    // Item 5: Session failure classification & user-facing reason formatting
    @JvmStatic external fun classifySessionFailureJson(
        errorCode: Int,
        rawDetail: ByteArray,
        directIp: Boolean,
        authenticated: Boolean,
        pathSwitching: Boolean,
        switchingToRelay: Boolean,
    ): ByteArray

    internal fun parseSessionFailureJson(raw: String, errorCode: Int): SessionFailureInfo {
        val fallbackMsg = "连接失败（错误码 $errorCode）"
        val obj = runCatching { JSONObject(raw) }.getOrNull()
        return SessionFailureInfo(
            category = obj?.optString("category", "internal").orEmpty().ifEmpty { "internal" },
            userMessage = obj?.optString("userMessage", fallbackMsg).orEmpty().ifEmpty { fallbackMsg },
            shouldInvalidateSavedCode = obj?.optBoolean("shouldInvalidateSavedCode", false) ?: false,
        )
    }

    fun classifySessionFailure(
        errorCode: Int,
        rawDetail: String = "",
        directIp: Boolean = false,
        authenticated: Boolean = false,
        pathSwitching: Boolean = false,
        switchingToRelay: Boolean = false,
    ): SessionFailureInfo {
        val raw = fromUtf8Bytes(
            classifySessionFailureJson(
                errorCode = errorCode,
                rawDetail = utf8Bytes(rawDetail),
                directIp = directIp,
                authenticated = authenticated,
                pathSwitching = pathSwitching,
                switchingToRelay = switchingToRelay,
            ),
        )
        return parseSessionFailureJson(raw, errorCode)
    }

    @JvmStatic external fun deviceMatchesQuery(deviceId: ByteArray, hostName: ByteArray, query: ByteArray): Boolean
    @JvmStatic external fun formatInputBlockMessage(blocked: Boolean, reason: Int, remainingMs: Int): ByteArray
    @JvmStatic external fun computeRelayStatus(hasServerConfig: Boolean, signalingOnline: Boolean, timedOut: Boolean): ByteArray
    @JvmStatic external fun computeConnectionStage(hasActiveSession: Boolean, authenticated: Boolean, frameReady: Boolean): ByteArray

    fun deviceMatchesQueryStr(deviceId: String, hostName: String, query: String): Boolean =
        deviceMatchesQuery(utf8Bytes(deviceId), utf8Bytes(hostName), utf8Bytes(query))

    fun formatInputBlockMessageStr(blocked: Boolean, reason: Int, remainingMs: Int): String =
        fromUtf8Bytes(formatInputBlockMessage(blocked, reason, remainingMs))

    fun computeRelayStatusStr(hasServerConfig: Boolean, signalingOnline: Boolean, timedOut: Boolean): String =
        fromUtf8Bytes(computeRelayStatus(hasServerConfig, signalingOnline, timedOut))

    fun computeConnectionStageStr(hasActiveSession: Boolean, authenticated: Boolean, frameReady: Boolean): String =
        fromUtf8Bytes(computeConnectionStage(hasActiveSession, authenticated, frameReady))

    // Item 6: Server account login/register input validation & invite bundle parser
    @JvmStatic external fun parseServerBundleInputJson(raw: ByteArray, defaultPort: Int): ByteArray
    @JvmStatic external fun validateAccountEmail(raw: ByteArray): ByteArray
    @JvmStatic external fun validateAccountUsername(raw: ByteArray): ByteArray
    @JvmStatic external fun isValidAccountPassword(raw: ByteArray): Boolean
    @JvmStatic external fun validateEmailVerificationCode(raw: ByteArray): ByteArray
    @JvmStatic external fun buildServerWebPortalUrl(raw: ByteArray, defaultPort: Int): ByteArray

    fun parseServerBundle(raw: String, defaultPort: Int = 443): ParsedServerBundle {
        val inBytes = utf8Bytes(raw)
        val outBytes = try {
            parseServerBundleInputJson(inBytes, defaultPort)
        } finally {
            inBytes.fill(0)
        }
        val text = try {
            fromUtf8Bytes(outBytes)
        } finally {
            outBytes.fill(0)
        }
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ParsedServerBundle(ok = false, errorMessage = "解析服务器地址失败")
        return ParsedServerBundle(
            ok = obj.optBoolean("ok", false),
            useTls = obj.optBoolean("use_tls", true),
            host = obj.optString("host", ""),
            port = obj.optInt("port", defaultPort),
            normalizedAddress = obj.optString("normalized_address", ""),
            inviteCode = obj.optString("invite_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun normalizeAccountEmail(raw: String): String =
        fromUtf8Bytes(validateAccountEmail(utf8Bytes(raw)))

    fun normalizeAccountUsername(raw: String): String =
        fromUtf8Bytes(validateAccountUsername(utf8Bytes(raw)))

    fun isValidAccountPasswordStr(raw: String): Boolean {
        val bytes = utf8Bytes(raw)
        return try {
            isValidAccountPassword(bytes)
        } finally {
            bytes.fill(0)
        }
    }

    fun normalizeEmailVerificationCode(raw: String): String =
        fromUtf8Bytes(validateEmailVerificationCode(utf8Bytes(raw)))

    fun buildServerWebPortalUrlStr(raw: String, defaultPort: Int = 443): String {
        val bytes = utf8Bytes(raw)
        return try {
            fromUtf8Bytes(buildServerWebPortalUrl(bytes, defaultPort))
        } finally {
            bytes.fill(0)
        }
    }
}
