package com.playfast.android.data

import com.playfast.android.nativebridge.PlayfastClientNative
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.CancellationException
import java.util.concurrent.atomic.AtomicBoolean

data class UpdateSourcePreset(
    val id: String,
    val label: String,
    val desc: String,
)

data class AppUpdateUiState(
    val checking: Boolean = false,
    val downloading: Boolean = false,
    val updateAvailable: Boolean = false,
    val readyToInstall: Boolean = false,
    val error: Boolean = false,
    val progress: Float = 0f,
    val latestVersion: String = "",
    val fileName: String = "",
    val expectedSha256: String = "",
    val downloadUrl: String = "",
    val sizeBytes: Long = 0L,
    val statusText: String = "",
    val downloadedApkPath: String = "",
)

sealed interface ManifestCheckResult {
    data class UpToDate(val currentVersion: String) : ManifestCheckResult
    data class Available(
        val version: String,
        val fileName: String,
        val sha256: String,
        val sizeBytes: Long,
        val downloadUrl: String,
    ) : ManifestCheckResult
    data class Failure(val message: String) : ManifestCheckResult
}

/**
 * Thin Kotlin wrapper backed by C++20 playfast::client_common (via PlayfastClientNative JNI).
 * URL resolution, SemVer/date comparison, manifest.json validation, and FIPS 180-4 SHA-256 live in C++.
 */
object AppUpdateLogic {
    val SOURCE_PRESETS: List<UpdateSourcePreset> = listOf(
        UpdateSourcePreset("github", "GitHub 官方源", "github.com/justmiho/playfast"),
        UpdateSourcePreset("ghfast", "国内镜像 (ghfast)", "ghfast.top 加速节点"),
        UpdateSourcePreset("ghproxy", "国内镜像 (gh-proxy)", "gh-proxy.com 加速节点"),
        UpdateSourcePreset("custom", "自定义源", "自建静态服或内网镜像地址"),
    )

    fun normalizeBaseUrl(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.normalizeBaseUrl(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun resolveBaseUrl(sourceId: String, customUrl: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.resolveUpdateBaseUrl(
                PlayfastClientNative.utf8Bytes(sourceId),
                PlayfastClientNative.utf8Bytes(customUrl),
            ),
        )

    fun joinUrl(baseUrl: String, relativeOrAbsolute: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.joinUpdateUrl(
                PlayfastClientNative.utf8Bytes(baseUrl),
                PlayfastClientNative.utf8Bytes(relativeOrAbsolute),
            ),
        )

    fun isValidSha256Hex(s: String): Boolean =
        PlayfastClientNative.isValidSha256Hex(PlayfastClientNative.utf8Bytes(s))

    fun sanitizeApkFileName(raw: String): String =
        PlayfastClientNative.fromUtf8Bytes(
            PlayfastClientNative.sanitizeApkFileName(PlayfastClientNative.utf8Bytes(raw)),
        )

    fun compareVersions(lhs: String, rhs: String): Int =
        PlayfastClientNative.compareVersions(
            PlayfastClientNative.utf8Bytes(lhs),
            PlayfastClientNative.utf8Bytes(rhs),
        )

    fun parseAndroidManifest(
        jsonText: String,
        baseUrl: String,
        currentVersion: String,
    ): ManifestCheckResult {
        val raw = PlayfastClientNative.checkAndroidManifestJson(
            manifestJson = PlayfastClientNative.utf8Bytes(jsonText),
            baseUrl = PlayfastClientNative.utf8Bytes(baseUrl),
            currentVersion = PlayfastClientNative.utf8Bytes(currentVersion),
        )
        val obj = runCatching { JSONObject(PlayfastClientNative.fromUtf8Bytes(raw)) }.getOrNull()
            ?: return ManifestCheckResult.Failure("下载源返回的 manifest.json 格式无效")
        return when (obj.optString("status")) {
            "up_to_date" -> ManifestCheckResult.UpToDate(obj.optString("version", currentVersion.trim()))
            "available" -> ManifestCheckResult.Available(
                version = obj.optString("version"),
                fileName = obj.optString("fileName"),
                sha256 = obj.optString("sha256"),
                sizeBytes = obj.optLong("sizeBytes", 0L),
                downloadUrl = obj.optString("downloadUrl"),
            )
            else -> ManifestCheckResult.Failure(
                obj.optString("errorMessage").ifBlank { "检查更新失败，请稍后重试或切换源" },
            )
        }
    }
}

/**
 * Android HTTP 流式下载器（复用系统 CA 信任链与代理）+ C++ FIPS 180-4 SHA-256 强制校验。
 */
object AppUpdateClient {
    private const val MAX_MANIFEST_BYTES = 4 * 1024 * 1024
    private const val MAX_REDIRECT_HOPS = 5
    private const val CONNECT_TIMEOUT_MS = 15_000
    private const val READ_TIMEOUT_MS = 30_000

    fun computeFileSha256Hex(file: File): String {
        val out = PlayfastClientNative.sha256FileHex(PlayfastClientNative.utf8Bytes(file.absolutePath))
            ?: throw IOException("无法读取文件进行 SHA-256 校验：${file.name}")
        return PlayfastClientNative.fromUtf8Bytes(out)
    }

    fun sweepStaleFiles(updatesDir: File, currentVersion: String) {
        if (!updatesDir.isDirectory) return
        val curVerBytes = PlayfastClientNative.utf8Bytes(currentVersion)
        val files = updatesDir.listFiles() ?: return
        for (file in files) {
            if (PlayfastClientNative.shouldSweepCachedApk(PlayfastClientNative.utf8Bytes(file.name), curVerBytes)) {
                runCatching { file.delete() }
            }
        }
    }

    fun openConnectionWithRedirects(
        url: String,
        userAgent: String,
        maxHops: Int = MAX_REDIRECT_HOPS,
    ): HttpURLConnection {
        var currentUrl = url
        repeat(maxHops + 1) { hop ->
            val parsed = URL(currentUrl)
            val scheme = parsed.protocol.lowercase()
            if (scheme != "https" && scheme != "http") {
                throw IOException("仅支持 HTTP/HTTPS 下载源")
            }
            val conn = (parsed.openConnection() as HttpURLConnection).apply {
                instanceFollowRedirects = false
                requestMethod = "GET"
                connectTimeout = CONNECT_TIMEOUT_MS
                readTimeout = READ_TIMEOUT_MS
                setRequestProperty("User-Agent", userAgent)
            }
            val code = conn.responseCode
            if (code in listOf(301, 302, 303, 307, 308)) {
                val location = conn.getHeaderField("Location")?.trim().orEmpty()
                conn.disconnect()
                if (location.isEmpty()) {
                    throw IOException("下载源重定向缺少目标地址（HTTP $code）")
                }
                if (hop == maxHops) {
                    throw IOException("下载源重定向次数过多")
                }
                val nextParsed = URL(parsed, location)
                val nextScheme = nextParsed.protocol.lowercase()
                if (nextScheme != "https" && nextScheme != "http") {
                    throw IOException("仅支持 HTTP/HTTPS 下载源")
                }
                if (scheme == "https" && nextScheme == "http") {
                    throw IOException("下载源禁止从 HTTPS 降级重定向至 HTTP")
                }
                currentUrl = nextParsed.toString()
            } else {
                return conn
            }
        }
        throw IOException("下载源重定向次数过多")
    }

    fun fetchManifestText(
        manifestUrl: String,
        cancelFlag: AtomicBoolean,
        currentVersion: String = "0.1.0",
    ): String {
        val conn = openConnectionWithRedirects(manifestUrl, "Playfast-Android/$currentVersion")
        try {
            val code = conn.responseCode
            if (code !in 200..299) {
                throw IOException("下载源返回 HTTP $code，请确认已发布版本或切换源")
            }
            val buf = ByteArray(16 * 1024)
            val out = java.io.ByteArrayOutputStream()
            conn.inputStream.use { input ->
                while (true) {
                    if (cancelFlag.get()) {
                        throw CancellationException("已取消检查更新")
                    }
                    val n = input.read(buf)
                    if (n <= 0) break
                    if (out.size() + n > MAX_MANIFEST_BYTES) {
                        throw IOException("manifest.json 体积异常")
                    }
                    out.write(buf, 0, n)
                }
            }
            return out.toString(Charsets.UTF_8.name())
        } finally {
            conn.disconnect()
        }
    }

    fun downloadAndVerifyApk(
        downloadUrl: String,
        updatesDir: File,
        fileName: String,
        expectedSha256: String,
        declaredSize: Long,
        cancelFlag: AtomicBoolean,
        currentVersion: String = "0.1.0",
        onProgress: (Float) -> Unit,
    ): File {
        val safeName = AppUpdateLogic.sanitizeApkFileName(fileName)
        if (safeName.isEmpty()) {
            throw IOException("安装包文件名无效：$fileName")
        }
        if (!AppUpdateLogic.isValidSha256Hex(expectedSha256)) {
            throw IOException("预期 SHA-256 校验值格式无效")
        }
        if (!updatesDir.exists() && !updatesDir.mkdirs()) {
            throw IOException("无法创建更新缓存目录")
        }

        val partFile = File(updatesDir, "$safeName.part")
        val finalFile = File(updatesDir, safeName)
        if (partFile.exists()) {
            partFile.delete()
        }

        val conn = openConnectionWithRedirects(downloadUrl, "Playfast-Android/$currentVersion")
        try {
            val code = conn.responseCode
            if (code !in 200..299) {
                throw IOException("下载安装包失败（HTTP $code），可尝试切换下载源")
            }
            val headerLen = conn.contentLengthLong.takeIf { it > 0L } ?: 0L
            val totalBytes = if (headerLen > 0L) headerLen else declaredSize.coerceAtLeast(0L)
            val buf = ByteArray(64 * 1024)
            var received = 0L

            FileOutputStream(partFile).use { output ->
                conn.inputStream.use { input ->
                    while (true) {
                        if (cancelFlag.get()) {
                            throw CancellationException("已取消下载")
                        }
                        val n = input.read(buf)
                        if (n <= 0) break
                        output.write(buf, 0, n)
                        received += n
                        if (totalBytes > 0L) {
                            onProgress((received.toFloat() / totalBytes.toFloat()).coerceIn(0f, 1f))
                        }
                    }
                }
                output.flush()
            }

            if (cancelFlag.get()) {
                throw CancellationException("已取消下载")
            }

            val actualSha = computeFileSha256Hex(partFile)
            if (!actualSha.equals(expectedSha256.trim(), ignoreCase = true)) {
                throw IOException("SHA-256 校验失败，已自动丢弃异常安装包")
            }

            if (finalFile.exists() && !finalFile.delete()) {
                throw IOException("无法替换旧的缓存安装包")
            }
            if (!partFile.renameTo(finalFile)) {
                partFile.copyTo(finalFile, overwrite = true)
                partFile.delete()
            }
            onProgress(1f)
            return finalFile
        } catch (t: Throwable) {
            runCatching { partFile.delete() }
            throw t
        } finally {
            conn.disconnect()
        }
    }
}
