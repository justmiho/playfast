package com.playfast.android

import com.playfast.android.nativebridge.PlayfastClientNative
import com.playfast.android.nativebridge.PlayfastNative
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SessionErrorLogicTest {
    @Test
    fun busyErrorExplainsConcurrentControllerLimitWithoutInvalidatingCode() {
        val info = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_BUSY,
            rawDetail = "remote host is busy",
            directIp = false,
            authenticated = false,
        )
        assertEquals("busy", info.category)
        assertFalse(info.shouldInvalidateSavedCode)
        assertTrue(info.userMessage.contains("其他远控端控制"))
        assertTrue(info.userMessage.contains("无需重新配对"))
    }

    @Test
    fun signalingAndTimeoutFailuresDistinguishRootCause() {
        val offline = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_CONNECTION,
            rawDetail = "signaling rejected connection to device 482913075: offline",
        )
        assertEquals("offline", offline.category)
        assertTrue(offline.userMessage.contains("不在线"))

        val sigTimeout = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_CONNECTION,
            rawDetail = "signaling server 1.2.3.4:36881 did not respond",
        )
        assertEquals("signaling_timeout", sigTimeout.category)
        assertTrue(sigTimeout.userMessage.contains("信令服务器无响应"))

        val relayUnbound = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_CONNECTION,
            rawDetail = "QUIC handshake timed out (no direct or relay response; relay unbound)",
        )
        assertEquals("handshake_timeout", relayUnbound.category)
        assertTrue(relayUnbound.userMessage.contains("其他远控端控制"))
    }

    @Test
    fun authRateLimitDoesNotInvalidateSavedCodeWhileWrongCodeDoes() {
        val limited = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_AUTH,
            rawDetail = "too many failed authentication attempts; try again later",
        )
        assertEquals("rate_limited", limited.category)
        assertFalse(limited.shouldInvalidateSavedCode)

        val wrong = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_AUTH,
            rawDetail = "invalid access code",
            directIp = false,
        )
        assertEquals("auth_failed", wrong.category)
        assertTrue(wrong.shouldInvalidateSavedCode)
    }

    @Test
    fun hostDisconnectAfterAuthenticationReportsClearReason() {
        val info = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_CONNECTION,
            rawDetail = "disconnected by host",
            authenticated = true,
        )
        assertEquals("host_disconnected", info.category)
        assertTrue(info.userMessage.contains("对方主动断开"))
    }

    @Test
    fun parseSessionFailureJsonFallsBackSafelyOnMalformedPayload() {
        val malformed = PlayfastClientNative.parseSessionFailureJson("{not-valid-json", PlayfastNative.PF_ERR_CONNECTION)
        assertEquals("internal", malformed.category)
        assertFalse(malformed.shouldInvalidateSavedCode)
        assertTrue(malformed.userMessage.contains("${PlayfastNative.PF_ERR_CONNECTION}"))

        val empty = PlayfastClientNative.parseSessionFailureJson("", PlayfastNative.PF_ERR_AUTH)
        assertEquals("internal", empty.category)
        assertFalse(empty.shouldInvalidateSavedCode)
        assertTrue(empty.userMessage.contains("${PlayfastNative.PF_ERR_AUTH}"))

        val valid = PlayfastClientNative.parseSessionFailureJson(
            """{"category":"auth_failed","userMessage":"配对码错误","shouldInvalidateSavedCode":true}""",
            PlayfastNative.PF_ERR_AUTH,
        )
        assertEquals("auth_failed", valid.category)
        assertEquals("配对码错误", valid.userMessage)
        assertTrue(valid.shouldInvalidateSavedCode)
    }

    @Test
    fun invalidServerKeyAndAddressReportTargetedGuidance() {
        val badKey = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_INVALID_ARGUMENT,
            rawDetail = "missing or invalid server key (expected pfk_ followed by 32 letters or digits)",
        )
        assertEquals("invalid_server_key", badKey.category)
        assertFalse(badKey.shouldInvalidateSavedCode)
        assertTrue(badKey.userMessage.contains("pfk_"))

        val badAddr = PlayfastClientNative.classifySessionFailure(
            errorCode = PlayfastNative.PF_ERR_INVALID_ARGUMENT,
            rawDetail = "invalid server port",
        )
        assertEquals("invalid_server_address", badAddr.category)
        assertTrue(badAddr.userMessage.contains("服务器地址"))
    }
}
