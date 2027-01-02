pluginManagement {
    repositories {
        maven { url = uri("https://maven.aliyun.com/repository/google") }
        maven { url = uri("https://maven.aliyun.com/repository/gradle-plugin") }
        maven { url = uri("https://maven.aliyun.com/repository/public") }
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        maven { url = uri("https://maven.aliyun.com/repository/google") }
        maven { url = uri("https://maven.aliyun.com/repository/public") }
        google()
        mavenCentral()
    }
}

rootProject.name = "playfast-android"
include(":app")

val pfKotlinPersistentDir = settingsDir.parentFile.resolve("out/build/android/kotlin-persistent").apply {
    resolve("sessions").mkdirs()
}
gradle.beforeProject {
    if (!extensions.extraProperties.has("kotlin.project.persistent.dir")) {
        extensions.extraProperties.set("kotlin.project.persistent.dir", pfKotlinPersistentDir.absolutePath)
    }
}
