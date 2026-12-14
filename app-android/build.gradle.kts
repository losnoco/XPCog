// Kotlin is compiled by AGP itself (built-in Kotlin, AGP 9), which on AGP 9.5
// would bring Kotlin 2.2.10. The Compose libraries of the BOM below are newer
// than that compiler reads, so a newer Kotlin Gradle plugin goes on the
// classpath, and the Compose compiler plugin -- which has to match it -- with it.
buildscript {
    dependencies {
        classpath("org.jetbrains.kotlin:kotlin-gradle-plugin:2.5.0")
    }
}

plugins {
    id("com.android.application") version "9.5.3" apply false
    id("org.jetbrains.kotlin.plugin.compose") version "2.5.0" apply false
}
