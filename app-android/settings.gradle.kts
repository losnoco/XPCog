// The Kotlin half of the Android player. The native half, libxpcog.so, is built
// by CMake with an android-* preset from the repository root; this project
// packages it. See README.md.

pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "XPCog"
include(":app")
