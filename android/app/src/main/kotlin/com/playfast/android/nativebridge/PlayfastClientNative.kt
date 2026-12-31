package com.playfast.android.nativebridge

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
    @JvmStatic external fun cleanAsciiField(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeDialect(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeAsrMode(raw: ByteArray): ByteArray
    @JvmStatic external fun normalizeAsrProfile(raw: ByteArray): ByteArray
    @JvmStatic external fun selectDialectPresets(
        currentUrl: ByteArray,
        currentModel: ByteArray,
        nextDialect: ByteArray,
    ): Array<ByteArray>

    @JvmStatic external fun buildRemoteConfigPayloadJson(
        dialect: ByteArray,
        url: ByteArray,
        model: ByteArray,
        plainApiKey: ByteArray,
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
    @JvmStatic external fun agentReducerGetStateJson(handle: Long): ByteArray
}
