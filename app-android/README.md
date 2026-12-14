# app-android

The Android player. It comes in two halves, and two build systems build them:

- **`jni/` and `CMakeLists.txt`** make `libxpcog.so`: the engine, the codecs,
  `uicore` and the JNI bridge, in one shared library. They are built by CMake with
  an `android-*` preset from the repository root, like every other native part of
  XPCog, with vcpkg supplying the dependencies.
- **Everything else here** is a Gradle project in Kotlin and Jetpack Compose. It
  takes `libxpcog.so` out of the preset's build tree and packages it.
  Gradle does not run CMake, and vcpkg never runs under Gradle.

```sh
# from the repository root
export ANDROID_NDK_HOME=~/Android/Sdk/ndk/30.0.16248370
cmake --preset android-arm64-debug
cmake --build --preset android-arm64-debug --target xpcog-android

# then here
cd app-android
export ANDROID_HOME=~/Android/Sdk JAVA_HOME=/opt/android-studio/jbr
./gradlew installDebug
```

`-Pxpcog.preset=android-arm64-release` (or `android-x64-debug`, for the
emulator) packages another tree. The ABI and the vcpkg library directory follow
from the preset's name. A missing `libxpcog.so` fails the Gradle build and names
the CMake command to run. JDK 17 or later works; Android Studio's bundled one
is enough.

## The bridge

`jni/Bridge.cpp` owns the `Session`, which is the same object the GTK and WinUI
players own. It binds `co.losno.xpcog.engine.NativeEngine`'s `external`
methods by name in `JNI_OnLoad`. A method added on one side and not the other
fails the library's load, not the method's first call.
`proguard-rules.pro` keeps R8 from renaming the methods.

Everything crosses on the main thread. The session's dispatcher posts to the
main looper through a pipe that `ALooper_addFd` watches, so engine callbacks
reach the same thread Compose runs on. Kotlin learns about changes by polling
two revision counters every tick (250 ms, the playback controller's own
interval): one for playback state and one for the playlist.
That way no callbacks cross into the JVM.

Settings, the playlist and the library live under the app's files directory.
The bridge points `HOME` and the `XDG_*` variables there before the session is
built, which is all `CommonSettings` needs.

## Playing behind the screen

`playback/PlaybackService.kt` is a Media3 `MediaSessionService`, and
`XPCogPlayer` is a `SimpleBasePlayer` that *describes* the engine rather than
playing anything: the engine plays through AAudio itself. Media3 keeps the
service in the foreground, with the media notification, while the engine plays.
The notification, the lock screen, headset buttons and Bluetooth controls all
talk to it. The player shows one item, the audible track, and next and
previous are the engine's own, so shuffle, repeat and the queue behave as they
do on the desktop.

## HTTP

Every request the engine makes goes through Android's own HTTP stack, so it
honours the system's proxy, certificates the user installed and the app's
network security config (`res/xml/network_security_config.xml`, which allows
cleartext for internet radio). `jni/AndroidHttp.cpp` installs a transport in
core's place for libcurl, which this build does not have, and
`net/PlatformHttp.kt` makes each request with `HttpURLConnection`.
`docs/ANDROIDPORT.md` has the design.

## Shipped assets

The SoundFont bank that MIDI plays through and the equaliser's preset library
are files the engine opens by path (`core/include/xpcog/core/AssetPath.hpp`).
On other platforms they sit beside the executable. Here Gradle packages them
from the repository's `assets/` into the APK, and `engine/ShippedAssets.kt`
copies them into the app's no-backup storage on the first launch after an
install or update: 13 MB, once. The bridge passes that directory to
`setAssetDirectory()` before the engine starts.

## Files

The engine opens files by path. Cue sheets, playlists, minipsfs and MIDI banks
all open the files beside them by path too. So the player asks for **All files
access** (`MANAGE_EXTERNAL_STORAGE`) and browses shared storage itself. Google
Play does not grant that permission to a music player; a Play build needs the
Storage Access Framework, which is phase 4 of
[`docs/ANDROIDPORT.md`](../docs/ANDROIDPORT.md).

## Not yet

Preferences, the library browser, the tag editor and visualisers. A release
signing key.
