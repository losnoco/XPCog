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

No storage permission. The listener grants folders with the system's folder
picker, and the player reads them through the Storage Access Framework, as an
app from Play has to.

The engine still names every file by its path, `/storage/emulated/0/Music/...`.
Cue sheets, playlists, minipsfs, vgmstream's `.txth` and MIDI banks join a name
onto a path to find the file beside them, and that has to keep working. So the
paths stay, and only the reading changes: core asks an `IFileAccess`
(`core/include/xpcog/core/FileAccess.hpp`), and `jni/AndroidFiles.cpp` answers
for anything under `/storage` by turning the path into a document in whichever
granted folder holds it (`storage/MusicFolders.kt`, `storage/PlatformFiles.kt`).
On the device's own storage and on an SD card a document's ID is its path
inside the volume, `primary:Music/...`, so no folder walk is needed. A folder
from any other provider (a cloud drive, another app's) has no path and is
declined when picked.

A library that opens a file by name itself (TagLib, libarchive, spessasynth,
libvgm's ROM loader) is handed the bytes, or a stream over them, for these
paths instead. Tag editing needs a path to write to, and Android has none:
the player does not edit tags.

### Files from other apps

"Open with" and sharing hand XPCog a single document with a grant that ends
with the activity, so `storage/OpenedFiles.kt` copies it into the app's own
Music folder and opens it from there, as MobileCog keeps what is shared with
it. That folder is in internal storage, not the external files directory: a
path under `/storage` is read through the granted folders, and the app's own
directory is not one. A file of the same name and size is reused rather than
copied again. Typeless files are accepted, since game music mostly arrives
without a MIME type, and anything no decoder or container claims is turned
away before it is copied. `Session::openUrls` adds what the playlist does not
hold and plays the first of it. A file that is already inside a granted folder
is not copied: its path is found from the provider's document ID, the media
store's row or a path in the address, and it plays where it is. The copies are
not backed up; Music Folders lists them under "Opened from Other Apps", where
deleting one takes its rows out of every playlist first.

## Backup

Android's backup is on, and set explicitly: `res/xml/data_extraction_rules.xml`
(Android 12 on) and `res/xml/backup_rules.xml` (before) take the settings and
the library database, nothing else. Folder grants belong to the device and are
not restored, so a restored playlist waits for its folders to be granted again.
The privacy policy on the website says app data may be backed up; a change here
is a change there.

## The interface

The player is shaped after MobileCog, Cog's iOS player (`Cog/iOS/App`), and
uses its wording and its Spanish where it has them (`res/values*/strings.xml`).
The playlist (`ui/PlaylistScreen.kt`) has art, marks and lengths on its rows;
a swipe queues or removes, a hold opens the row's menu, and the title switches
playlists (`ui/Playlists.kt`). Search, Sort By and the Info sheet
(`ui/InfoPanel.kt`) are the desktop's filter, view sort and Info fields
(`uicore/src/TrackText.hpp`), so a sort orders the view and leaves the
playlist's own order alone, where MobileCog reorders the playlist. Album Art
and Numbers are kept on the device, under MobileCog's keys, not in the
settings. What plays sits in a bar at the foot, which opens Now Playing
(`ui/NowPlaying.kt`): the art over its own colours, worked out as MobileCog's
`ArtworkPalette` does, the transport, whose held buttons rewind and speed up
(`engine/Seeking.kt`), shuffle and repeat, and sheets for lyrics, the
equaliser, speed and Info. The rows and their edits come through
`jni/PlaylistBridge.cpp`.

The seek bar (`ui/ScrubBar.kt`) slows as the finger strays from it, as
MobileCog's does, and draws the session's waveform as the GTK seek bar draws
it, under the desktop's waveform settings. The spectrum and oscilloscope over
the art (`ui/Visualizer.kt`) are the desktop panes' `SpectrumAnalyzer`,
`TapCursor` and trigger, asked for one frame per drawn frame
(`jni/VisualizerBridge.cpp`).

Now Playing follows the window rather than the device. Half folded with the
hinge across the screen (the razr's flex mode, from Jetpack WindowManager's
`FoldingFeature`), it comes up by itself with the art above the hinge and the
controls below. Wider than tall, the art sits beside the controls, which keep
the width they need; that is also the cover screen's layout. A wide window,
landscape or a tablet, shows the playlist with Now Playing beside it and no
mini player.

Settings open on MobileCog's sections: the music folders, playback,
ReplayGain, the seek bar, Now Playing's Always Dark, lyrics and ListenBrainz,
with the remaining desktop pages under More Settings. Acknowledgements, at
the foot, lists the same components the desktop About boxes credit, from
`uicore/src/Credits.cpp`, with the Android rows (`androidComponents()`) in
place of a toolkit's and the three this build does not link left out.

Back is predictive throughout (`ui/PredictiveBack.kt`): a screen, a Settings
page or Now Playing follows the gesture with the one it returns to behind it,
each screen keeping its saved state so the one revealed is the one left.

## Preferences

The Settings screen (`ui/PreferencesScreen.kt`) has the desktop pages that
mean something on a phone: General, Playlist, Output, the equaliser, Pitch &
Tempo, MIDI, ListenBrainz and Advanced. Its rows are the desktop rows'
msgids, looked up in the shared catalogue through `NativePreferences.translate`,
so they read and translate as the GTK and WinUI ones do; a row writes its
setting by key and the session acts on the change (`jni/Preferences.cpp`).
Left out: Appearance, Notifications, Visualizers, Remote, the output device,
exclusive mode and the tag editor. A bank or ROM path is picked with the
system's file picker and has to be inside a granted music folder.

The lyrics sheet (`ui/LyricsPanel.kt`) uses the desktop panes' presenter,
so the file's lyrics, a `.lrc` beside it and LRCLIB come in the same order,
and timed lyrics follow the playing line.

The Language setting's "Follow the system" follows Android's language list,
which Kotlin hands the engine at start.

## Secrets

The ListenBrainz token goes in `platform::SecretStore` on every platform. Here
that is `storage/Secrets.kt`: an AES key in the Android Keystore, which never
leaves it, encrypting records kept in a private SharedPreferences file. The
bridge installs it through `platform::setSecretStoreFactory()`
(`jni/AndroidSecrets.cpp`). That file is not in the backup rules, and would be
no use restored: the key stays on the device.

## A signed APK

A release build is signed with XPCog's own key, which lives outside this
repository. Without the key the build stops at packaging and names the
settings below. It never falls back to the debug key: that APK would install,
but no properly signed build could ever update it.

The key is made once, with the JDK's `keytool`, and kept for good:

```sh
keytool -genkeypair -keystore ~/keys/xpcog-release.jks -alias xpcog \
  -keyalg RSA -keysize 4096 -validity 36500 -dname "CN=XPCog, O=LoSnoCo"
```

**Back it up somewhere that is not this machine.** Android installs an update
only over the same signature. Losing the key means every installed copy has to
be uninstalled, settings and all, before a new one will go on.

The same key signs both sideloaded APKs and the builds uploaded to Play. When
the app is enrolled in Play App Signing, choose to use your own key and upload
this one, so that a copy from either source updates over the other.

Tell Gradle where the key is in `~/.gradle/gradle.properties`, never in this
tree:

```properties
xpcog.signing.storeFile=/home/you/keys/xpcog-release.jks
xpcog.signing.storePassword=...
xpcog.signing.keyAlias=xpcog
# xpcog.signing.keyPassword=...   only if it differs from the store's
```

CI uses environment variables instead: `XPCOG_SIGNING_STORE_FILE`,
`XPCOG_SIGNING_STORE_PASSWORD`, `XPCOG_SIGNING_KEY_ALIAS` and
`XPCOG_SIGNING_KEY_PASSWORD`. Then build the APK from the release tree:

```sh
cmake --preset android-arm64-release
cmake --build --preset android-arm64-release --target xpcog-android
cd app-android
./gradlew assembleRelease -Pxpcog.preset=android-arm64-release
# app/build/outputs/apk/release/app-release.apk
```

A debug build needs no key. Neither does the emulator's CI job.

### In CI

The `Android APK` job builds the release APK on every push and pull request,
on the self-hosted runner, and leaves it unsigned on purpose
(`XPCOG_SIGNING_UNSIGNED=true`). Without that setting, a release build with no
key is refused. The release job signs the APK with `apksigner` and publishes it
as `XPCog-<version>-arm64.apk` beside the installer and the tarball.

The key is kept in the repository's `release` environment, which only `main`
may deploy to: `ANDROID_KEYSTORE` (the `.jks`, base64-encoded),
`ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS` and `ANDROID_KEY_PASSWORD`.
The release job is the only job that enters that environment. It checks the
signed APK against the certificate's SHA-256 fingerprint, which is written into
the workflow, so a secret replaced with a different key fails the release
instead of publishing an APK that cannot update anyone's installed copy.
