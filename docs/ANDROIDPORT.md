# Android: a feasibility spike

`docs/WINUIPORT.md` and `docs/GTKPORT.md` record frontends that were built.
This one records a question: can XPCog run on Android at all, and what would a
real port cost? The answer came from building the engine for Android and running
it on a phone rather than from reading the code, and everything below traces to
that run. Since then the first phase has started: the `android-*` presets, the
two port fixes and a `ctest` that runs on a device are on `main` (see
*Progress* at the end). There is still no `app-android/`, and the spike's
HTTP patch is not on `main`, deliberately.

**Short answer: the engine is portable as it stands.** Every vcpkg port and all
36 codecs the presets turn on built for `arm64-android` after two small port
fixes, with no change to `core/` or `codecs/` source. On the phone it decodes
lossless formats bit-identically to the Linux host, plays through AAudio,
plays gaplessly, seeks, and passes every test that has its fixtures. The work of
a real port is the frontend, and two OS conventions the engine currently
assumes: that HTTP is ours to do, and that files are paths.

## What was run

| | |
|---|---|
| Device | motorola razr 60 ultra, `arm64-v8a`, Android 16 (API 36) |
| Toolchain | NDK r30 (`30.0.16248370`), `ANDROID_PLATFORM=android-28` |
| vcpkg | triplet `arm64-android` (static libraries) |
| Build | `XPCOG_BUILD_APP=OFF`, `base` preset's features and codec options |
| Connection | wireless debugging (`adb pair`); a USB push through a hub dropped the link twice |

Configured by hand, since there is no preset yet:

```sh
export ANDROID_NDK_HOME=~/Android/Sdk/ndk/30.0.16248370
cmake -S . -B build/android-arm64-spike -G Ninja \
  -D CMAKE_BUILD_TYPE=RelWithDebInfo \
  -D CMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
  -D VCPKG_CHAINLOAD_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -D VCPKG_TARGET_TRIPLET=arm64-android -D ANDROID_ABI=arm64-v8a \
  -D ANDROID_PLATFORM=android-28 -D XPCOG_BUILD_APP=OFF \
  -D "VCPKG_MANIFEST_FEATURES=ffmpeg;vgmstream;mgba;psf-cores;sid;musepack;adplug;libvgm" \
  -D XPCOG_WITH_FFMPEG=ON -D XPCOG_WITH_VGMSTREAM=ON -D XPCOG_WITH_PSF=ON \
  -D XPCOG_WITH_SID=ON -D XPCOG_WITH_MUSEPACK=ON -D XPCOG_WITH_MIDI=ON \
  -D XPCOG_WITH_ADPLUG=ON -D XPCOG_WITH_LIBVGM=ON -D XPCOG_WITH_REST=ON
```

API 28 is the floor because `core/src/remote/Token.cpp` calls `getentropy()`,
which Bionic has from 28.

The binaries were stripped (`xpcog-cli` 270 MB → 38 MB, `xpcog-tests` 358 MB →
44 MB), pushed to `/data/local/tmp`, and run from `adb shell`.

## What builds

### The ports: two fixes

Of 48 packages, two failed, both for reasons particular to Android rather than to
arm64:

- **libmpcdec's `tools` feature.** `mpcenc`, the Musepack reference encoder the
  test suite builds fixtures with, includes `<fpu_control.h>` under
  `__linux__`, and Bionic defines `__linux__` but has no such header. The
  library itself compiles. Fixed in `vcpkg.json` by requesting `tools`
  everywhere but Android -- an Android `mpcenc` could not run on the host to
  build fixtures anyway:

  ```json
  { "name": "libmpcdec", "features": ["tools"], "platform": "!android" },
  { "name": "libmpcdec", "platform": "android" }
  ```

- **sleef, via rubberband.** `ports/rubberband` picks sleef for its FFT on
  anything that is not Apple, Emscripten or 32-bit Windows. sleef's DFT needs
  OpenMP, CMake finds the NDK's OpenMP for C but not for C++, and the sleef port
  sets `SLEEF_ENFORCE_DFT`, so its configure stops. Fixed in the overlay by
  choosing Rubber Band's built-in FFT on Android (`FFT_LIB builtin`) and adding
  `& !android` to the sleef dependency's platform expression. Whether the
  built-in FFT costs anything audible or measurable in time-stretch was not
  tested.

FFmpeg needed nothing. It took 30 s on 24 cores: only avcodec, avformat and
swresample, `--disable-autodetect`, no external libraries, and no MSYS. The
port enabled `--enable-jni --enable-mediacodec` by itself, which links
`libmediandk.so`; nothing uses MediaCodec today.

### The code: nothing

`core`, `codecs`, `vendor` and `tools/cli` compiled for Android with no source
change. The emulator cores were the expected risk and were not one:
`vendor/lazyusf2` already takes its interpreter and NEON paths on aarch64, and
vio2sf's recompiler has an AArch64 backend. libc++ is linked statically; the
only shared libraries the binaries need are the system's (`libandroid`,
`libmediandk`, `liblog`, `libc`, `libm`, `libdl`) and **`libvgmstream.so`**,
which the vgmstream overlay builds shared even under a static triplet. It has to
ship beside the binary (or in the APK's `lib/arm64-v8a/`).

### The build system: one step

`catch_discover_tests` runs the test binary at build time to list its tests,
which on a cross build means running an arm64 Android executable on the x86
host. The link succeeds and the post-build step fails. A real preset needs
`DISCOVERY_MODE PRE_TEST` (and a `CMAKE_CROSSCOMPILING_EMULATOR` that runs
through `adb`), or a plain `add_test()` as `xpcog-gtk-tests` already has.

## What runs

### Codecs

`xpcog-cli codecs` lists 30 decoders and 4 sources, the same set as Linux. Each
fixture was decoded on the phone and on the Linux host, and the PCM compared:

| File | Result |
|---|---|
| FLAC, WavPack, WAV | **bit-identical** |
| MP3, Opus | max difference 3 × 10⁻⁸ (−150 dBFS) |
| Vorbis | max difference 5 × 10⁻⁸ (−146 dBFS) |
| AAC (`.m4a`, FFmpeg) | 3 × 10⁻⁸ where both have samples; the phone decodes **208 more frames** at the end |

The lossy differences are float rounding, NEON against SSE. The AAC tail is
probably not Android: the host build links the system's FFmpeg 9.1 and the phone
vcpkg's 8.1.2, and the difference is end-padding trimming. That was not
confirmed against a host build of 8.1.2.

Cue sheets expand to their tracks and M3U playlists to their files.

### Playback

`xpcog-cli play` reaches the speaker through miniaudio with no change -- its
default backend order on Android tries AAudio first. Two FLACs cut from one
continuous sine at 6 s played **with no audible seam**, by ear on the device.

Seeking, through `xpcog-cli serve` and the REST remote control over an `adb
forward`, on a file of three 10-second tones: position 3.07 s before a seek to
22 s, 23.08 s one second after it, 26.15 s three seconds later. The REST server
itself is evidence too: it is cpp-httplib listening on the phone with no change.

### Tests

`xpcog-tests` on the phone, 16 seconds:

```
test cases:   1020 |    807 passed | 2 failed | 211 skipped
assertions: 222685 | 222683 passed | 2 failed |   0 skipped
```

**Both failures are the harness, not the engine.** `test_remote_assets.cpp`
and `test_freesurround.cpp` open a reference file by an absolute path into the
source tree, baked in at configure time (`XPCOG_SWAGGER_DIR`,
`XPCOG_GOLDEN_DIR`), which on the phone names `/home/...`. A cross build needs
those fixtures pushed with the binary and named relative to it -- which is what
the presets now do; see *Progress*.

**The skips are the thing to watch**, as on every platform, and here they split
in two:

- **100 are the opt-in corpora**, the same set a Linux host without them
  skips (counted by skip message in *Progress*);
- **111 are encoders that do not exist on a phone** -- `flac` (64),
  `ffmpeg` (37), `lame` (6), `mpcenc` (3), `wavpack` (1). Those are the gapless,
  seek and cue-span tests, which is most of what makes the engine's claims
  testable.

So the 807 is the floor, not the coverage. Closing the gap means the fixtures
are built on the host and pushed with the binary, which the suite does not
support today: its fixtures are built by the test that needs them, through
`tests/TestShell.hpp`.

## What does not fit Android as it stands

### HTTP is not ours to do

Out of the box, every `https://` URL fails on the phone with curl error 60
(certificate not trusted). The vcpkg OpenSSL looks in `/etc/ssl`, which Android
does not have. Pointing `CURLOPT_CAPATH` at Android's store does not work
either, and the reason is worth knowing: Android names its CA files by OpenSSL's
**old** MD5-based subject hash (`01419da9.0` is `-subject_hash_old`; OpenSSL 3
looks for `8d89cda1.0`), so OpenSSL 3 never finds a file in that directory.
Reading the store's PEM files into one buffer and passing it as
`CURLOPT_CAINFO_BLOB` works -- the Conscrypt APEX's 145 certificates first
(`/apex/com.android.conscrypt/cacerts`, the store Android 14+ updates), the
legacy `/system/etc/security/cacerts` (149) as fallback -- and with it the HTTPS
file and an HTTPS Icecast stream both opened.

**That is the proof, not the design.** curl with OpenSSL is a second networking
stack beside Android's, and it ignores everything Android lets a listener and
an app configure:

- user-installed CAs and the app's network security config;
- the system and per-Wi-Fi HTTP proxy;
- the cleartext-traffic policy;
- metered networks and Data Saver.

On Android the HTTP goes through the platform's stack instead. How that was
done is under *Progress*: one transport seam in core, beneath both callers,
rather than the Android `ISource` and `IHttpClient` this section first proposed.
The CA-blob code was not kept. `xpcog-cli` run from `adb shell` has no Java
runtime to call, so on Android it has no HTTP at all.

### Files are not paths

`FileSource` opens `url.localPath()` with `fopen`, and several codecs open a
*second* file by path beside the first: `codecs/psf/PsfFile.cpp` (`_lib`),
`codecs/libvgm/LibVgmDecoder.cpp`, `codecs/apl/AplDecoder.cpp`,
`codecs/common/PlaylistText.cpp` (M3U, PLS, cue sheets),
`codecs/midi/SoundFontSynth.cpp` and `Sc55Roms.cpp`, and `codecs/archive/`.

That is fine wherever a path can be had: the spike, and a sideloaded or F-Droid
build that requests `MANAGE_EXTERNAL_STORAGE` ("All files access"). Google Play
does not grant that permission to a music player, so a Play build gets
`content://` URIs from the Storage Access Framework, and two things are needed:

- a `content://` `ISource` over a file descriptor from
  `ContentResolver.openFileDescriptor()`, read with `pread` -- small;
- a way for a codec to ask for a *sibling* by name -- `DocumentsContract`
  under a tree the listener granted -- in place of `std::filesystem`. That
  touches every codec in the list above, and it is the larger part of the
  difference between a sideloaded build and a Play Store one.

## A real port

### Build

- `cmake/XPCogOptions.cmake`: an `ANDROID` branch that sets an
  `XPCOG_BUILD_ANDROID_APP`, beside WinUI's and GTK's, and stops refusing
  `XPCOG_BUILD_APP` there.
- `platform/CMakeLists.txt`: an `elseif(ANDROID)` **before** `elseif(UNIX)`,
  which Android otherwise falls into and fails on GIO. Most seams take the
  `Null*` implementations that already exist in `platform/src/common/` (tray,
  taskbar, accent colour, desktop identity, foreground); `MediaIntegration`,
  `Notifier`, `SecretStore`, `OpenUrl` and `FileManager` get JNI-backed ones.
- Settings and paths: `CommonSettings.cpp` derives them from `HOME` and `XDG_*`.
  On Android they come from `Context.getFilesDir()`/`getCacheDir()` across JNI;
  `Session` already takes the library and cache locations by injection.
- An `android-arm64-*` preset family (and `android-x64-*` for the emulator), the
  two port fixes above, and test discovery that does not run the binary.
  Adding a platform, presets and options is a **MINOR** bump when it ships.

### Interface

`app-android/`: a Gradle project, Kotlin and Jetpack Compose, over `uicore`
through a JNI bridge. That is the pattern the other two frontends already
follow -- each platform's own native toolkit over the shared application layer
-- and `cmake/CheckNoToolkit.cmake` keeps holding: the toolkit is in Kotlin, and
the C++ side links none.

- **Dispatcher**: `platform::Dispatcher` posts to the main `Looper`
  (`Handler.post` across JNI).
- **Playback in the background**: a Media3 `MediaSessionService` as the
  `MediaIntegration` -- the lock-screen and notification controls, Bluetooth and
  headset buttons, Android Auto, and the foreground service Android requires
  before it lets a process keep playing behind the screen.
- **Translations**: `uicore`'s `tr()` catalogue is reachable through the
  bridge; whether Android's own string resources are a better fit for the
  Compose half is undecided.
- **Packaging**: `libxpcog.so` (one shared library holding engine, codecs and
  bridge) plus `libvgmstream.so`, in the APK's `lib/arm64-v8a/`.

### Phases

1. **Headless engine in CI**: the presets, the two port fixes, a test job that
   runs `xpcog-tests` on an emulator, and host-built fixtures pushed beside it so
   the encoder-gated tests stop skipping.
2. **A player**: the Compose shell, playback, the media session, settings
   through `Context`, and HTTP through the platform. Files by path, for a
   sideloaded build with All-files access.
3. **Parity**: library, playlists, preferences, lyrics, scrobbling -- `uicore`
   already does the work; this is the interface over it.
4. **Play Store**: reading through the Storage Access Framework, without
   All-files access. Done; see *Phase 4: the Storage Access Framework* below.

## Risks not measured

- **The real-time callback under AAudio's low-latency mode.** The output
  callback is written to the rule (no lock, allocation or logging), but on a
  phone the scheduler, thermal throttling and Doze are different, and the
  spike played two short files.
- **Battery**: decoding and the emulator cores on a phone CPU, and how long
  the feeder thread keeps the device awake.
- **Size**: 38 MB stripped for the CLI, most of it FFmpeg and the emulator cores;
  an APK can split by ABI but not easily by codec.
- **Play policy** beyond storage: foreground-service types, and whether a
  player that reads game rips raises review questions.
- **The x86_64 emulator** was not tried; everything here is arm64 on a device.

## Progress

### Phase 1, first part

- **Presets**: `android-arm64-debug`, `android-arm64-release` and
  `android-x64-debug` (the emulator), headless, from `ANDROID_NDK_HOME`. See
  `docs/BUILDING.md`.
- **The two port fixes** above, in `vcpkg.json` and `ports/rubberband`.
- **`ctest` on a device.** `tools/android-run/android-run.sh` is `xpcog-tests`'
  `CROSSCOMPILING_EMULATOR`: it pushes the binary, the assets beside it,
  `libvgmstream.so` and the test data once per build and device, runs each case
  over `adb shell` with its arguments and exit status intact, and pulls back the
  listing file Catch2's discovery asks for -- discovery being deferred to test
  time (`DISCOVERY_MODE PRE_TEST`), so a build never needs a device.
- **The two harness failures**: on Android the golden captures and the
  swagger-ui directory are pushed with the binary and named relative to it.

`ctest --preset android-arm64-debug -j8` on the phone over wireless debugging:

```
100% tests passed out of 1020   (811 passed, 209 skipped)
Total Test time (real) =  24.37 sec
```

What the 209 are, from one more run of the whole suite in a single process
with Catch2's compact reporter, which prints each skip's message. That run
skipped 211, not 209: two tests skip when they share a process with the rest,
and run when ctest gives each its own. Which two was not established.

| Missing on the phone | Skips |
|---|---:|
| `flac` (and `metaflac`) | 64 |
| `ffmpeg`, with or without libmp3lame | 37 |
| `lame` | 6 |
| `mpcenc` | 3 |
| `wavpack` | 1 |
| **Encoders** | **111** |
| `XPCOG_PSF_CORPUS` | 44 |
| `XPCOG_VGM_CORPUS` | 9 |
| `XPCOG_SC55_ROMS` | 8 |
| `XPCOG_SYNTRAX_CORPUS`, `XPCOG_DSD_CORPUS`, `XPCOG_ADPLUG_CORPUS` | 6 each |
| `XPCOG_HIVELY_CORPUS`, `XPCOG_SOUNDFONT` | 5 each |
| `XPCOG_DSD_FILE`, `XPCOG_SID_CORPUS` | 3 each |
| `XPCOG_ORGANYA_CORPUS`, `XPCOG_MIDI_CORPUS` | 2 each |
| `XPCOG_SHORTEN_FILE` | 1 |
| **Corpora and files** | **100** |

**A pass that tested nothing.** The conformance test -- every codec against the
asymmetric reference signal, the check for swapped, duplicated or silent
channels -- *passes* on the phone, and says why only in a warning: it found no
encoder for FLAC, Vorbis, Opus, MP3, WavPack, AAC or ALAC, so "conformance was
not exercised". `test_ogg_chained` does the same for its Vorbis and Opus
cases. Neither appears in the skip count. On a device the 811 overstates what
ran, and the codecs' bit-exactness rests on the spike's hand comparison under
*Codecs* above, not on the suite.

### Set aside from phase 1

- **Fixtures built on the host.** The skips are the whole of the gap: about
  110 tests build their fixtures when they run, with `flac`, `ffmpeg`, `lame`,
  `mpcenc` or `wavpack`, and a phone has none of those.
- **A CI job** that builds `android-x64-debug` and runs it on an emulator.

Neither is being done for now: the player came first.

### Phase 2, first part: a player

`app-android/` (its README has the detail):

- **Build.** `XPCOG_BUILD_APP` is on for the `android-*` presets, and
  `XPCogOptions.cmake` derives `XPCOG_BUILD_ANDROID_APP` from it. That builds
  `libxpcog.so`, which holds the engine, codecs, `uicore` and the bridge, and
  exports one symbol, `JNI_OnLoad`. The Gradle project, AGP 9.5 and Kotlin
  2.5, picks it up from the preset's build tree. vcpkg stays out of Gradle.
- **Platform.** `platform/CMakeLists.txt` has an `ANDROID` branch before
  `UNIX`, made of `Null*` seams. The media integration is Kotlin's, so the
  native side has none.
- **Bridge.** It owns the `Session` and its dispatcher posts to the main looper
  through an `ALooper_addFd` pipe. Kotlin polls two revision counters per
  250 ms tick and reads playlist rows only as they scroll into view.
- **Interface.** Compose and Material 3, in the wallpaper's colours. It has a
  playlist, a now-playing bar with a seek slider and the transport, and a
  folder browser over shared storage. (All-files access, at first; phase 4
  replaced it with folder grants.)
- **Background playback.** A Media3 `MediaSessionService` over a
  `SimpleBasePlayer` that describes the engine rather than playing anything.
  That gives the notification, the lock screen and headset and Bluetooth
  buttons.

The debug APK is 97 MB, and `libxpcog.so` is 55 MB of it after stripping, at
`-O0`.

### Phase 2, second part: HTTP through the platform

- **The seam.** `core/include/xpcog/core/net/HttpTransport.hpp` is one request
  in, and the status, header lines and body chunks out through a sink that can
  stop it. Every request goes through it: `HttpSource` (and HLS, which fetches
  through whatever source claims the scheme) and the request-and-answer
  client behind Last.fm, ListenBrainz and the lyrics lookup, which
  `makeHttpClient()` now builds over the transport. libcurl is the built-in
  transport, in `core/src/net/CurlHttpTransport.cpp`, and the only place curl
  appears. A platform installs its own with `installHttpTransport()`.
- **Android's transport.** `app-android/jni/AndroidHttp.cpp` is installed in
  `JNI_OnLoad`, before the engine exists. It hands each request to
  `co.losno.xpcog.net.PlatformHttp`, which makes it with `HttpURLConnection` and
  calls back with what arrives. The worker threads that make requests are
  attached to the JVM on their first one. Redirects are followed in Kotlin,
  because `HttpURLConnection` will not follow one from http to https.
  A watchdog thread disconnects a request whose sink has cancelled it or whose
  deadline has passed, since a blocked read never comes back on its own to ask.
- **What it honours:** the system and Wi-Fi proxy, and the app's network
  security config, which trusts user-installed certificates as well as the
  system's and allows cleartext, because most internet radio is `http://`.
  Requests that carry a session key still go to https:// and refuse to be
  redirected away from it.
- **No curl on Android.** `XPCOG_WITH_CURL` (new, ON by default) is off in the
  android presets, and vcpkg.json leaves the `curl` default feature off
  Android. OpenSSL stays installed, because libarchive's `crypto` feature wants
  it, but nothing in `libxpcog.so` comes from it.
- **Add URL** in the playlist's toolbar, so a stream can be added at all.

On Linux the curl transport was checked against the same things the old code
was:
- an HTTPS file with a length, seekable;
- an Icecast stream over HTTP and over HTTPS;
- `tools/fake-radio`'s ICY station decoded byte-exactly (the 440 Hz sine's
  largest step was 0.01880 against a bound of 0.0188);
- a GET and a JSON POST through the client;
- `xpcog-tests`: 916 passed, 104 skipped.

### Phase 2, third part: the shipped assets

The SoundFont bank and the equaliser presets are opened by path, found beside
the executable. On Android the executable is the runtime's `app_process`, and
the APK is not a directory. Gradle packages `assets/soundfonts` and
`assets/equalizer` into the APK. `ShippedAssets.kt` copies them into no-backup
storage on the first launch after an install or update, with a stamp written
last so a copy cut short is redone. Core's new `setAssetDirectory()` then
answers instead of the executable's layout. That first launch took 1.3 s on the
phone against 1.2 s for later ones, which copy nothing.

### Phase 4: the Storage Access Framework

Every Android build now reads shared storage through folders the listener
grants with the system picker, with no storage permission at all, as Play
requires. There is one build, not a sideloaded one beside a Play one.

The design kept the paths. The plan above expected a `content://` source and a
sibling resolver threaded through every codec that opens a second file. Instead
the URLs stay `file:///storage/...`, so every codec that joins a sibling's name
onto a path is unchanged, and only the opening moved behind a seam:
`IFileAccess` in core (`FileAccess.hpp`), with open, status, list and
`opensByPath()`. The filesystem is the default and answers as before; the
Android player installs one that maps a path under `/storage` to a document in
the granted tree that holds it. The external storage provider's document IDs
are the path inside the volume (`primary:Music/Album/01.flac`), so the mapping
is arithmetic, not a walk. Only that provider is accepted.

What went through the seam:

- `FileSource`, now over a descriptor with its own 64 KiB read buffer. Every
  codec that opens its siblings through the registry (psflib's `_lib`,
  vgmstream's companions and `.txth`, playlists and cue sheets, APL) follows
  without a change.
- The scanner's folder walk, folder artwork, `.lrc` sidecars, the plugin
  cache's file stamps (the same numbers as before on the filesystem, so no
  cached row is invalidated), the MIDI companion bank and the SC-55 ROMs.
- Libraries that open by name: TagLib gets an `IOStream`, libarchive read
  callbacks, spessasynth a buffer (and sflist its open callback), libvgm's
  companion ROM a memory loader. Each only where `opensByPath()` is false, so
  the desktop players hand them paths exactly as before.

Tag writing stays path-only; Android has no tag editor and is not getting one.

Checked on the phone with Beatles FLACs, MIDI through the shipped bank and a
set of game rips that exercise each sibling route: USF, GSF and 2SF with their
libraries, NSF, NSFe and GBS through m3u, Spider-Man 2's streams through a
hidden `.vgmstream.txth`, Fall Guys' `.txtp` files naming FMOD banks, and a
folder cover beside PC-88 VGMs. Everything played. On Linux the suite is
unchanged: 916 passed, 104 skipped.

### Phase 3, first part: preferences, scrobbling and lyrics

A Preferences screen in Compose with the desktop pages that apply on a phone,
built on a generic bridge rather than a native method per row: get and set by
stored key, which runs `Session::settingChanged()` as the desktop dialogs do,
the closed lists from `SettingChoices.hpp`, and the catalogue's translations
by msgid, so the rows share the desktop wording and its Spanish. The Advanced
page is generated from `Settings::all()` as on the desktop, less the internal
keys. The equaliser gets its own page, with the presets, genre tracking and the
31 bands, where the desktop players have a pane.

ListenBrainz needed somewhere to keep its token. `platform::SecretStore` gained
a factory hook, `setSecretStoreFactory()`, used only where no store is built
in, and the Android bridge installs a Keystore-backed store through it. LRCLIB
is a setting like any other; what it needed was somewhere to show its answers,
so the player has a lyrics screen over the desktop panes' `LyricsPresenter`.

An empty Language setting now follows Android's own language list, passed in
at start, as the GTK player follows GLib's.

### Phase 3, second part: MobileCog's interface

The interface follows MobileCog's rather than the desktop players': a playlist
with art on its rows, swipes for queueing and removal and a menu on a hold; a
mini player at the foot; a Now Playing screen in the album's colours, with
MobileCog's palette and its held-button seeking; several playlists, switched
from the title; search, Sort By, Info and dragging rows in Edit mode. Where
MobileCog and the desktop disagree, the engine's behaviour wins: a sort is the
view's, as on the desktop, and search matches across title, artist and album.
Adding files shows the scan's progress, which the session already published.

The waveform seek bar and the visualisers came next, and needed no new engine
code: the session already analysed and cached waveforms for the desktop seek
bars, and the spectrum and oscilloscope read the playback tap with the
desktop's analyser, cursor and trigger. A setting written from the player now
bumps the bridge's state revision, so what shows a setting reads it again.

Last, the layouts. The razr is a clamshell, so the inner screen is wide only
in landscape; what it has that a slab phone does not is flex mode, half folded
on a table, and a cover screen that keeps the app running when closed. Now
Playing straddles the hinge in flex mode, puts the art beside the controls in
any window wider than tall, the cover screen's included, and sits beside the
playlist in a wide window. Settings were regrouped into MobileCog's sections,
the desktop pages kept beneath them.

Files handed over by other apps ("Open with", sharing) are copied into the
app's internal storage and opened from there, through `Session::openUrls`,
which plays the first of them and does not add again what the playlist
already holds. The app's external files directory was tried first and
failed: it lives under `/storage`, which `AndroidFiles` reads only through
granted folders.

