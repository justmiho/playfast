package com.playfast.android.data

import android.content.Context
import com.playfast.android.nativebridge.PlayfastClientNative
import org.json.JSONArray
import org.json.JSONObject

data class SavedDevice(
    val deviceId: String,
    val hostName: String = "",
    val platform: String = "windows",
    val certFingerprint: String = "",
    val lastConnectedEpochMs: Long = 0L,
    val encryptedAccessCode: String = "",
    val preferredCodec: Int = 0,
    val lastDirectAddress: String = "",
    val encryptedUnlockSecret: String = "",
    val unlockKind: String = "password",
    val autoUnlock: Boolean = true,
    val sameAccount: Boolean = false,
    val online: Boolean = false,
    val busy: Boolean = false,
    val unsealedOwnerSecret: String = "",
) {
    val hasSavedCode: Boolean get() = encryptedAccessCode.isNotEmpty()
    val hasUnlockSecret: Boolean get() = encryptedUnlockSecret.isNotEmpty()
    val canOneClickConnect: Boolean get() = (sameAccount && unsealedOwnerSecret.isNotEmpty()) || hasSavedCode
    val formattedId: String get() = DeviceHistoryLogic.formatDeviceId(deviceId)
}

/**
 * Thin Kotlin wrapper backed by C++20 playfast::client_common (via PlayfastClientNative JNI).
 * Keeps Android Keystore encryption and SharedPreferences persistence on the native Android shell.
 */
object DeviceHistoryLogic {
    const val MAX_DEVICES = 32

    fun isValidDeviceId(raw: String): Boolean =
        PlayfastClientNative.isValidDeviceIdInput(PlayfastClientNative.utf8Bytes(raw))

    fun normalizeDeviceId(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(PlayfastClientNative.normalizeDeviceId(PlayfastClientNative.utf8Bytes(raw)))

    fun isValidAccessCode(raw: String): Boolean {
        val bytes = PlayfastClientNative.utf8Bytes(raw)
        return try {
            PlayfastClientNative.isValidAccessCode(bytes)
        } finally {
            bytes.fill(0)
        }
    }

    fun isValidUnlockSecret(raw: String): Boolean {
        val bytes = PlayfastClientNative.utf8Bytes(raw)
        return try {
            PlayfastClientNative.isValidUnlockSecret(bytes)
        } finally {
            bytes.fill(0)
        }
    }

    fun normalizeUnlockKind(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeUnlockKind(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun isValidFingerprint(raw: String): Boolean =
        PlayfastClientNative.isValidFingerprint(PlayfastClientNative.utf8Bytes(raw))

    fun formatDeviceId(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(PlayfastClientNative.formatDeviceId(PlayfastClientNative.utf8Bytes(raw)))

    fun normalizePlatform(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizePlatform(
                PlayfastClientNative.utf8Bytes(raw),
                PlayfastClientNative.utf8Bytes("windows"),
            ),
        )

    private fun toJsonBytes(list: List<SavedDevice>): ByteArray {
        val arr = JSONArray()
        list.forEach { d ->
            arr.put(
                JSONObject().apply {
                    put("id", d.deviceId)
                    put("hostName", d.hostName)
                    put("platform", d.platform)
                    put("fingerprint", d.certFingerprint)
                    put("lastConnected", d.lastConnectedEpochMs)
                    put("encCode", d.encryptedAccessCode)
                    put("preferredCodec", d.preferredCodec)
                    put("directAddr", d.lastDirectAddress)
                    put("encUnlock", d.encryptedUnlockSecret)
                    put("unlockKind", d.unlockKind)
                    put("autoUnlock", d.autoUnlock)
                },
            )
        }
        return PlayfastClientNative.utf8Bytes(arr.toString())
    }

    private fun fromJsonBytes(bytes: ByteArray): List<SavedDevice> {
        val text = PlayfastClientNative.fromUtf8Bytes(bytes)
        val arr = runCatching { JSONArray(text) }.getOrNull() ?: return emptyList()
        return buildList {
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                val id = o.optString("id")
                if (id.isEmpty()) continue
                add(
                    SavedDevice(
                        deviceId = id,
                        hostName = o.optString("hostName"),
                        platform = o.optString("platform", "windows"),
                        certFingerprint = o.optString("fingerprint"),
                        lastConnectedEpochMs = o.optLong("lastConnected", 0L),
                        encryptedAccessCode = o.optString("encCode"),
                        preferredCodec = o.optInt("preferredCodec", 0),
                        lastDirectAddress = o.optString("directAddr"),
                        encryptedUnlockSecret = o.optString("encUnlock"),
                        unlockKind = o.optString("unlockKind", "password"),
                        autoUnlock = o.optBoolean("autoUnlock", true),
                    ),
                )
            }
        }
    }

    fun upsertConfirmed(
        existing: List<SavedDevice>,
        deviceId: String,
        hostName: String,
        platform: String,
        certFingerprint: String,
        encryptedAccessCode: String,
        nowMs: Long,
        preferredCodec: Int = 0,
        directAddress: String = "",
    ): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistoryUpsertJson(
            listJson = toJsonBytes(existing),
            deviceId = PlayfastClientNative.utf8Bytes(deviceId),
            hostName = PlayfastClientNative.utf8Bytes(hostName),
            platform = PlayfastClientNative.utf8Bytes(platform),
            certFingerprint = PlayfastClientNative.utf8Bytes(certFingerprint),
            encryptedAccessCode = PlayfastClientNative.utf8Bytes(encryptedAccessCode),
            nowMs = nowMs,
            preferredCodec = preferredCodec,
            directAddress = PlayfastClientNative.utf8Bytes(directAddress),
        )
        return fromJsonBytes(out)
    }

    fun invalidateCode(existing: List<SavedDevice>, deviceId: String): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistoryInvalidateCodeJson(
            listJson = toJsonBytes(existing),
            deviceId = PlayfastClientNative.utf8Bytes(deviceId),
        )
        return fromJsonBytes(out)
    }

    fun remove(existing: List<SavedDevice>, deviceId: String): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistoryRemoveJson(
            listJson = toJsonBytes(existing),
            deviceId = PlayfastClientNative.utf8Bytes(deviceId),
        )
        return fromJsonBytes(out)
    }

    fun normalizeJsonList(rawJson: String): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistoryNormalizeJson(PlayfastClientNative.utf8Bytes(rawJson))
        return fromJsonBytes(out)
    }

    fun setUnlockCredential(
        existing: List<SavedDevice>,
        deviceId: String,
        encryptedUnlockSecret: String,
        unlockKind: String,
        autoUnlock: Boolean,
    ): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistorySetUnlockJson(
            listJson = toJsonBytes(existing),
            deviceId = PlayfastClientNative.utf8Bytes(deviceId),
            encryptedUnlockSecret = PlayfastClientNative.utf8Bytes(encryptedUnlockSecret),
            unlockKind = PlayfastClientNative.utf8Bytes(unlockKind),
            autoUnlock = autoUnlock,
        )
        return fromJsonBytes(out)
    }

    fun clearUnlockCredential(existing: List<SavedDevice>, deviceId: String): List<SavedDevice> {
        val out = PlayfastClientNative.deviceHistoryClearUnlockJson(
            listJson = toJsonBytes(existing),
            deviceId = PlayfastClientNative.utf8Bytes(deviceId),
        )
        return fromJsonBytes(out)
    }
}

class DeviceHistoryRepository(context: Context) {
    private val prefs = context.getSharedPreferences("playfast_device_history", Context.MODE_PRIVATE)

    fun load(): List<SavedDevice> {
        val raw = prefs.getString("devices_json", null) ?: return emptyList()
        return runCatching { DeviceHistoryLogic.normalizeJsonList(raw) }.getOrDefault(emptyList())
    }

    private fun save(list: List<SavedDevice>) {
        val arr = JSONArray()
        list.take(DeviceHistoryLogic.MAX_DEVICES).forEach { d ->
            arr.put(
                JSONObject().apply {
                    put("id", d.deviceId)
                    put("hostName", d.hostName)
                    put("platform", d.platform)
                    put("fingerprint", d.certFingerprint)
                    put("lastConnected", d.lastConnectedEpochMs)
                    put("encCode", d.encryptedAccessCode)
                    put("preferredCodec", d.preferredCodec)
                    put("directAddr", d.lastDirectAddress)
                    put("encUnlock", d.encryptedUnlockSecret)
                    put("unlockKind", d.unlockKind)
                    put("autoUnlock", d.autoUnlock)
                },
            )
        }
        prefs.edit().putString("devices_json", arr.toString()).apply()
    }

    fun confirmConnected(
        deviceId: String,
        plainAccessCode: String,
        hostName: String,
        platform: String,
        certFingerprint: String,
        preferredCodec: Int = 0,
        directAddress: String = "",
    ): List<SavedDevice> {
        val encCode = if (DeviceHistoryLogic.isValidAccessCode(plainAccessCode)) {
            KeystoreCrypto.encrypt(plainAccessCode)
        } else {
            ""
        }
        val next = DeviceHistoryLogic.upsertConfirmed(
            existing = load(),
            deviceId = deviceId,
            hostName = hostName,
            platform = platform,
            certFingerprint = certFingerprint,
            encryptedAccessCode = encCode,
            nowMs = System.currentTimeMillis(),
            preferredCodec = preferredCodec,
            directAddress = directAddress,
        )
        save(next)
        return next
    }

    fun ensureAccountDeviceShell(
        deviceId: String,
        hostName: String,
        platform: String,
        certFingerprint: String,
    ): List<SavedDevice> {
        val cur = load()
        if (!DeviceHistoryLogic.isValidDeviceId(deviceId) || !DeviceHistoryLogic.isValidFingerprint(certFingerprint)) {
            return cur
        }
        val existing = cur.firstOrNull { it.deviceId == DeviceHistoryLogic.normalizeDeviceId(deviceId) }
        if (existing != null &&
            existing.certFingerprint.equals(certFingerprint, ignoreCase = true) &&
            (hostName.isBlank() || existing.hostName == hostName)
        ) {
            return cur
        }
        val next = DeviceHistoryLogic.upsertConfirmed(
            existing = cur,
            deviceId = deviceId,
            hostName = hostName,
            platform = platform,
            certFingerprint = certFingerprint,
            encryptedAccessCode = "",
            nowMs = existing?.lastConnectedEpochMs ?: 0L,
            preferredCodec = existing?.preferredCodec ?: 0,
            directAddress = existing?.lastDirectAddress ?: "",
        )
        save(next)
        return next
    }

    fun decryptAccessCode(device: SavedDevice): String = KeystoreCrypto.decrypt(device.encryptedAccessCode)

    fun decryptUnlockSecret(device: SavedDevice): String = KeystoreCrypto.decrypt(device.encryptedUnlockSecret)

    fun saveUnlockCredential(
        deviceId: String,
        plainSecret: String,
        unlockKind: String,
        autoUnlock: Boolean,
    ): List<SavedDevice> {
        val enc = if (plainSecret.isNotEmpty()) {
            if (!DeviceHistoryLogic.isValidUnlockSecret(plainSecret)) return load()
            KeystoreCrypto.encrypt(plainSecret)
        } else {
            ""
        }
        val next = DeviceHistoryLogic.setUnlockCredential(load(), deviceId, enc, unlockKind, autoUnlock)
        save(next)
        return next
    }

    fun clearUnlockCredential(deviceId: String): List<SavedDevice> {
        val next = DeviceHistoryLogic.clearUnlockCredential(load(), deviceId)
        save(next)
        return next
    }

    fun invalidateCode(deviceId: String): List<SavedDevice> {
        val next = DeviceHistoryLogic.invalidateCode(load(), deviceId)
        save(next)
        return next
    }

    fun remove(deviceId: String): List<SavedDevice> {
        val next = DeviceHistoryLogic.remove(load(), deviceId)
        save(next)
        return next
    }
}
