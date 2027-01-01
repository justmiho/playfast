package com.playfast.android.data

import android.content.Context
import com.playfast.android.nativebridge.ParsedServerBundle
import com.playfast.android.nativebridge.PlayfastClientNative

data class ServerPreferences(
    val serverMode: Boolean = true,
    val serverHost: String = "",
    val httpsPort: Int = 443,
    val udpPort: Int = 36881,
    val httpsAddress: String = "",
    val udpServerAddress: String = "",
    val accountUsername: String = "",
    val accountRole: String = "",
    val encryptedSessionToken: String = "",
    val encryptedSignalToken: String = "",
    val encryptedAccountE2eeKeyHex: String = "",
    val forceRelay: Boolean = false,
    val defaultTouchpadMode: Boolean = true,
    val defaultMuted: Boolean = false,
    val themeMode: String = "system", // system | light | dark
    val resolutionMode: String = "native", // native | adaptive | cap_2160p | cap_1440p | cap_1080p | cap_720p
    val bitrateMode: String = "auto", // auto | fixed
    val bitrateKbps: Int = 20000,
    val updateSourceId: String = "github", // github | ghfast | ghproxy | custom
    val customUpdateUrl: String = "",
) {
    val isAccountLoggedIn: Boolean
        get() = serverHost.isNotBlank() &&
            udpServerAddress.isNotBlank() &&
            accountUsername.isNotBlank() &&
            encryptedSessionToken.isNotEmpty() &&
            encryptedSignalToken.isNotEmpty()

    val gatewayAddress: String
        get() = httpsAddress.ifBlank { serverHost }

    val displayServerAddress: String
        get() = httpsAddress.ifBlank { serverHost.ifBlank { udpServerAddress } }

    val hasConfiguredServer: Boolean
        get() = displayServerAddress.trim().isNotEmpty()
}

object ServerBundleParser {
    fun parseBundle(raw: String, defaultPort: Int = 443): ParsedServerBundle =
        PlayfastClientNative.parseServerBundle(raw, defaultPort)

    fun normalizeEmail(raw: String): String =
        PlayfastClientNative.normalizeAccountEmail(raw)

    fun normalizeUsername(raw: String): String =
        PlayfastClientNative.normalizeAccountUsername(raw)

    fun isValidPassword(raw: String): Boolean =
        PlayfastClientNative.isValidAccountPasswordStr(raw)

    fun normalizeEmailCode(raw: String): String =
        PlayfastClientNative.normalizeEmailVerificationCode(raw)
}

class ServerPreferencesRepository(context: Context) {
    private val prefs = context.getSharedPreferences("playfast_server_prefs", Context.MODE_PRIVATE)

    fun load(): ServerPreferences = ServerPreferences(
        serverMode = prefs.getBoolean("server_mode", true),
        serverHost = prefs.getString("account_server_host", "") ?: "",
        httpsPort = prefs.getInt("account_https_port", 443).takeIf { it in 1..65535 } ?: 443,
        udpPort = prefs.getInt("account_udp_port", 36881).takeIf { it in 1..65535 } ?: 36881,
        httpsAddress = prefs.getString("account_https_addr", "") ?: "",
        udpServerAddress = prefs.getString("account_udp_addr", "") ?: "",
        accountUsername = prefs.getString("account_username", "") ?: "",
        accountRole = prefs.getString("account_role", "") ?: "",
        encryptedSessionToken = prefs.getString("account_session_token_enc", "") ?: "",
        encryptedSignalToken = prefs.getString("account_signal_token_enc", "") ?: "",
        encryptedAccountE2eeKeyHex = prefs.getString("account_e2ee_key_enc", "") ?: "",
        forceRelay = prefs.getBoolean("force_relay", false),
        defaultTouchpadMode = prefs.getBoolean("default_touchpad_mode", true),
        defaultMuted = prefs.getBoolean("default_muted", false),
        themeMode = prefs.getString("theme_mode", "system") ?: "system",
        resolutionMode = PlayfastClientNative.normalizeResolutionModeStr(
            prefs.getString("resolution_mode", "native") ?: "native",
        ),
        bitrateMode = PlayfastClientNative.normalizeBitrateModeStr(
            prefs.getString("bitrate_mode", "auto") ?: "auto",
        ),
        bitrateKbps = PlayfastClientNative.clampStreamBitrateKbps(prefs.getInt("bitrate_kbps", 20000)),
        updateSourceId = prefs.getString("update_source_id", "github") ?: "github",
        customUpdateUrl = prefs.getString("custom_update_url", "") ?: "",
    )

    fun saveAccountAuth(
        serverHost: String,
        httpsPort: Int,
        udpPort: Int,
        httpsAddress: String,
        udpServerAddress: String,
        username: String,
        role: String,
        plainSessionToken: String,
        plainSignalToken: String,
        plainAccountE2eeKeyHex: String,
    ): ServerPreferences? {
        val encSession = KeystoreCrypto.encrypt(plainSessionToken)
        val encSignal = KeystoreCrypto.encrypt(plainSignalToken)
        val encE2ee = if (plainAccountE2eeKeyHex.isNotEmpty()) KeystoreCrypto.encrypt(plainAccountE2eeKeyHex) else ""
        if (encSession.isEmpty() || encSignal.isEmpty() || (plainAccountE2eeKeyHex.isNotEmpty() && encE2ee.isEmpty())) {
            return null
        }
        prefs.edit()
            .putBoolean("server_mode", true)
            .putString("account_server_host", serverHost.trim())
            .putInt("account_https_port", httpsPort.takeIf { it in 1..65535 } ?: 443)
            .putInt("account_udp_port", udpPort.takeIf { it in 1..65535 } ?: 36881)
            .putString("account_https_addr", httpsAddress.trim())
            .putString("account_udp_addr", udpServerAddress.trim())
            .putString("account_username", username.trim())
            .putString("account_role", role.trim())
            .putString("account_session_token_enc", encSession)
            .putString("account_signal_token_enc", encSignal)
            .putString("account_e2ee_key_enc", encE2ee)
            .remove("account_pinned_spki_fp")
            .remove("custom_server_addr")
            .remove("custom_server_key_enc")
            .apply()
        return load()
    }

    fun refreshVerifiedSession(
        udpPort: Int,
        udpServerAddress: String,
        role: String,
        plainSignalToken: String,
    ): ServerPreferences {
        val ed = prefs.edit()
        if (udpPort in 1..65535) ed.putInt("account_udp_port", udpPort)
        if (udpServerAddress.isNotBlank()) ed.putString("account_udp_addr", udpServerAddress.trim())
        if (role.isNotBlank()) ed.putString("account_role", role.trim())
        if (plainSignalToken.isNotBlank()) {
            val encSignal = KeystoreCrypto.encrypt(plainSignalToken)
            if (encSignal.isNotEmpty()) {
                ed.putString("account_signal_token_enc", encSignal)
            }
        }
        ed.apply()
        return load()
    }

    fun clearAccountSession(keepHost: Boolean = true): ServerPreferences {
        val ed = prefs.edit()
            .putString("account_username", "")
            .putString("account_role", "")
            .putString("account_session_token_enc", "")
            .putString("account_signal_token_enc", "")
            .putString("account_e2ee_key_enc", "")
            .remove("account_pinned_spki_fp")
            .remove("custom_server_addr")
            .remove("custom_server_key_enc")
        if (!keepHost) {
            ed.putString("account_server_host", "")
                .putString("account_https_addr", "")
                .putString("account_udp_addr", "")
        }
        ed.apply()
        return load()
    }

    fun saveServerEndpoint(
        serverHost: String,
        httpsPort: Int,
        udpPort: Int,
        httpsAddress: String,
        udpServerAddress: String,
    ): ServerPreferences {
        prefs.edit()
            .putBoolean("server_mode", true)
            .putString("account_server_host", serverHost.trim())
            .putInt("account_https_port", httpsPort.takeIf { it in 1..65535 } ?: 443)
            .putInt("account_udp_port", udpPort.takeIf { it in 1..65535 } ?: 36881)
            .putString("account_https_addr", httpsAddress.trim())
            .putString("account_udp_addr", udpServerAddress.trim())
            .apply()
        return load()
    }

    fun saveServerMode(serverMode: Boolean): ServerPreferences {
        prefs.edit().putBoolean("server_mode", serverMode).apply()
        return load()
    }

    fun saveUpdateSource(sourceId: String, customUrl: String): ServerPreferences {
        val normSource = when (sourceId.trim().lowercase()) {
            "ghfast" -> "ghfast"
            "ghproxy" -> "ghproxy"
            "custom" -> "custom"
            else -> "github"
        }
        prefs.edit()
            .putString("update_source_id", normSource)
            .putString("custom_update_url", customUrl.trim())
            .apply()
        return load()
    }

    fun saveThemeMode(mode: String): ServerPreferences {
        val normTheme = when (mode.trim().lowercase()) {
            "light" -> "light"
            "dark" -> "dark"
            else -> "system"
        }
        prefs.edit().putString("theme_mode", normTheme).apply()
        return load()
    }

    fun saveStreamDefaults(resolutionMode: String, bitrateMode: String, bitrateKbps: Int): ServerPreferences {
        val normRes = PlayfastClientNative.normalizeResolutionModeStr(resolutionMode)
        val normBr = PlayfastClientNative.normalizeBitrateModeStr(bitrateMode)
        val clamped = PlayfastClientNative.clampStreamBitrateKbps(bitrateKbps)
        prefs.edit()
            .putString("resolution_mode", normRes)
            .putString("bitrate_mode", normBr)
            .putInt("bitrate_kbps", clamped)
            .apply()
        return load()
    }

    fun saveControlDefaults(defaultTouchpadMode: Boolean, defaultMuted: Boolean): ServerPreferences {
        prefs.edit()
            .putBoolean("default_touchpad_mode", defaultTouchpadMode)
            .putBoolean("default_muted", defaultMuted)
            .apply()
        return load()
    }

    fun saveForceRelay(forceRelay: Boolean): ServerPreferences {
        prefs.edit().putBoolean("force_relay", forceRelay).apply()
        return load()
    }

    fun decryptSessionToken(prefsSnapshot: ServerPreferences = load()): String =
        KeystoreCrypto.decrypt(prefsSnapshot.encryptedSessionToken)

    fun decryptSignalToken(prefsSnapshot: ServerPreferences = load()): String =
        KeystoreCrypto.decrypt(prefsSnapshot.encryptedSignalToken)

    fun decryptAccountE2eeKeyHex(prefsSnapshot: ServerPreferences = load()): String =
        KeystoreCrypto.decrypt(prefsSnapshot.encryptedAccountE2eeKeyHex)
}
