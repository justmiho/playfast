plugins {
    id("com.android.application") version "8.9.1" apply false
    id("org.jetbrains.kotlin.android") version "2.0.21" apply false
    id("org.jetbrains.kotlin.plugin.compose") version "2.0.21" apply false
}

val unifiedAndroidBuildRoot = rootDir.parentFile.resolve("out/build/android")
layout.buildDirectory.set(unifiedAndroidBuildRoot.resolve("root"))
subprojects {
    layout.buildDirectory.set(unifiedAndroidBuildRoot.resolve(project.name))
}
