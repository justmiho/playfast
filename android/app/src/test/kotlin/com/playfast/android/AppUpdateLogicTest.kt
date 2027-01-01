package com.playfast.android

import com.playfast.android.data.AppUpdateClient
import com.playfast.android.data.AppUpdateLogic
import com.playfast.android.data.ManifestCheckResult
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.IOException
import java.net.InetAddress
import java.net.ServerSocket
import java.nio.file.Files
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

class AppUpdateLogicTest {
    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    @Test
    fun compareVersionsMatchesDesktopSemVerAndDateRules() {
        assertEquals(0, AppUpdateLogic.compareVersions("0.1.0", "0.1.0"))
        assertEquals(0, AppUpdateLogic.compareVersions("v0.1.0", "0.1.0"))
        assertEquals(0, AppUpdateLogic.compareVersions("0.1", "0.1.0"))
        assertTrue(AppUpdateLogic.compareVersions("0.1.0", "0.2.0") < 0)
        assertTrue(AppUpdateLogic.compareVersions("0.2.0", "0.10.0") < 0)
        assertTrue(AppUpdateLogic.compareVersions("0.10.0", "0.2.0") > 0)
        assertTrue(AppUpdateLogic.compareVersions("0.1.0-dev", "0.1.0") < 0)
        assertTrue(AppUpdateLogic.compareVersions("0.2.0-beta.1", "0.1.0") > 0)
        assertTrue(AppUpdateLogic.compareVersions("0.2.0-beta.1", "0.2.0-beta.2") < 0)
        assertTrue(AppUpdateLogic.compareVersions("0.2.0", "0.2.0-rc.1") > 0)
        assertTrue(AppUpdateLogic.compareVersions("20261230", "20261231") < 0)
    }

    @Test
    fun resolveBaseUrlAndJoinUrlSupportAllPresets() {
        assertEquals(
            "https://github.com/justmiho/playfast/releases/latest/download/",
            AppUpdateLogic.resolveBaseUrl("github", ""),
        )
        assertTrue(AppUpdateLogic.resolveBaseUrl("ghfast", "").startsWith("https://ghfast.top/"))
        assertTrue(AppUpdateLogic.resolveBaseUrl("ghproxy", "").startsWith("https://gh-proxy.com/"))
        assertEquals(
            "https://mirror.example.com/pf/",
            AppUpdateLogic.resolveBaseUrl("custom", "https://mirror.example.com/pf///"),
        )
        assertEquals(
            "https://mirror.example.com/pf/manifest.json",
            AppUpdateLogic.joinUrl("https://mirror.example.com/pf", "/manifest.json"),
        )
        assertEquals(
            "https://cdn.example.com/a.apk",
            AppUpdateLogic.joinUrl("https://mirror.example.com/pf", "https://cdn.example.com/a.apk"),
        )
    }

    @Test
    fun parseAndroidManifestHandlesUnifiedMultiPlatformSchema() {
        val validSha = "a".repeat(64)
        val unifiedJson = """
            {
              "schema": 1,
              "version": "0.2.0",
              "repo": "justmiho/playfast",
              "packages": {
                "portable": {"kind": "client-portable", "version": "0.2.0", "file": "playfast-win64-0.2.0-portable.zip", "size": 100, "sha256": "$validSha"},
                "installer": {"kind": "client-installer", "version": "0.2.0", "file": "playfast-win64-0.2.0-setup.exe", "size": 100, "sha256": "$validSha"},
                "ai-core": {"kind": "data-pack", "version": "0.2.0", "file": "playfast-ai-core-win64-0.2.0.zip", "size": 100, "sha256": "$validSha"},
                "voice-pack": {"kind": "data-pack", "version": "0.2.0", "file": "playfast-voice-pack-win64-0.2.0.zip", "size": 100, "sha256": "$validSha"},
                "android-arm64": {"kind": "client-android", "platform": "android", "abi": "arm64-v8a", "version": "0.2.0", "version_code": 200, "file": "playfast-android-arm64-0.2.0-release.apk", "size": 50627047, "sha256": "$validSha", "signed_release": true}
              }
            }
        """.trimIndent()

        val upToDate = AppUpdateLogic.parseAndroidManifest(unifiedJson, "https://example.com/", "0.2.0")
        assertTrue(upToDate is ManifestCheckResult.UpToDate)

        val avail = AppUpdateLogic.parseAndroidManifest(unifiedJson, "https://example.com/rel", "0.1.0")
        assertTrue(avail is ManifestCheckResult.Available)
        avail as ManifestCheckResult.Available
        assertEquals("0.2.0", avail.version)
        assertEquals("playfast-android-arm64-0.2.0-release.apk", avail.fileName)
        assertEquals(50627047L, avail.sizeBytes)
        assertEquals("https://example.com/rel/playfast-android-arm64-0.2.0-release.apk", avail.downloadUrl)

        val badSha = unifiedJson.replace(validSha, "not-a-sha")
        assertTrue(AppUpdateLogic.parseAndroidManifest(badSha, "https://example.com/", "0.1.0") is ManifestCheckResult.Failure)

        val traversal = unifiedJson.replace("playfast-android-arm64-0.2.0-release.apk", "../evil.apk")
        assertTrue(AppUpdateLogic.parseAndroidManifest(traversal, "https://example.com/", "0.1.0") is ManifestCheckResult.Failure)

        val missingAndroid = """{"schema":1,"version":"0.2.0","packages":{"portable":{"file":"a.zip","sha256":"$validSha"}}}"""
        assertTrue(AppUpdateLogic.parseAndroidManifest(missingAndroid, "https://example.com/", "0.1.0") is ManifestCheckResult.Failure)
    }

    @Test
    fun downloadAndVerifyApkAcceptsValidAndCleansPartFileOnMismatch() {
        val tempDir = Files.createTempDirectory("pf_upd_test").toFile()
        val payload = "genuine-android-apk-payload-for-sha256-verification".toByteArray(Charsets.UTF_8)
        val tampered = "TAMPERED-android-apk-payload-for-sha256-verificatio".toByteArray(Charsets.UTF_8)
        val goodSha = sha256Hex(payload)

        val serverSocket = ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"))
        val running = AtomicBoolean(true)
        val serverThread = thread(start = true, isDaemon = true) {
            while (running.get()) {
                val client = runCatching { serverSocket.accept() }.getOrNull() ?: break
                client.use { sock ->
                    val reader = sock.getInputStream().bufferedReader(Charsets.US_ASCII)
                    val requestLine = reader.readLine() ?: return@use
                    while (true) {
                        val header = reader.readLine() ?: break
                        if (header.isEmpty()) break
                    }
                    val path = requestLine.split(' ').getOrNull(1).orEmpty()
                    val (statusLine, body) = when (path) {
                        "/good.apk" -> "HTTP/1.1 200 OK" to payload
                        "/bad.apk" -> "HTTP/1.1 200 OK" to tampered
                        else -> "HTTP/1.1 404 Not Found" to "Not Found".toByteArray(Charsets.UTF_8)
                    }
                    val headers = "$statusLine\r\nContent-Length: ${body.size}\r\nConnection: close\r\n\r\n"
                        .toByteArray(Charsets.US_ASCII)
                    val out = sock.getOutputStream()
                    out.write(headers)
                    out.write(body)
                    out.flush()
                }
            }
        }
        try {
            val base = "http://127.0.0.1:${serverSocket.localPort}"
            val okFile = AppUpdateClient.downloadAndVerifyApk(
                downloadUrl = "$base/good.apk",
                updatesDir = tempDir,
                fileName = "playfast-android-arm64-0.2.0-release.apk",
                expectedSha256 = goodSha,
                declaredSize = payload.size.toLong(),
                cancelFlag = AtomicBoolean(false),
                onProgress = {},
            )
            assertTrue(okFile.isFile)
            assertFalse(File(tempDir, "playfast-android-arm64-0.2.0-release.apk.part").exists())
            assertEquals(goodSha, AppUpdateClient.computeFileSha256Hex(okFile))

            var threw = false
            try {
                AppUpdateClient.downloadAndVerifyApk(
                    downloadUrl = "$base/bad.apk",
                    updatesDir = tempDir,
                    fileName = "playfast-android-arm64-0.3.0-release.apk",
                    expectedSha256 = goodSha,
                    declaredSize = tampered.size.toLong(),
                    cancelFlag = AtomicBoolean(false),
                    onProgress = {},
                )
            } catch (_: IOException) {
                threw = true
            }
            assertTrue(threw)
            assertFalse(File(tempDir, "playfast-android-arm64-0.3.0-release.apk.part").exists())
            assertFalse(File(tempDir, "playfast-android-arm64-0.3.0-release.apk").exists())
        } finally {
            running.set(false)
            runCatching { serverSocket.close() }
            runCatching { serverThread.join(1000) }
            tempDir.deleteRecursively()
        }
    }

    @Test
    fun sweepStaleFilesDeletesPartTmpAndOlderOrCurrentApks() {
        val tempDir = Files.createTempDirectory("pf_upd_sweep").toFile()
        try {
            val part = File(tempDir, "a.apk.part").apply { writeText("x") }
            val tmp = File(tempDir, "b.tmp").apply { writeText("x") }
            val oldApk = File(tempDir, "playfast-android-arm64-0.1.0-release.apk").apply { writeText("x") }
            val newerApk = File(tempDir, "playfast-android-arm64-0.2.0-release.apk").apply { writeText("x") }
            AppUpdateClient.sweepStaleFiles(tempDir, "0.1.0")
            assertFalse(part.exists())
            assertFalse(tmp.exists())
            assertFalse(oldApk.exists())
            assertTrue(newerApk.exists())
        } finally {
            tempDir.deleteRecursively()
        }
    }

    @Test
    fun androidManifestConfiguresNetworkSecurityForCustomHttpMirrors() {
        val manifestFile = File("src/main/AndroidManifest.xml")
        val netSecFile = File("src/main/res/xml/network_security_config.xml")
        assertTrue("AndroidManifest.xml should exist", manifestFile.isFile)
        assertTrue("network_security_config.xml should exist", netSecFile.isFile)

        val manifestText = manifestFile.readText(Charsets.UTF_8)
        assertTrue(manifestText.contains("android:networkSecurityConfig=\"@xml/network_security_config\""))

        val netSecText = netSecFile.readText(Charsets.UTF_8)
        assertTrue(netSecText.contains("cleartextTrafficPermitted=\"true\""))
        assertTrue(netSecText.contains("<certificates src=\"system\""))

        // Built-in update presets must remain strictly HTTPS.
        for (id in listOf("github", "ghfast", "ghproxy")) {
            assertTrue(AppUpdateLogic.resolveBaseUrl(id, "").startsWith("https://"))
        }
    }
}
