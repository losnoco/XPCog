# xpcog-platform is where OS-specific behaviour lives.
#
# It used to be the layer where Qt was allowed -- QtCore, QtGui and, on Linux,
# QtDBus -- so that core did not have to carry it. It now links **no UI toolkit at
# all**: the OS APIs here are Win32, C++/WinRT, CoreFoundation, MediaPlayer.framework
# and GDBus, none of which needs one, and the four public headers speak
# std::string, xpcog::Url, std::vector<std::byte> and xpcog::Signal.
#
# What that buys is substitutability. app/ can be rewritten in a different toolkit
# -- which is what happened twice, Qt to wx and wx to WinUI, without this
# directory changing for either --
# and the tests can link it without starting an application object.
#
# The one thing a toolkit was doing invisibly is thread marshalling: SMTC calls
# back on a WinRT thread and MediaPlayer.framework on a dispatch queue, and Qt's
# queued connections absorbed that. MediaIntegration::create() takes a dispatcher
# instead, so the hop is explicit and the caller decides what "the UI thread"
# means. GDBus needs none, because a GMainLoop already delivers on it.
#
# Occupants:
#   Settings       registry / CFPreferences / a file, and the paths around them
#   MediaIntegration  MPNowPlayingInfoCenter / SMTC / MPRIS
#   TrayIcon       StatusNotifierItem on Linux; the WinUI player draws its own
#   TaskbarIntegration ITaskbarList3 done; NSDockTile outstanding
#   FileManager    revealing a file and moving it to the trash
#   Foreground     AllowSetForegroundWindow, Windows only
#   AccentColour   the desktop's accent colour; nothing to read on Linux

add_library(xpcog-platform STATIC
    src/common/FileSettingsStore.cpp
    src/common/FileSettingsStore.hpp
)

# Exactly one implementation of each seam is compiled, chosen here rather than by
# #ifdef inside one file. Adding a platform is a new file and a new branch, with
# no existing code to disturb.
if(WIN32)
    target_sources(xpcog-platform PRIVATE
        src/windows/WinString.hpp
        src/windows/Foreground.cpp
        src/windows/WindowsSettings.cpp
        src/windows/WindowsFileManager.cpp
        src/windows/WindowsAccentColour.cpp
        src/common/NullTrayIcon.cpp
        src/common/NullDesktopIdentity.cpp
        src/windows/WindowsTaskbarIntegration.cpp
        src/windows/WindowsMediaIntegration.cpp
        src/windows/WindowsSecretStore.cpp
        src/windows/WindowsOpenUrl.cpp
        src/common/NullSecretStore.cpp
        src/common/NullNotifier.cpp)

    # Shell32 for SHChangeNotify and SHGetKnownFolderPath; Ole32 for the COM
    # apartment calls and CoTaskMemFree; Advapi32 for the registry. WindowsApp is
    # the umbrella carrying the WinRT entry points (RoGetActivationFactory and
    # friends) that C++/WinRT is built on; linking a narrower static alternative
    # is explicitly discouraged. ShCore and Shlwapi are for the synchronous COM
    # stream the artwork takes -- see WindowsMediaIntegration.cpp.
    #
    # The C++/WinRT headers themselves come from the Windows SDK's cppwinrt
    # include directory, which a developer environment already puts on INCLUDE,
    # so there is no NuGet package to restore.
    target_link_libraries(xpcog-platform PRIVATE
        Shell32.lib Ole32.lib Advapi32.lib WindowsApp.lib ShCore.lib Shlwapi.lib)
    # Credential Manager, behind src/windows/WindowsSecretStore.cpp. CredWriteW
    # and friends are in Advapi32 above, so this is only the capability flag.
    target_compile_definitions(xpcog-platform PRIVATE XPCOG_HAS_SECRET_STORE=1)
elseif(ANDROID)
    # Before UNIX, which Android also is, and whose branch wants GLib and D-Bus.
    #
    # Every seam takes its null implementation for now. The media session --
    # the notification, the lock screen, headset buttons -- is real, but it is a
    # Media3 service in Kotlin reading the engine's state through the JNI
    # bridge, not a MediaIntegration here: Media3 is a Java library, and the
    # service has to be an Android component in its own right to keep the
    # process playing behind the screen. See app-android/README.md.
    #
    # Settings and paths are CommonSettings' XDG rules. The bridge points
    # XDG_CONFIG_HOME, XDG_DATA_HOME and XDG_CACHE_HOME at the app's own
    # directories before anything reads them, which is what those variables are
    # for: where this platform keeps an application's configuration, data and
    # cache.
    target_sources(xpcog-platform PRIVATE
        src/common/Foreground.cpp
        src/common/NullTaskbarIntegration.cpp
        src/common/NullMediaIntegration.cpp
        src/common/NullTrayIcon.cpp
        src/common/NullDesktopIdentity.cpp
        src/common/NullFileManager.cpp
        src/common/NullAccentColour.cpp
        src/common/NullSecretStore.cpp
        src/common/NullNotifier.cpp
        src/common/NullOpenUrl.cpp
        src/common/CommonSettings.cpp)
elseif(UNIX)
    target_sources(xpcog-platform PRIVATE
        src/common/Foreground.cpp
        src/common/NullTaskbarIntegration.cpp
        src/common/CommonSettings.cpp
        src/common/NullAccentColour.cpp
        src/linux/GioFileManager.cpp
        src/linux/GioOpenUrl.cpp
        src/linux/GDbusMediaIntegration.cpp
        src/linux/SniTrayIcon.cpp
        src/linux/DesktopIdentity.cpp
        src/linux/GDbusNotifier.cpp
        src/common/NullSecretStore.cpp
        src/common/NullNotifier.cpp)


    # MPRIS is D-Bus, and GDBus is the binding. REQUIRED rather than optional: a
    # Linux desktop without a session bus is possible, which the code handles at
    # run time, but a build environment without GLib development files is broken
    # and should say so at configure time rather than produce a player with no
    # remote control and no explanation.
    #
    # GDBus rather than libdbus-1 for one decisive reason: a GTK application's
    # main loop *is* a GMainLoop on the default main context, so an object
    # registered from the GUI thread has its method calls delivered on the GUI
    # thread. That is the guarantee QtDBus was quietly providing, and libdbus-1
    # would mean rebuilding it with a pump thread and a marshalling hop.
    #
    # From the system via pkg-config rather than as a vcpkg dependency of ours:
    # GLib is already present, both on any desktop and in vcpkg_installed, since
    # the toolkit's own port depends on GTK.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XPCOG_GIO REQUIRED IMPORTED_TARGET gio-2.0 glib-2.0 gobject-2.0)
    target_link_libraries(xpcog-platform PRIVATE PkgConfig::XPCOG_GIO)
    # Selects the GDBus notifier over the refusing one; see
    # src/common/NullNotifier.cpp.
    target_compile_definitions(xpcog-platform PRIVATE XPCOG_HAS_GIO=1)

    # The password store, which is libsecret on this platform.
    #
    # Below the GIO block on purpose: find_package(PkgConfig) happens there, and
    # pkg_check_modules before it produces a malformed if() deep inside
    # FindPkgConfig rather than saying what is wrong. It configured anyway in a
    # tree where something earlier had already loaded PkgConfig, which is the
    # kind of accident that holds until the one build that does not.
    #
    # Optional rather than REQUIRED, unlike GLib above, and the difference is
    # what happens without it. No GLib means no MPRIS and no explanation, which
    # is a broken build; no libsecret means a player that plays and declines to
    # keep a Last.fm session, which is a defined state the interface already
    # reports -- see uicore/src/RemoteToken.hpp on why refusing beats writing a
    # token into the settings.
    #
    # The schema is wxSecretStore's, byte for byte, so the records the wx build
    # made are the records this reads. src/linux/LibSecretStore.cpp says why that
    # is not a detail.
    pkg_check_modules(XPCOG_SECRET QUIET IMPORTED_TARGET libsecret-1)
    if(TARGET PkgConfig::XPCOG_SECRET)
        target_sources(xpcog-platform PRIVATE src/linux/LibSecretStore.cpp)
        target_link_libraries(xpcog-platform PRIVATE PkgConfig::XPCOG_SECRET)
        target_compile_definitions(xpcog-platform PRIVATE XPCOG_HAS_SECRET_STORE=1)
        message(STATUS "XPCog: libsecret ${XPCOG_SECRET_VERSION} for the password store")
    else()
        message(STATUS "XPCog: no libsecret; the password store reports itself "
                       "unavailable and scrobbling will say so")
    endif()

    # The application ID, for MPRIS's DesktopEntry and for the process name a
    # shell matches a window against. From the build rather than from a literal
    # in the source because packaging/linux/ installs the file both of those
    # point at: two spellings of it would be a panel that finds no icon, and no
    # error anywhere to say which of the two was wrong.
    target_compile_definitions(xpcog-platform
        PRIVATE XPCOG_DESKTOP_ID="${XPCOG_DESKTOP_ID}")
else()
    target_sources(xpcog-platform PRIVATE
        src/common/Foreground.cpp
        src/common/NullTaskbarIntegration.cpp
        src/common/NullMediaIntegration.cpp
        src/common/NullTrayIcon.cpp
        src/common/NullDesktopIdentity.cpp
        src/common/NullFileManager.cpp
        src/common/NullAccentColour.cpp
        src/common/CommonSettings.cpp)
endif()

add_library(XPCog::platform ALIAS xpcog-platform)

target_include_directories(xpcog-platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(xpcog-platform
    PUBLIC  xpcog-core
    PRIVATE XPCog::warnings)

set_target_properties(xpcog-platform PROPERTIES FOLDER platform)
