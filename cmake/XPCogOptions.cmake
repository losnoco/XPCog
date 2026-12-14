# Build-shape options. Codec toggles live next to their xpcog_add_codec() call.

# The player. Which toolkit it is written in follows the platform rather than an
# option, because each platform has exactly one: WinUI 3 on Windows (app-winui/),
# GTK4 and libadwaita on Linux (app-gtk/), Jetpack Compose on Android
# (app-android/). macOS is not a target -- Cog is the player there -- so the
# option is refused on it; a headless build of core, codecs and xpcog-cli still
# configures anywhere.
#
# On Android "the player" is half of one: CMake builds libxpcog.so, the engine
# behind a JNI bridge, and Gradle builds the Kotlin interface around it and
# packages the two. See app-android/README.md.
option(XPCOG_BUILD_APP   "Build the player (WinUI 3 on Windows, GTK4 on Linux, Compose on Android)" ON)

# Which frontend that means, as two plain variables the rest of the build reads.
# Not options: a cache entry would let a tree ask for the wrong one.
set(XPCOG_BUILD_WINUI_APP OFF)
set(XPCOG_BUILD_GTK_APP OFF)
set(XPCOG_BUILD_ANDROID_APP OFF)
if(XPCOG_BUILD_APP)
    if(WIN32)
        set(XPCOG_BUILD_WINUI_APP ON)
    elseif(ANDROID)
        set(XPCOG_BUILD_ANDROID_APP ON)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(XPCOG_BUILD_GTK_APP ON)
    else()
        message(FATAL_ERROR
                "XPCog's player is built for Windows, Linux and Android only; there is none "
                "for ${CMAKE_SYSTEM_NAME}. Configure with -D XPCOG_BUILD_APP=OFF "
                "for core, codecs and xpcog-cli alone.")
    endif()
endif()
option(XPCOG_BUILD_CLI   "Build the headless xpcog-cli"    ON)
option(XPCOG_BUILD_TESTS "Build the test suite"            ON)

option(XPCOG_WITH_FLAC   "FLAC decoder"                    ON)
option(XPCOG_WITH_PLAYLISTS "M3U and PLS playlist containers" ON)
option(XPCOG_WITH_CUESHEET  "Cue sheet container and decoder"  ON)

# Deferred to later milestones; the options exist now so the wiring is stable.
option(XPCOG_WITH_FFMPEG    "FFmpeg decoder (M1b)"         OFF)
option(XPCOG_WITH_VORBIS    "Ogg Vorbis decoder"           ON)
option(XPCOG_WITH_OPUS      "Opus decoder"                 ON)
option(XPCOG_WITH_OGGCHAIN  "Chained Ogg files as subsongs" ON)
option(XPCOG_WITH_MINIMP3   "MP3 decoder (vendored minimp3)" ON)
option(XPCOG_WITH_WAVPACK   "WavPack decoder"              ON)
# APE has no option of its own and will not get one: Cog has no native
# Monkey's Audio decoder, and claims .ape from its FFmpeg plugin, which
# XPCOG_WITH_FFMPEG already does here. What Cog does have and this lacked is
# the .apl link container, which is XPCOG_WITH_APL below.
option(XPCOG_WITH_APL       "Monkey's Audio Link (.apl) container" ON)
option(XPCOG_WITH_MUSEPACK  "Musepack decoder (libmpcdec)"  OFF)
option(XPCOG_WITH_TAGLIB    "TagLib tag reading"           ON)
# MIDI is staged; see docs/MIDI.md. This switches on the container and the
# sequencer, and each synth follows behind it. OFF until one of them can
# answer, on the rule the PSF container set: a decoder that cannot decode is
# worse than a format the player does not claim.
option(XPCOG_WITH_MIDI      "MIDI sequencing (midi_processing)" OFF)
option(XPCOG_WITH_DSD       "DSD files: DSF and DSDIFF"     ON)
option(XPCOG_WITH_HTTP      "HTTP and internet radio source" ON)
# The transport under it. OFF leaves the build to a transport its platform
# installs at run time (core/include/xpcog/core/net/HttpTransport.hpp), which is
# what the Android player does: its requests have to go through the system's
# own HTTP stack to honour its proxy and certificates.
option(XPCOG_WITH_CURL      "libcurl as the built-in HTTP transport" ON)
option(XPCOG_WITH_HLS       "HTTP Live Streaming (.m3u8)"  ON)
option(XPCOG_WITH_OPENMPT   "Tracker modules (libopenmpt)" ON)
option(XPCOG_WITH_GME       "Game music rips (Game_Music_Emu)" ON)
option(XPCOG_WITH_HIVELY    "AHX and Hively tracker modules (vendored hvl_replay)" ON)
option(XPCOG_WITH_ADPLUG   "AdLib and OPL2 formats (AdPlug)" OFF)
option(XPCOG_WITH_ORGANYA  "Cave Story music (.org)" ON)
option(XPCOG_WITH_SYNTRAX  "Syntrax modules (.jxs, vendored libjaytrax)" ON)
option(XPCOG_WITH_SILENCE  "silence:// tracks, for gaps and failed opens" ON)
option(XPCOG_WITH_LIBVGM   "VGM, S98, DRO and GYM chip logs (libvgm)" OFF)
option(XPCOG_WITH_ARCHIVE   "Archive source (libarchive)" ON)
option(XPCOG_WITH_VGMSTREAM "Video-game streamed audio (vgmstream)" OFF)
option(XPCOG_WITH_PSF       "PSF container (HighlyComplete; cores land separately)" OFF)
option(XPCOG_WITH_SID       "Commodore 64 tunes (libsidplayfp)" OFF)

# The REST remote control. OFF for a bare `cmake` and ON in the presets, which is
# XPCOG_WITH_FFMPEG's rule -- but off here for a second reason the others do not
# have. The wx player's single-instance code made the argument against this
# program owning a listening socket at all: "the firewall asks the user to approve a *music
# player* wanting network access, which is alarming, unanswerable and entirely
# self-inflicted." That argument stands, and it is answered twice over as well.
# This decides whether a server is *built*; `remoteEnable` decides whether it
# ever listens, and it is false by default. A packager who wants neither has this
# switch, and a build that never compiles a server is the strongest form of the
# answer.
option(XPCOG_WITH_REST "REST remote-control server (cpp-httplib)" OFF)

# Last.fm scrobbling, disabled for now and OFF in every preset as well. Not
# removed: the client, the account and the preferences page all still compile
# (and core's Last.fm tests still run), so turning it back on is this switch and
# nothing else. Off, the session builds no Last.fm account and no scrobbler for
# it, and both preferences dialogs leave the Last.fm page out, as they already
# did for a session without one. ListenBrainz is separate and unaffected.
option(XPCOG_WITH_LASTFM "Last.fm scrobbling (disabled for now)" OFF)

# Sanitizers are opt-in; the RT-safety work in M1a wants them available early.
set(XPCOG_SANITIZE "" CACHE STRING "Sanitizers, e.g. address;undefined")
