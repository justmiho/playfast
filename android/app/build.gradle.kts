import java.io.File
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

val pfServerAddress: String = (project.findProperty("PF_DEFAULT_SERVER_ADDRESS") as String?) ?: ""
val pfVcpkgInstalledDir: String = (project.findProperty("PF_VCPKG_INSTALLED_DIR") as String?)
    ?: rootProject.file("../out/cache/vcpkg-android").absolutePath

val pfVersionName: String = ((project.findProperty("PF_VERSION_NAME") as String?) ?: "0.1.1")
    .trim()
    .removePrefix("v")
    .removePrefix("V")
    .ifEmpty { "0.1.1" }

fun deriveVersionCode(ver: String): Int {
    val core = ver.substringBefore('+').substringBefore('-').trim()
    if (core.length == 8 && core.all { it.isDigit() }) {
        return core.toIntOrNull()?.coerceAtLeast(1) ?: 100
    }
    val parts = core.split('.')
    val major = parts.getOrNull(0)?.toIntOrNull() ?: 0
    val minor = parts.getOrNull(1)?.toIntOrNull() ?: 0
    val patch = parts.getOrNull(2)?.toIntOrNull() ?: 0
    return (major * 10000 + minor * 100 + patch).coerceAtLeast(1)
}

val pfVersionCode: Int = ((project.findProperty("PF_VERSION_CODE") as String?)?.trim()?.toIntOrNull())
    ?.takeIf { it > 0 }
    ?: deriveVersionCode(pfVersionName)

val pfRequireReleaseSigning: Boolean =
    ((project.findProperty("PF_REQUIRE_RELEASE_SIGNING") as String?)?.trim()?.equals("true", ignoreCase = true)) == true

data class ReleaseSigningParams(
    val storeFile: File,
    val storePassword: String,
    val keyAlias: String,
    val keyPassword: String,
    val source: String,
)

fun propOrEnv(name: String): String? {
    val prop = (project.findProperty(name) as String?)?.trim()
    if (!prop.isNullOrEmpty()) return prop
    val env = System.getenv(name)?.trim()
    if (!env.isNullOrEmpty()) return env
    return null
}

fun resolveReleaseSigning(): ReleaseSigningParams? {
    val envStore = propOrEnv("PF_ANDROID_KEYSTORE_PATH")
    val envStorePwd = propOrEnv("PF_ANDROID_KEYSTORE_PASSWORD")
    val envAlias = propOrEnv("PF_ANDROID_KEY_ALIAS")
    val envKeyPwd = propOrEnv("PF_ANDROID_KEY_PASSWORD")
    if (envStore != null && envStorePwd != null && envAlias != null && envKeyPwd != null) {
        val f = File(envStore)
        if (f.isFile) {
            return ReleaseSigningParams(f, envStorePwd, envAlias, envKeyPwd, "PF_ANDROID_KEYSTORE_*")
        }
    }

    val candidates = listOf(
        rootProject.file("keystore.properties"),
        rootProject.file("../.signing/keystore.properties"),
    )
    for (propsFile in candidates) {
        if (!propsFile.isFile) continue
        val props = Properties()
        propsFile.inputStream().use { props.load(it) }
        val rawStore = props.getProperty("storeFile")?.trim().orEmpty()
        val storePwd = props.getProperty("storePassword")?.trim().orEmpty()
        val alias = props.getProperty("keyAlias")?.trim().orEmpty()
        val keyPwd = props.getProperty("keyPassword")?.trim().orEmpty()
        if (rawStore.isEmpty() || storePwd.isEmpty() || alias.isEmpty() || keyPwd.isEmpty()) continue
        val resolvedStore = if (File(rawStore).isAbsolute) File(rawStore) else File(propsFile.parentFile, rawStore)
        if (resolvedStore.isFile) {
            return ReleaseSigningParams(resolvedStore, storePwd, alias, keyPwd, propsFile.path)
        }
    }
    return null
}

val releaseSigning = resolveReleaseSigning()
if (pfRequireReleaseSigning && releaseSigning == null) {
    throw GradleException(
        "PF_REQUIRE_RELEASE_SIGNING=true, but no valid release keystore was found " +
            "(checked PF_ANDROID_KEYSTORE_* env/properties, android/keystore.properties, and ../.signing/keystore.properties).",
    )
}

android {
    namespace = "com.playfast.android"
    compileSdk = 36
    ndkVersion = "27.3.13750724"

    defaultConfig {
        applicationId = "com.playfast.android"
        minSdk = 30
        targetSdk = 35
        versionCode = pfVersionCode
        versionName = pfVersionName

        ndk {
            abiFilters += "arm64-v8a"
        }

        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_static",
                    "-DPF_VCPKG_INSTALLED_DIR=$pfVcpkgInstalledDir",
                    "-DPF_DEFAULT_SERVER_ADDRESS=$pfServerAddress",
                    "-DPF_APP_VERSION=$pfVersionName",
                    "-DCMAKE_BUILD_TYPE=Release"
                )
            }
        }
    }

    signingConfigs {
        if (releaseSigning != null) {
            create("release") {
                storeFile = releaseSigning.storeFile
                storePassword = releaseSigning.storePassword
                keyAlias = releaseSigning.keyAlias
                keyPassword = releaseSigning.keyPassword
                enableV1Signing = true
                enableV2Signing = true
                enableV3Signing = true
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = if (releaseSigning != null) {
                println("Playfast Android release signing: ${releaseSigning.source}")
                signingConfigs.getByName("release")
            } else {
                println("WARNING: Playfast Android release keystore not found; falling back to debug signing.")
                signingConfigs.getByName("debug")
            }
        }
        debug {
            isDebuggable = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.31.6"
            buildStagingDirectory = rootProject.file("../out/build/android/cxx")
        }
    }

    packaging {
        resources {
            excludes += "/META-INF/{AL2.0,LGPL2.1}"
        }
    }
}

val hostIsWindows = System.getProperty("os.name").lowercase().contains("win")
val hostIsMac = System.getProperty("os.name").lowercase().contains("mac")
val hostJniSourceDir = file("src/main/cpp/host_jni")
val hostJniBuildDir = rootProject.file("../out/build/host-jni")
val hostJniOutputFile = when {
    hostIsWindows -> File(hostJniBuildDir, "Release/playfast_client_jni.dll")
    hostIsMac -> File(hostJniBuildDir, "libplayfast_client_jni.dylib")
    else -> File(hostJniBuildDir, "libplayfast_client_jni.so")
}

fun findHostCmakeExecutable(): String {
    val candidates = mutableListOf<File>()
    val sdkDir = runCatching { android.sdkDirectory }.getOrNull()
    if (sdkDir != null) {
        candidates.add(File(sdkDir, "cmake/3.31.6/bin/${if (hostIsWindows) "cmake.exe" else "cmake"}"))
    }
    if (hostIsWindows) {
        candidates.add(
            File("C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"),
        )
        candidates.add(
            File("C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"),
        )
    }
    return candidates.firstOrNull { it.isFile }?.absolutePath ?: "cmake"
}

fun resolveHostJavaHome(): String {
    val daemonHome = System.getProperty("java.home").orEmpty()
    if (daemonHome.isNotEmpty() && File(daemonHome, "include/jni.h").isFile) {
        return daemonHome
    }
    val envHome = System.getenv("JAVA_HOME").orEmpty()
    if (envHome.isNotEmpty() && File(envHome, "include/jni.h").isFile) {
        return envHome
    }
    return daemonHome.ifEmpty { envHome }
}

fun runHostCmakeCommand(cmd: List<String>, workDir: File) {
    val pb = ProcessBuilder(cmd)
    pb.directory(workDir)
    pb.redirectErrorStream(true)
    if (hostIsWindows) {
        // .NET Framework MSBuild throws MSB6001 ArgumentException if two environment variables
        // differ only by case (e.g. NO_PROXY vs no_proxy inherited from Node/POSIX shells).
        val env = pb.environment()
        val seen = HashMap<String, String>()
        for ((k, _) in ArrayList(env.entries)) {
            val upper = k.uppercase()
            val existingKey = seen[upper]
            if (existingKey != null && existingKey != k) {
                if (k == upper) {
                    env.remove(existingKey)
                    seen[upper] = k
                } else {
                    env.remove(k)
                }
            } else {
                seen[upper] = k
            }
        }
    }
    val proc = pb.start()
    val output = proc.inputStream.bufferedReader().readText()
    val exitCode = proc.waitFor()
    if (exitCode != 0) {
        throw GradleException("Host CMake failed (exit=$exitCode): ${cmd.joinToString(" ")}\n$output")
    }
}

val buildHostClientJni by tasks.registering {
    inputs.dir(rootProject.file("../core/src/client"))
    inputs.file(rootProject.file("../core/include/playfast/client_common.h"))
    inputs.file(rootProject.file("../core/include/playfast/server_key.h"))
    inputs.file(file("src/main/cpp/playfast_client_jni.cpp"))
    inputs.file(File(hostJniSourceDir, "CMakeLists.txt"))
    outputs.file(hostJniOutputFile)

    doLast {
        val cmakeExe = findHostCmakeExecutable()
        val javaHome = resolveHostJavaHome()
        hostJniBuildDir.mkdirs()

        val configureCmd = mutableListOf(
            cmakeExe,
            "-S", hostJniSourceDir.absolutePath,
            "-B", hostJniBuildDir.absolutePath,
            "-DPF_JAVA_HOME=$javaHome",
        )
        if (hostIsWindows) {
            configureCmd.addAll(listOf("-G", "Visual Studio 17 2022", "-A", "x64"))
        } else {
            configureCmd.add("-DCMAKE_BUILD_TYPE=Release")
        }
        runHostCmakeCommand(configureCmd, projectDir)
        runHostCmakeCommand(
            listOf(
                cmakeExe,
                "--build", hostJniBuildDir.absolutePath,
                "--config", "Release",
                "--target", "playfast_client_jni",
            ),
            projectDir,
        )
        if (!hostJniOutputFile.isFile) {
            throw GradleException("Expected host JNI library missing: ${hostJniOutputFile.absolutePath}")
        }
    }
}

tasks.withType<Test>().configureEach {
    dependsOn(buildHostClientJni)
    inputs.file(hostJniOutputFile)
    systemProperty("playfast.client.jni.path", hostJniOutputFile.absolutePath)
    systemProperty("playfast.repo.root", rootProject.file("..").absolutePath)
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2025.10.00")
    implementation(composeBom)
    androidTestImplementation(composeBom)

    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-compose:1.10.0")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-graphics")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")

    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
    testImplementation("org.jetbrains.kotlinx:kotlinx-coroutines-test:1.9.0")
}
