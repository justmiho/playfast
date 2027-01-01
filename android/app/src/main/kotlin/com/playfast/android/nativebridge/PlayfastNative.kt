package com.playfast.android.nativebridge

import org.json.JSONObject

/**
 * 类型安全的 JNI 包装与强类型数据结构。
 * 严格遵循 docs/android-architecture.md：任意 UTF-8 凭据/JSON 跨 JNI 均使用 ByteArray 并及时擦除。
 */
data class ServerAccountAuthResult(
    val ok: Boolean = false,
    val useTls: Boolean = true,
    val serverHost: String = "",
    val httpsPort: Int = 443,
    val udpPort: Int = 36881,
    val httpsAddress: String = "",
    val udpServerAddress: String = "",
    val userId: Long = 0L,
    val username: String = "",
    val role: String = "",
    val sessionToken: String = "",
    val signalToken: String = "",
    val accountE2eeKeyHex: String = "",
    val effectiveMaxKbps: Int = 0,
    val errorCode: String = "",
    val errorMessage: String = "",
)

data class ServerAccountDeviceItem(
    val deviceId: String,
    val hostName: String = "",
    val osPlatform: String = "windows",
    val certFpHex: String = "",
    val unsealedOwnerSecret: String = "",
    val online: Boolean = false,
    val busy: Boolean = false,
    val lastIp: String = "",
    val lastSeenEpochSec: Long = 0L,
)

data class ServerAccountDevicesPollResult(
    val ok: Boolean = false,
    val unauthorized: Boolean = false,
    val revision: Long = 0L,
    val devices: List<ServerAccountDeviceItem> = emptyList(),
    val errorCode: String = "",
    val errorMessage: String = "",
)

data class ServerBasicActionResult(
    val ok: Boolean = false,
    val errorCode: String = "",
    val errorMessage: String = "",
)

data class SessionStatsSnapshot(
    val connected: Boolean = false,
    val rttUs: Long = -1,
    val lossPermille: Int = 0,
    val negotiatedCodec: Int = 0,
    val connectionMode: Int = 0,
    val targetBitrateKbps: Int = 0,
    val commonFormatMask: Int = 0,
    val remoteInputBlocked: Boolean = false,
    val remoteInputBlockReason: Int = 0,
    val remoteInputBlockRemainingMs: Int = 0,
    val frameWidth: Int = 0,
    val frameHeight: Int = 0,
    val fps: Float = 0f,
    val lastErrorCode: Int = 0,
    val activeDisplayIndex: Int = 0,
    val displayCount: Int = 0,
    val rxBitrateKbps: Int = 0,
    val abrDisabled: Boolean = false,
    val displayModesSerial: Int = 0,
    val remoteLocked: Boolean = false,
    val remoteCanUnlock: Boolean = false,
    val unlockResultSerial: Int = 0,
    val unlockResultStatus: Int = 0,
    val privacyScreenSupported: Boolean = false,
    val privacyScreenEnabled: Boolean = false,
    val peerDeviceId: String = "",
    val peerCertFingerprint: String = "",
    val peerHostName: String = "",
    val peerPlatform: String = "",
    val lastErrorText: String = "",
) {
    val codecLabel: String
        get() = when (negotiatedCodec) {
            CODEC_H264 -> "H.264"
            CODEC_HEVC -> "HEVC"
            CODEC_AV1 -> "AV1"
            else -> "--"
        }

    val modeLabel: String
        get() = when (connectionMode) {
            CONN_DIRECT -> "直连"
            CONN_RELAY -> "4B中继"
            else -> "连接中"
        }

    companion object {
        const val CODEC_H264 = 1
        const val CODEC_HEVC = 2
        const val CODEC_AV1 = 3

        const val CONN_NONE = 0
        const val CONN_DIRECT = 1
        const val CONN_RELAY = 2

        const val FORMAT_BIT_H264 = 1 shl 0
        const val FORMAT_BIT_HEVC = 1 shl 1
        const val FORMAT_BIT_AV1 = 1 shl 2
    }
}

data class RemoteCursorUpdate(
    val serial: Long,
    val visible: Boolean,
    val x: Int,
    val y: Int,
    val hasShape: Boolean,
    val width: Int,
    val height: Int,
    val hotspotX: Int,
    val hotspotY: Int,
    val relativeMode: Boolean,
    val rgba: ByteArray?,
)

data class DisplayItem(
    val index: Int,
    val width: Int,
    val height: Int,
    val primary: Boolean,
    val name: String,
)

data class DisplayModeItem(
    val width: Int,
    val height: Int,
    val refreshHz: Int,
)

data class DisplayModesSnapshot(
    val modified: Boolean = false,
    val originalWidth: Int = 0,
    val originalHeight: Int = 0,
    val modes: List<DisplayModeItem> = emptyList(),
) {
    companion object {
        fun fromFlatIntArray(flat: IntArray?, meta: IntArray): DisplayModesSnapshot {
            val list = if (flat == null) {
                emptyList()
            } else {
                buildList(flat.size / 3) {
                    var i = 0
                    while (i + 2 < flat.size) {
                        val w = flat[i]
                        val h = flat[i + 1]
                        val hz = flat[i + 2]
                        if (w > 0 && h > 0) {
                            add(DisplayModeItem(w, h, hz.coerceAtLeast(0)))
                        }
                        i += 3
                    }
                }
            }
            return DisplayModesSnapshot(
                modified = meta.getOrElse(0) { 0 } != 0,
                originalWidth = meta.getOrElse(1) { 0 },
                originalHeight = meta.getOrElse(2) { 0 },
                modes = list,
            )
        }
    }
}

data class AgentTunnelFrame(
    val kind: Int,
    val payloadUtf8: String,
)

data class ClipboardUpdate(
    val serial: Long,
    val text: String,
)

data class ServerPublicInfoResult(
    val ok: Boolean = false,
    val useTls: Boolean = true,
    val serverHost: String = "",
    val httpsPort: Int = 443,
    val udpPort: Int = 36881,
    val httpsAddress: String = "",
    val serverVersion: String = "",
    val registrationMode: String = "",
    val emailVerificationEnabled: Boolean = false,
    val bundleInviteCode: String = "",
    val errorCode: String = "",
    val errorMessage: String = "",
)

data class ServerSendCodeResult(
    val ok: Boolean = false,
    val cooldownSec: Int = 60,
    val errorCode: String = "",
    val errorMessage: String = "",
)

object PlayfastNative {
    const val PF_OK = 0
    const val PF_NO_FRAME = 1
    const val PF_ERR_INVALID_ARGUMENT = -1
    const val PF_ERR_OUT_OF_MEMORY = -2
    const val PF_ERR_INTERNAL = -3
    const val PF_ERR_UNSUPPORTED = -4
    const val PF_ERR_NOT_FOUND = -5
    const val PF_ERR_DEVICE = -6
    const val PF_ERR_CONNECTION = -7
    const val PF_ERR_AUTH = -8
    const val PF_ERR_BUSY = -9

    const val MOUSE_LEFT = 1
    const val MOUSE_MIDDLE = 2
    const val MOUSE_RIGHT = 3
    const val MOUSE_X1 = 4
    const val MOUSE_X2 = 5

    const val AGENT_MSG_WS_JSON = 1
    const val AGENT_MSG_WS_AUDIO = 2
    const val AGENT_MSG_RPC_REQUEST = 3
    const val AGENT_MSG_RPC_RESPONSE = 4
    const val AGENT_MSG_HOST_STATUS = 5

    const val INPUT_BLOCK_NONE = 0
    const val INPUT_BLOCK_LOCAL_USER = 1
    const val INPUT_BLOCK_VIEW_ONLY = 2
    const val INPUT_BLOCK_ELEVATED = 3
    const val INPUT_BLOCK_DESKTOP_INACCESSIBLE = 4

    const val UNLOCK_KIND_PASSWORD = 0
    const val UNLOCK_KIND_PIN = 1

    const val UNLOCK_STATUS_NONE = 0
    const val UNLOCK_STATUS_OK = 1
    const val UNLOCK_STATUS_NOT_LOCKED = 2
    const val UNLOCK_STATUS_UNSUPPORTED = 3
    const val UNLOCK_STATUS_FAILED = 4
    const val UNLOCK_STATUS_BUSY = 5

    init {
        System.loadLibrary("playfast_jni")
    }

    @JvmStatic external fun nativeRegisterHardwareDecoders(h264Name: String, hevcName: String, av1Name: String)
    @JvmStatic external fun nativeGetHwDecoderMask(): Int
    @JvmStatic external fun nativeHasBuiltinServer(): Boolean
    @JvmStatic external fun nativeBuiltinServerAddress(): String
    @JvmStatic external fun nativeVersionString(): String

    @JvmStatic external fun nativeCreateSession(
        hostOrId: String,
        accessCode: String,
        certFingerprint: String,
        customServerAddress: String,
        customServerKey: String,
        useServerMode: Boolean,
        forceRelay: Boolean,
        preferredCodec: Int,
        bitrateKbps: Int,
        disableAbr: Boolean,
        viewWidth: Int,
        viewHeight: Int,
        disableAudio: Boolean,
        surface: android.view.Surface?,
        outErrorCode: IntArray,
    ): Long

    @JvmStatic external fun nativeDestroySession(handle: Long)
    @JvmStatic external fun nativeSetSurface(handle: Long, surface: android.view.Surface?): Int
    @JvmStatic external fun nativeSetViewSize(handle: Long, width: Int, height: Int)
    @JvmStatic external fun nativeSetBitrate(handle: Long, bitrateKbps: Int, disableAbr: Boolean): Int
    @JvmStatic external fun nativeSetDisplayMode(handle: Long, width: Int, height: Int, refreshHz: Int): Int
    @JvmStatic external fun nativeSetPrivacyScreen(handle: Long, enabled: Boolean): Int
    @JvmStatic external fun nativeGetDisplayModes(handle: Long, outMeta: IntArray): IntArray?
    @JvmStatic external fun nativeUnlockRemote(handle: Long, kind: Int, secretUtf8: ByteArray?, sendSas: Boolean): Int
    @JvmStatic external fun nativeSetAudioMuted(handle: Long, muted: Boolean)
    @JvmStatic external fun nativeSetAudioActive(handle: Long, active: Boolean)
    @JvmStatic external fun nativeSendPointerMotion(handle: Long, x: Float, y: Float)
    @JvmStatic external fun nativeSendPointerRelative(handle: Long, dx: Float, dy: Float)
    @JvmStatic external fun nativeSendPointerButton(handle: Long, button: Int, pressed: Boolean)
    @JvmStatic external fun nativeSendPointerWheel(handle: Long, dx: Float, dy: Float)
    @JvmStatic external fun nativeSendKey(handle: Long, hidScancode: Int, pressed: Boolean, flags: Int)
    @JvmStatic external fun nativeSendClipboardText(handle: Long, utf8Bytes: ByteArray): Int
    @JvmStatic external fun nativePollClipboardText(handle: Long, lastSerial: Long, outSerial: LongArray): ByteArray?
    @JvmStatic external fun nativeSelectDisplay(handle: Long, displayIndex: Int): Int
    @JvmStatic external fun nativeSelectFormat(handle: Long, codec: Int): Int
    @JvmStatic external fun nativeGetDisplays(handle: Long, outActiveIndex: IntArray): Array<ByteArray>?
    @JvmStatic external fun nativePollCursor(handle: Long, lastSerial: Long, outMeta: LongArray, outRgba: ByteArray?): Boolean
    @JvmStatic external fun nativeGetStats(handle: Long, outNums: LongArray): Array<ByteArray>?
    @JvmStatic external fun nativeAgentSend(handle: Long, kind: Int, payloadUtf8: ByteArray): Int
    @JvmStatic external fun nativeAgentRecv(handle: Long, outKind: IntArray): ByteArray?
    @JvmStatic external fun nativeSetAgentMicActive(handle: Long, active: Boolean): Boolean
    @JvmStatic external fun nativeGetLastAgentMicPeak(handle: Long): Int

    @JvmStatic external fun nativeServerAccountAuthenticate(
        rawServerInput: ByteArray,
        isRegister: Boolean,
        usernameOrEmail: ByteArray,
        password: ByteArray,
        inviteCode: ByteArray,
        emailCode: ByteArray,
    ): ByteArray

    @JvmStatic external fun nativeServerAccountSendEmailCode(
        rawServerInput: ByteArray,
        email: ByteArray,
        inviteCode: ByteArray,
    ): ByteArray

    @JvmStatic external fun nativeServerAccountVerifySession(
        serverAddress: ByteArray,
        sessionToken: ByteArray,
        savedE2eeKeyHex: ByteArray,
    ): ByteArray

    @JvmStatic external fun nativeServerAccountPollDevices(
        serverAddress: ByteArray,
        sessionToken: ByteArray,
        accountE2eeKeyHex: ByteArray,
        sinceRevision: Long,
        waitMs: Int,
    ): ByteArray

    @JvmStatic external fun nativeServerAccountLogout(
        serverAddress: ByteArray,
        sessionToken: ByteArray,
    )

    @JvmStatic external fun nativeServerAccountDeleteSelf(
        serverAddress: ByteArray,
        sessionToken: ByteArray,
        username: ByteArray,
        currentPassword: ByteArray,
    ): ByteArray

    @JvmStatic external fun nativeServerAccountUnbindDevice(
        serverAddress: ByteArray,
        sessionToken: ByteArray,
        deviceId: ByteArray,
    ): Boolean

    @JvmStatic external fun nativeServerAccountProbePublicInfo(
        rawServerInput: ByteArray,
    ): ByteArray

    private fun parseAuthResultJson(bytes: ByteArray): ServerAccountAuthResult {
        val text = try {
            String(bytes, Charsets.UTF_8)
        } finally {
            bytes.fill(0)
        }
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ServerAccountAuthResult(errorMessage = "解析服务器认证响应失败")
        return ServerAccountAuthResult(
            ok = obj.optBoolean("ok", false),
            useTls = obj.optBoolean("use_tls", true),
            serverHost = obj.optString("server_host", ""),
            httpsPort = obj.optInt("https_port", 443),
            udpPort = obj.optInt("udp_port", 36881),
            httpsAddress = obj.optString("https_address", ""),
            udpServerAddress = obj.optString("udp_server_address", ""),
            userId = obj.optLong("user_id", 0L),
            username = obj.optString("username", ""),
            role = obj.optString("role", ""),
            sessionToken = obj.optString("session_token", ""),
            signalToken = obj.optString("signal_token", ""),
            accountE2eeKeyHex = obj.optString("account_e2ee_key_hex", ""),
            effectiveMaxKbps = obj.optInt("effective_max_kbps", 0),
            errorCode = obj.optString("error_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun serverAccountAuthenticate(
        rawServerInput: String,
        isRegister: Boolean,
        usernameOrEmail: String,
        password: String,
        inviteCode: String,
        emailCode: String = "",
    ): ServerAccountAuthResult {
        val srvBytes = rawServerInput.toByteArray(Charsets.UTF_8)
        val userBytes = usernameOrEmail.toByteArray(Charsets.UTF_8)
        val pwdBytes = password.toByteArray(Charsets.UTF_8)
        val invBytes = inviteCode.toByteArray(Charsets.UTF_8)
        val codeBytes = emailCode.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountAuthenticate(srvBytes, isRegister, userBytes, pwdBytes, invBytes, codeBytes)
        } finally {
            srvBytes.fill(0)
            pwdBytes.fill(0)
            invBytes.fill(0)
            codeBytes.fill(0)
        }
        return parseAuthResultJson(out)
    }

    fun serverAccountSendEmailCode(
        rawServerInput: String,
        email: String,
        inviteCode: String = "",
    ): ServerSendCodeResult {
        val srvBytes = rawServerInput.toByteArray(Charsets.UTF_8)
        val emailBytes = email.toByteArray(Charsets.UTF_8)
        val invBytes = inviteCode.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountSendEmailCode(srvBytes, emailBytes, invBytes)
        } finally {
            srvBytes.fill(0)
            emailBytes.fill(0)
            invBytes.fill(0)
        }
        val text = String(out, Charsets.UTF_8)
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ServerSendCodeResult(errorMessage = "解析验证码发送响应失败")
        return ServerSendCodeResult(
            ok = obj.optBoolean("ok", false),
            cooldownSec = obj.optInt("cooldown_sec", 60),
            errorCode = obj.optString("error_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun serverAccountProbePublicInfo(
        rawServerInput: String,
    ): ServerPublicInfoResult {
        val srvBytes = rawServerInput.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountProbePublicInfo(srvBytes)
        } finally {
            srvBytes.fill(0)
        }
        val text = String(out, Charsets.UTF_8)
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ServerPublicInfoResult(errorMessage = "解析服务器状态失败")
        return ServerPublicInfoResult(
            ok = obj.optBoolean("ok", false),
            useTls = obj.optBoolean("use_tls", true),
            serverHost = obj.optString("server_host", ""),
            httpsPort = obj.optInt("https_port", 443),
            udpPort = obj.optInt("udp_port", 36881),
            httpsAddress = obj.optString("https_address", ""),
            serverVersion = obj.optString("server_version", ""),
            registrationMode = obj.optString("registration_mode", ""),
            emailVerificationEnabled = obj.optBoolean("email_verification_enabled", false),
            bundleInviteCode = obj.optString("bundle_invite_code", ""),
            errorCode = obj.optString("error_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun serverAccountVerifySession(
        serverAddress: String,
        sessionToken: String,
        savedE2eeKeyHex: String,
    ): ServerAccountAuthResult {
        val addrBytes = serverAddress.toByteArray(Charsets.UTF_8)
        val sessBytes = sessionToken.toByteArray(Charsets.UTF_8)
        val e2eeBytes = savedE2eeKeyHex.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountVerifySession(addrBytes, sessBytes, e2eeBytes)
        } finally {
            sessBytes.fill(0)
            e2eeBytes.fill(0)
        }
        return parseAuthResultJson(out)
    }

    fun serverAccountPollDevices(
        serverAddress: String,
        sessionToken: String,
        accountE2eeKeyHex: String,
        sinceRevision: Long,
        waitMs: Int,
    ): ServerAccountDevicesPollResult {
        val addrBytes = serverAddress.toByteArray(Charsets.UTF_8)
        val sessBytes = sessionToken.toByteArray(Charsets.UTF_8)
        val e2eeBytes = accountE2eeKeyHex.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountPollDevices(addrBytes, sessBytes, e2eeBytes, sinceRevision, waitMs)
        } finally {
            sessBytes.fill(0)
            e2eeBytes.fill(0)
        }
        val text = try {
            String(out, Charsets.UTF_8)
        } finally {
            out.fill(0)
        }
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ServerAccountDevicesPollResult(errorMessage = "解析在线设备列表失败")
        val arr = obj.optJSONArray("devices")
        val list = buildList {
            if (arr != null) {
                for (i in 0 until arr.length()) {
                    val d = arr.optJSONObject(i) ?: continue
                    val id = d.optString("device_id", "")
                    if (id.isEmpty()) continue
                    add(
                        ServerAccountDeviceItem(
                            deviceId = id,
                            hostName = d.optString("host_name", ""),
                            osPlatform = d.optString("os_platform", "windows"),
                            certFpHex = d.optString("cert_fp_hex", ""),
                            unsealedOwnerSecret = d.optString("unsealed_owner_secret", ""),
                            online = d.optBoolean("online", false),
                            busy = d.optBoolean("busy", false),
                            lastIp = d.optString("last_ip", ""),
                            lastSeenEpochSec = d.optLong("last_seen_epoch_sec", 0L),
                        ),
                    )
                }
            }
        }
        return ServerAccountDevicesPollResult(
            ok = obj.optBoolean("ok", false),
            unauthorized = obj.optBoolean("unauthorized", false),
            revision = obj.optLong("revision", 0L),
            devices = list,
            errorCode = obj.optString("error_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun serverAccountLogout(
        serverAddress: String,
        sessionToken: String,
    ) {
        val addrBytes = serverAddress.toByteArray(Charsets.UTF_8)
        val sessBytes = sessionToken.toByteArray(Charsets.UTF_8)
        try {
            nativeServerAccountLogout(addrBytes, sessBytes)
        } finally {
            sessBytes.fill(0)
        }
    }

    fun serverAccountDeleteSelf(
        serverAddress: String,
        sessionToken: String,
        username: String,
        currentPassword: String,
    ): ServerBasicActionResult {
        val addrBytes = serverAddress.toByteArray(Charsets.UTF_8)
        val sessBytes = sessionToken.toByteArray(Charsets.UTF_8)
        val userBytes = username.toByteArray(Charsets.UTF_8)
        val pwdBytes = currentPassword.toByteArray(Charsets.UTF_8)
        val out = try {
            nativeServerAccountDeleteSelf(addrBytes, sessBytes, userBytes, pwdBytes)
        } finally {
            sessBytes.fill(0)
            pwdBytes.fill(0)
        }
        val text = String(out, Charsets.UTF_8)
        val obj = runCatching { JSONObject(text) }.getOrNull()
            ?: return ServerBasicActionResult(errorMessage = "解析注销响应失败")
        return ServerBasicActionResult(
            ok = obj.optBoolean("ok", false),
            errorCode = obj.optString("error_code", ""),
            errorMessage = obj.optString("error_message", ""),
        )
    }

    fun serverAccountUnbindDevice(
        serverAddress: String,
        sessionToken: String,
        deviceId: String,
    ): Boolean {
        val addrBytes = serverAddress.toByteArray(Charsets.UTF_8)
        val sessBytes = sessionToken.toByteArray(Charsets.UTF_8)
        val idBytes = deviceId.toByteArray(Charsets.UTF_8)
        return try {
            nativeServerAccountUnbindDevice(addrBytes, sessBytes, idBytes)
        } finally {
            sessBytes.fill(0)
        }
    }

    fun getStats(handle: Long): SessionStatsSnapshot {
        val nums = LongArray(25)
        val strs = nativeGetStats(handle, nums) ?: return SessionStatsSnapshot()
        return SessionStatsSnapshot(
            connected = nums[0] != 0L,
            rttUs = nums[1],
            lossPermille = nums[2].toInt(),
            negotiatedCodec = nums[3].toInt(),
            connectionMode = nums[4].toInt(),
            targetBitrateKbps = nums[5].toInt(),
            commonFormatMask = nums[6].toInt(),
            remoteInputBlocked = nums[7] != 0L,
            remoteInputBlockReason = nums[8].toInt(),
            remoteInputBlockRemainingMs = nums[9].toInt(),
            frameWidth = nums[10].toInt(),
            frameHeight = nums[11].toInt(),
            fps = nums[12] / 10f,
            lastErrorCode = nums[13].toInt(),
            activeDisplayIndex = nums[14].toInt(),
            displayCount = nums[15].toInt(),
            rxBitrateKbps = nums[16].toInt(),
            abrDisabled = nums[17] != 0L,
            displayModesSerial = nums[18].toInt(),
            remoteLocked = nums[19] != 0L,
            remoteCanUnlock = nums[20] != 0L,
            unlockResultSerial = nums[21].toInt(),
            unlockResultStatus = nums[22].toInt(),
            privacyScreenSupported = nums[23] != 0L,
            privacyScreenEnabled = nums[24] != 0L,
            peerDeviceId = strs.getOrNull(0)?.toString(Charsets.UTF_8) ?: "",
            peerCertFingerprint = strs.getOrNull(1)?.toString(Charsets.UTF_8) ?: "",
            peerHostName = strs.getOrNull(2)?.toString(Charsets.UTF_8) ?: "",
            peerPlatform = strs.getOrNull(3)?.toString(Charsets.UTF_8) ?: "",
            lastErrorText = strs.getOrNull(4)?.toString(Charsets.UTF_8) ?: "",
        )
    }

    fun unlockRemote(handle: Long, kind: Int, plainSecret: String, sendSas: Boolean): Int {
        val bytes = if (plainSecret.isNotEmpty()) plainSecret.toByteArray(Charsets.UTF_8) else null
        return try {
            nativeUnlockRemote(handle, kind, bytes, sendSas)
        } finally {
            bytes?.fill(0)
        }
    }

    fun getDisplayModes(handle: Long): DisplayModesSnapshot {
        val meta = IntArray(3)
        val raw = nativeGetDisplayModes(handle, meta) ?: return DisplayModesSnapshot()
        return DisplayModesSnapshot.fromFlatIntArray(raw, meta)
    }

    fun getDisplays(handle: Long): Pair<Int, List<DisplayItem>> {
        val activeArr = IntArray(1)
        val raw = nativeGetDisplays(handle, activeArr) ?: return 0 to emptyList()
        val list = raw.mapNotNull { bytes ->
            val line = bytes.toString(Charsets.UTF_8)
            val parts = line.split('|', limit = 5)
            if (parts.size < 5) null
            else DisplayItem(
                index = parts[0].toIntOrNull() ?: 0,
                width = parts[1].toIntOrNull() ?: 0,
                height = parts[2].toIntOrNull() ?: 0,
                primary = parts[3] != "0",
                name = parts[4],
            )
        }
        return activeArr[0] to list
    }

    fun pollCursor(handle: Long, lastSerial: Long, rgbaScratch: ByteArray): RemoteCursorUpdate? {
        val meta = LongArray(10)
        if (!nativePollCursor(handle, lastSerial, meta, rgbaScratch)) return null
        val hasShape = meta[4] != 0L
        val w = meta[5].toInt()
        val h = meta[6].toInt()
        val bytes = w * h * 4
        val copy = if (hasShape && bytes > 0 && bytes <= rgbaScratch.size) rgbaScratch.copyOf(bytes) else null
        return RemoteCursorUpdate(
            serial = meta[0],
            visible = meta[1] != 0L,
            x = meta[2].toInt(),
            y = meta[3].toInt(),
            hasShape = hasShape && copy != null,
            width = w,
            height = h,
            hotspotX = meta[7].toInt(),
            hotspotY = meta[8].toInt(),
            relativeMode = meta[9] != 0L,
            rgba = copy,
        )
    }

    fun sendClipboardText(handle: Long, text: String): Int {
        return nativeSendClipboardText(handle, text.toByteArray(Charsets.UTF_8))
    }

    fun pollClipboard(handle: Long, lastSerial: Long): ClipboardUpdate? {
        val serialArr = LongArray(1)
        val bytes = nativePollClipboardText(handle, lastSerial, serialArr) ?: return null
        return ClipboardUpdate(serial = serialArr[0], text = bytes.toString(Charsets.UTF_8))
    }

    fun agentSend(handle: Long, kind: Int, payloadUtf8: String): Int {
        return nativeAgentSend(handle, kind, payloadUtf8.toByteArray(Charsets.UTF_8))
    }

    fun agentRecv(handle: Long): AgentTunnelFrame? {
        val kindArr = IntArray(1)
        val payload = nativeAgentRecv(handle, kindArr) ?: return null
        return AgentTunnelFrame(kind = kindArr[0], payloadUtf8 = String(payload, Charsets.UTF_8))
    }

    fun errorMessage(
        code: Int,
        rawDetail: String = "",
        directIp: Boolean = false,
        authenticated: Boolean = false,
        pathSwitching: Boolean = false,
        switchingToRelay: Boolean = false,
    ): String = PlayfastClientNative.classifySessionFailure(
        errorCode = code,
        rawDetail = rawDetail,
        directIp = directIp,
        authenticated = authenticated,
        pathSwitching = pathSwitching,
        switchingToRelay = switchingToRelay,
    ).userMessage
}
