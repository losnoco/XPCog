#include "Credits.hpp"

#include "Translations.hpp"

#include <array>

namespace xpcog::app {
namespace {

constexpr std::array kPlayer = {
    Component{"SQLite", "public domain", XPCOG_TRANSLATE("library database")},
    Component{"miniaudio", "public domain / MIT-0", XPCOG_TRANSLATE("audio output")},
    Component{"zlib", "zlib licence", XPCOG_TRANSLATE("decompression, throughout")},
    Component{"libcurl", "curl licence", XPCOG_TRANSLATE("HTTP and internet radio")},
    Component{"OpenSSL", "Apache-2.0", XPCOG_TRANSLATE("HTTPS, under libcurl")},
    Component{"nlohmann/json", "MIT", XPCOG_TRANSLATE("reading the web services' replies")},
    Component{"cpp-httplib", "MIT", XPCOG_TRANSLATE("the remote control's HTTP server")},
    Component{"Swagger UI", "Apache-2.0", XPCOG_TRANSLATE("the remote control's documentation page")},
    Component{"libsoxr", "LGPL-2.1", XPCOG_TRANSLATE("sample-rate conversion")},
    Component{"Rubber Band", "GPL-2.0", XPCOG_TRANSLATE("pitch and tempo")},
    Component{"Signalsmith Stretch", "MIT", XPCOG_TRANSLATE("pitch and tempo")},
    Component{"FreeSurround", "GPL-2.0", XPCOG_TRANSLATE("upmixing stereo to surround")},
    Component{"dsd2pcm", "BSD", XPCOG_TRANSLATE("DSD to PCM conversion")},
    Component{"hdcd_decode2", "BSD-3-Clause", XPCOG_TRANSLATE("HDCD decoding")},
    Component{"LPC extrapolation", "ISC-style", XPCOG_TRANSLATE("gapless edges")},
    Component{"Brotli", "MIT", XPCOG_TRANSLATE("compression in the remote control's HTTP server")},
    Component{"libsamplerate", "BSD-2-Clause", XPCOG_TRANSLATE("resampling, under Rubber Band")},
    Component{"SLEEF", "BSL-1.0", XPCOG_TRANSLATE("vector maths, under Rubber Band")},
};

// The WinUI player draws its icons with the system's own Segoe Fluent Icons
// font, which ships with Windows and is not redistributed, so it has no row.
constexpr std::array kWinUI = {
    Component{"WinUI 3", "MIT", XPCOG_TRANSLATE("user interface")},
    Component{"Windows App SDK", "MIT", XPCOG_TRANSLATE("windowing, startup and single instance")},
    Component{"Win2D", "MIT", XPCOG_TRANSLATE("drawing the spectrum, the oscilloscope and the waveform")},
    Component{"C++/WinRT", "MIT", XPCOG_TRANSLATE("the Windows Runtime from C++")},
    Component{"dirent", "MIT", XPCOG_TRANSLATE("folder listing for the PSF cores")},
};

constexpr std::array kGtk = {
    Component{"GTK", "LGPL-2.1-or-later", XPCOG_TRANSLATE("user interface")},
    Component{"libadwaita", "LGPL-2.1-or-later", XPCOG_TRANSLATE("user interface")},
    Component{"GLib", "LGPL-2.1-or-later", XPCOG_TRANSLATE("D-Bus, media keys and notifications")},
    Component{"libsecret", "LGPL-2.1-or-later", XPCOG_TRANSLATE("the password store")},
};

// The Android player's own: Jetpack and the Kotlin runtime it is written
// in, all Apache-2.0, packaged into the APK by Gradle.
constexpr std::array kAndroid = {
    Component{"Jetpack Compose", "Apache-2.0", XPCOG_TRANSLATE("user interface")},
    Component{"Compose Material 3", "Apache-2.0", XPCOG_TRANSLATE("user interface")},
    Component{"AndroidX Core, Activity and Lifecycle", "Apache-2.0",
              XPCOG_TRANSLATE("the window, its lifecycle and the system bars")},
    Component{"Jetpack WindowManager", "Apache-2.0", XPCOG_TRANSLATE("the fold, for Now Playing half folded")},
    Component{"Media3", "Apache-2.0", XPCOG_TRANSLATE("the media session, its notification and the lock screen")},
    Component{"Kotlin standard library and coroutines", "Apache-2.0",
              XPCOG_TRANSLATE("the language the interface is written in")},
};

constexpr std::array kCodecs = {
    Component{"FLAC", "BSD-3-Clause", XPCOG_TRANSLATE("FLAC")},
    Component{"libogg / libvorbis", "BSD-3-Clause", XPCOG_TRANSLATE("Ogg Vorbis")},
    Component{"Opus / opusfile", "BSD-3-Clause", XPCOG_TRANSLATE("Opus")},
    Component{"minimp3", "CC0-1.0", XPCOG_TRANSLATE("MP3")},
    Component{"WavPack", "BSD-3-Clause", XPCOG_TRANSLATE("WavPack")},
    Component{"libmpcdec", "BSD-3-Clause", XPCOG_TRANSLATE("Musepack")},
    Component{"FFmpeg", "LGPL-2.1", XPCOG_TRANSLATE("AAC, ALAC, WMA and more")},
    Component{"TagLib", "LGPL-2.1 / MPL-1.1", XPCOG_TRANSLATE("tag reading")},
    Component{"UTF8-CPP", "BSL-1.0", XPCOG_TRANSLATE("text conversion, under TagLib")},
    Component{"libopenmpt", "BSD-3-Clause", XPCOG_TRANSLATE("tracker modules")},
    Component{"mpg123", "LGPL-2.1", XPCOG_TRANSLATE("MP3 samples, under libopenmpt")},
    Component{"Game Music Emu", "LGPL-2.1", XPCOG_TRANSLATE("console chiptunes")},
    Component{"libarchive", "BSD-2-Clause", XPCOG_TRANSLATE("archives, and the SC-55 ROMs")},
    Component{"bzip2", "bzip2-1.0.6", XPCOG_TRANSLATE("bzip2 archives, under libarchive")},
    Component{"XZ Utils (liblzma)", "0BSD", XPCOG_TRANSLATE("XZ and LZMA archives, under libarchive")},
    Component{"LZ4", "BSD-2-Clause", XPCOG_TRANSLATE("LZ4 archives, under libarchive")},
    Component{"Zstandard", "BSD-3-Clause", XPCOG_TRANSLATE("Zstandard archives, under libarchive")},
    Component{"vgmstream", "ISC", XPCOG_TRANSLATE("game streaming formats")},
    Component{"libsidplayfp", "GPL-2.0", XPCOG_TRANSLATE("Commodore 64 SID")},
    Component{"AdPlug", "LGPL-2.1", XPCOG_TRANSLATE("AdLib and OPL2 formats")},
    Component{"libbinio", "LGPL-2.1", XPCOG_TRANSLATE("AdPlug's file reading")},
    Component{"libvgm", "GPL-2.0", XPCOG_TRANSLATE("VGM, S98, DRO and GYM")},
    Component{"Hively replayer", "not stated in its sources", XPCOG_TRANSLATE("AHX and Hively modules")},
    Component{"blip_buf", "LGPL-2.1", XPCOG_TRANSLATE("band-limited synthesis, under Hively and melonDS")},
    Component{"libjaytrax", "GPL-3.0-only", XPCOG_TRANSLATE("Syntrax modules")},
    Component{"SpessaSynth Core", "Apache-2.0", XPCOG_TRANSLATE("SoundFont synthesis")},
    Component{"Nuked OPL3", "GPL-2.0", XPCOG_TRANSLATE("OPL3 synthesis")},
    Component{"Chocolate Doom OPL music", "GPL-2.0-or-later", XPCOG_TRANSLATE("OPL MIDI playback, under Nuked OPL3")},
    Component{"Nuked SC-55", "MAME licence", XPCOG_TRANSLATE("Roland SC-55 emulation")},
    Component{"psflib", "not stated in its sources", XPCOG_TRANSLATE("the PSF container")},
    Component{"HighlyExperimental", "not stated in its sources", XPCOG_TRANSLATE("PSF and PSF2 (PlayStation)")},
    Component{"HighlyQuixotic", "not stated in its sources", XPCOG_TRANSLATE("QSF (Capcom QSound)")},
    Component{"HighlyTheoretical", "GPL-3.0", XPCOG_TRANSLATE("DSF and SSF (Sega)")},
    Component{"lazyusf2", "GPL-2.0", XPCOG_TRANSLATE("USF (Nintendo 64)")},
    Component{"mGBA", "MPL-2.0", XPCOG_TRANSLATE("GSF (Game Boy Advance)")},
    Component{"snes9x", "Snes9x licence", XPCOG_TRANSLATE("SNSF (Super Nintendo)")},
    Component{"melonDS", "GPL-3.0-or-later", XPCOG_TRANSLATE("2SF (Nintendo DS)")},
    Component{"FatFs", "FatFs licence (BSD-style)", XPCOG_TRANSLATE("a FAT file system, under melonDS")},
    Component{"Dolphin", "GPL-2.0-or-later", XPCOG_TRANSLATE("JIT helpers, under melonDS")},
    Component{"xxHash", "BSD-2-Clause", XPCOG_TRANSLATE("hashing, under melonDS")},
    Component{"tiny-AES-c", "Unlicense", XPCOG_TRANSLATE("AES, under melonDS")},
    Component{"SHA-1 (Steve Reid)", "public domain", XPCOG_TRANSLATE("SHA-1, under melonDS")},
    Component{"SSEQPlayer", "not stated in its sources", XPCOG_TRANSLATE("NCSF (Nintendo DS)")},
};

// "not stated in its sources" above means exactly that: the vendored copy
// carries no licence text or header, and neither does Cog's. It is said
// rather than filled in from memory.
//
// Credited to whoever made them. For four of these nobody has stated a licence
// the player could rely on -- docs/PORTING.md's "Known gaps" says so, and Cog
// ships the same data under the same silence -- so the column names the rights
// holder rather than inventing terms.
constexpr std::array kData = {
    Component{"GeneralUser GS", "S. Christian Collins, SFe Team",
              XPCOG_TRANSLATE("the bundled SoundFont bank, free to use in software")},
    Component{"Cog equaliser presets", "the Cog authors, GPL-2.0-or-later", XPCOG_TRANSLATE("the equaliser's preset list")},
    Component{"YRW801 sample ROM", "Yamaha", XPCOG_TRANSLATE("OPL4 wavetable, under libvgm")},
    Component{"Commodore 64 ROMs", "Commodore", XPCOG_TRANSLATE("KERNAL, BASIC and character ROMs for SID")},
    Component{"PlayStation BIOS", "Sony", XPCOG_TRANSLATE("under HighlyExperimental")},
    Component{"Organya wavetable", "Pixel", XPCOG_TRANSLATE("Organya and PixTone sounds")},
    Component{"AdPlug song database", "public domain", XPCOG_TRANSLATE("AdPlug's per-song fixes")},
};

}  // namespace

std::span<const Component> playerComponents() { return kPlayer; }
std::span<const Component> winuiComponents() { return kWinUI; }
std::span<const Component> gtkComponents() { return kGtk; }
std::span<const Component> androidComponents() { return kAndroid; }
std::span<const Component> codecComponents() { return kCodecs; }
std::span<const Component> dataComponents() { return kData; }

std::string privacyPolicyUrl() {
    // currentLanguage() is the catalogue that loaded, so a Spanish desktop
    // reading the English interface (no catalogue for its variant) gets the
    // English page, which is the language it is reading.
    if (currentLanguage() == "es") {
        return "https://cog.losno.co/es/xpcog/privacy";
    }
    return "https://cog.losno.co/xpcog/privacy";
}

}  // namespace xpcog::app
