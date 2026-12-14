import org.gradle.api.DefaultTask
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.file.RegularFileProperty
import org.gradle.api.tasks.InputDirectory
import org.gradle.api.tasks.InputFile
import org.gradle.api.tasks.OutputDirectory
import org.gradle.api.tasks.PathSensitive
import org.gradle.api.tasks.PathSensitivity
import org.gradle.api.tasks.TaskAction

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

// The repository root, two levels up from this module.
val repoRoot: File = rootDir.parentFile
val preset: String = providers.gradleProperty("xpcog.preset").get()
val presetDir: File = repoRoot.resolve("build/$preset")

/**
 * The native libraries, from the preset's build tree into the layout jniLibs
 * wants (`<abi>/lib*.so`). libxpcog.so is the engine and the bridge;
 * libvgmstream.so is the one dependency vcpkg builds shared (ports/vgmstream
 * says why). Gradle strips both when it packages them.
 *
 * A missing library fails the build saying which preset to build, rather than
 * producing an APK that crashes on its first System.loadLibrary.
 */
abstract class StageNativeLibs : DefaultTask() {
    @get:InputFile @get:PathSensitive(PathSensitivity.NONE)
    abstract val xpcog: RegularFileProperty

    @get:InputFile @get:PathSensitive(PathSensitivity.NONE)
    abstract val vgmstream: RegularFileProperty

    @get:org.gradle.api.tasks.Input
    abstract val abi: org.gradle.api.provider.Property<String>

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @TaskAction
    fun stage() {
        val target = outputDir.get().asFile.resolve(abi.get())
        target.deleteRecursively()
        target.mkdirs()
        xpcog.get().asFile.copyTo(target.resolve("libxpcog.so"))
        vgmstream.get().asFile.copyTo(target.resolve("libvgmstream.so"))
    }
}

/** The launcher icon, from assets/icons/ where every other platform's comes from. */
abstract class StageLauncherIcon : DefaultTask() {
    @get:InputFile @get:PathSensitive(PathSensitivity.NONE)
    abstract val icon: RegularFileProperty

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @TaskAction
    fun stage() {
        val target = outputDir.get().asFile.resolve("mipmap-xxxhdpi")
        target.mkdirs()
        icon.get().asFile.copyTo(target.resolve("ic_launcher.png"), overwrite = true)
    }
}

// The ABI follows the preset's name; the presets are android-arm64-* and
// android-x64-*.
val targetAbi = if (preset.startsWith("android-x64")) "x86_64" else "arm64-v8a"
val vcpkgLib = if (preset.endsWith("-debug")) "debug/lib" else "lib"
val triplet = if (targetAbi == "x86_64") "x64-android" else "arm64-android"

val stageNativeLibs = tasks.register<StageNativeLibs>("stageNativeLibs") {
    xpcog.set(presetDir.resolve("app-android/libxpcog.so"))
    vgmstream.set(presetDir.resolve("vcpkg_installed/$triplet/$vcpkgLib/libvgmstream.so"))
    abi.set(targetAbi)
    doFirst {
        if (!xpcog.get().asFile.exists()) {
            throw GradleException(
                "No ${xpcog.get().asFile}. Build the native half first, from the repository root:\n" +
                    "  cmake --preset $preset && cmake --build --preset $preset --target xpcog-android")
        }
    }
}

/**
 * The SoundFont bank and the equaliser presets, from assets/ where every other
 * platform's come from, into the APK's own assets under the same
 * subdirectories. ShippedAssets.kt copies them out on first launch; the engine
 * opens them by path.
 */
abstract class StageShippedAssets : DefaultTask() {
    @get:InputDirectory @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val soundfonts: DirectoryProperty

    @get:InputDirectory @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val equalizer: DirectoryProperty

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @TaskAction
    fun stage() {
        val target = outputDir.get().asFile
        target.deleteRecursively()
        soundfonts.get().asFile.copyRecursively(target.resolve("soundfonts"))
        equalizer.get().asFile.copyRecursively(target.resolve("equalizer"))
    }
}

val stageShippedAssets = tasks.register<StageShippedAssets>("stageShippedAssets") {
    soundfonts.set(repoRoot.resolve("assets/soundfonts"))
    equalizer.set(repoRoot.resolve("assets/equalizer"))
}

val stageLauncherIcon = tasks.register<StageLauncherIcon>("stageLauncherIcon") {
    icon.set(repoRoot.resolve("assets/icons/xpcog-256.png"))
}

android {
    namespace = "co.losno.xpcog"
    // 37.2 because the Compose BOM's libraries compile against 37.1 or later.
    compileSdk {
        version = release(37) {
            minorApiLevel = 2
        }
    }

    defaultConfig {
        applicationId = "co.losno.xpcog"
        // API 28 because core calls getentropy(); see docs/ANDROIDPORT.md.
        minSdk = 28
        targetSdk = 36
        // Follows the root CMakeLists.txt's project(VERSION), which is the one
        // place the version lives.
        versionName = Regex("""project\(XPCog\s+VERSION\s+([0-9.]+)""")
            .find(repoRoot.resolve("CMakeLists.txt").readText())?.groupValues?.get(1) ?: "0.0.0"
        versionCode = versionName!!.split('.').fold(0) { code, part -> code * 100 + part.toInt() }
        ndk { abiFilters += targetAbi }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            // Signed with the debug key until there is a release key; enough to
            // install, not to publish.
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildFeatures {
        compose = true
    }

    // SF3 banks are Vorbis-compressed already; deflating them again only slows
    // the copy out on first launch.
    androidResources {
        noCompress += "sf3"
    }

    // The NDK r30 that built libxpcog.so, so the strip at packaging time is the
    // same toolchain's.
    ndkVersion = "30.0.16248370"
}

androidComponents {
    onVariants { variant ->
        variant.sources.jniLibs?.addGeneratedSourceDirectory(stageNativeLibs, StageNativeLibs::outputDir)
        variant.sources.res?.addGeneratedSourceDirectory(stageLauncherIcon, StageLauncherIcon::outputDir)
        variant.sources.assets?.addGeneratedSourceDirectory(stageShippedAssets, StageShippedAssets::outputDir)
    }
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2026.12.00")
    implementation(composeBom)
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-tooling-preview")
    debugImplementation("androidx.compose.ui:ui-tooling")

    implementation("androidx.core:core-ktx:1.19.1")
    implementation("androidx.activity:activity-compose:1.13.0")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.11.1")
    // Folding features: Now Playing straddles the hinge when half folded.
    implementation("androidx.window:window:1.5.0")

    implementation("androidx.media3:media3-session:1.11.1")
}
