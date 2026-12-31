package com.playfast.android.data

import android.content.Context
import com.playfast.android.nativebridge.PlayfastClientNative

data class ServerPreferences(
    val serverMode: Boolean = true,
    val customServerAddress: String = "",
    val encryptedCustomServerKey: String = "",
    val forceRelay: Boolean = false,
    val defaultTouchpadMode: Boolean = true,
    val defaultMuted: Boolean = false,
    val themeMode: String = "system", // system | light | dark
    val updateSourceId: String = "github", // github | ghfast | ghproxy | custom
    val customUpdateUrl: String = "",
) {
    val hasCustomServer: Boolean get() = customServerAddress.isNotBlank() && encryptedCustomServerKey.isNotEmpty()
}

object ServerAddressParser {
    /**
     * 解析 "<server_key>@<host[:port]>" 快捷粘贴格式并校验密钥（由 C++20 playfast::client_common / server_key.h 统一实现）。
     */
    fun splitKeyAndAddress(raw: String): Pair<String, String> {
        val bytes = PlayfastClientNative.utf8Bytes(raw)
        return try {
            val pair = PlayfastClientNative.splitServerKeyAndAddress(bytes)
            val key = PlayfastClientNative.fromUtf8Bytes(pair[0])
            val addr = PlayfastClientNative.fromUtf8Bytes(pair[1])
            pair[0].fill(0)
            key to addr
        } finally {
            bytes.fill(0)
        }
    }

    fun isValidServerKey(key: String): Boolean {
        val bytes = PlayfastClientNative.utf8Bytes(key)
        return try {
            PlayfastClientNative.isValidServerKey(bytes)
        } finally {
            bytes.fill(0)
        }
    }
}

class ServerPreferencesRepository(context: Context) {
    private val prefs = context.getSharedPreferences("playfast_server_prefs", Context.MODE_PRIVATE)

    fun load(): ServerPreferences = ServerPreferences(
        serverMode = prefs.getBoolean("server_mode", true),
        customServerAddress = prefs.getString("custom_server_addr", "") ?: "",
        encryptedCustomServerKey = prefs.getString("custom_server_key_enc", "") ?: "",
        forceRelay = prefs.getBoolean("force_relay", false),
        defaultTouchpadMode = prefs.getBoolean("default_touchpad_mode", true),
        defaultMuted = prefs.getBoolean("default_muted", false),
        themeMode = prefs.getString("theme_mode", "system") ?: "system",
        updateSourceId = prefs.getString("update_source_id", "github") ?: "github",
        customUpdateUrl = prefs.getString("custom_update_url", "") ?: "",
    )

    fun save(
        serverMode: Boolean,
        customAddressOrBundle: String,
        plainCustomKey: String,
        clearCustomServer: Boolean,
        forceRelay: Boolean,
        defaultTouchpadMode: Boolean,
        defaultMuted: Boolean,
        themeMode: String = load().themeMode,
        updateSourceId: String = load().updateSourceId,
        customUpdateUrl: String = load().customUpdateUrl,
    ): ServerPreferences {
        val current = load()
        val (embeddedKey, parsedAddr) = ServerAddressParser.splitKeyAndAddress(customAddressOrBundle)
        val effectiveAddr = if (clearCustomServer) "" else parsedAddr
        val effectivePlainKey = if (clearCustomServer) "" else embeddedKey.ifEmpty { plainCustomKey.trim() }
        val encKey = when {
            clearCustomServer -> ""
            effectivePlainKey.isNotEmpty() -> KeystoreCrypto.encrypt(effectivePlainKey)
            effectiveAddr.isNotEmpty() -> current.encryptedCustomServerKey
            else -> ""
        }
        val normTheme = when (themeMode.trim().lowercase()) {
            "light" -> "light"
            "dark" -> "dark"
            else -> "system"
        }
        val normSource = when (updateSourceId.trim().lowercase()) {
            "ghfast" -> "ghfast"
            "ghproxy" -> "ghproxy"
            "custom" -> "custom"
            else -> "github"
        }
        prefs.edit()
            .putBoolean("server_mode", serverMode)
            .putString("custom_server_addr", effectiveAddr)
            .putString("custom_server_key_enc", encKey)
            .putBoolean("force_relay", forceRelay)
            .putBoolean("default_touchpad_mode", defaultTouchpadMode)
            .putBoolean("default_muted", defaultMuted)
            .putString("theme_mode", normTheme)
            .putString("update_source_id", normSource)
            .putString("custom_update_url", customUpdateUrl.trim())
            .apply()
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

    fun decryptCustomServerKey(prefsSnapshot: ServerPreferences = load()): String {
        return KeystoreCrypto.decrypt(prefsSnapshot.encryptedCustomServerKey)
    }
}
