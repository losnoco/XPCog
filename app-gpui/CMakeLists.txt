# The player: one interface for Windows and Linux, written in Rust on GPUI Kit.
#
# Three targets, and the split between them is the split between languages:
#
#   xpcog_gpui     the Rust crate, as a static library. Corrosion drives cargo
#                  and imports the result.
#   xpcog-bridge   the C++ half of the seam (bridge/), and the glue cxx
#                  generates from src/ffi.rs, in one library. Toolkit-free, and
#                  cmake/CheckNoToolkit.cmake holds it to that.
#   xpcog-gpui     the executable: main.cpp and a link line.
#
# What this links, and what nothing below it may: GPUI is named in exactly one
# place in the tree, app-gpui/Cargo.toml. docs/GPUIPORT.md has the rest.

include(FetchContent)

# Pinned to a tag: Corrosion decides how cargo is invoked and what its output is
# called, and a build that changes shape because a branch moved is the kind
# nobody can bisect.
FetchContent_Declare(Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG        v0.6.1
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(Corrosion)

# The self-test is part of the player's own binary -- `xpcog-gpui --selftest`
# -- because what it tests is that binary: the window, the bridge and the link
# line together. It is compiled in wherever the tests are built and nowhere
# else, so a build made with XPCOG_BUILD_TESTS=OFF carries none of it.
set(_xpcog_gpui_features "")
if(XPCOG_BUILD_TESTS)
    list(APPEND _xpcog_gpui_features selftest)
endif()
# The SC-55's front panel comes with the MIDI build: without it there is no
# emulator to render a panel state, and no reason to carry the 776 KiB
# photograph of the hardware that the crate embeds for it.
if(XPCOG_WITH_MIDI)
    list(APPEND _xpcog_gpui_features sc55)
endif()

corrosion_import_crate(
    MANIFEST_PATH "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
    CRATES        xpcog_gpui
    CRATE_TYPES   staticlib
    FEATURES      ${_xpcog_gpui_features}
    LOCKED)

# src/ffi.rs is the one file with a #[cxx::bridge] in it. This generates the C++
# for it as a library, and the hand-written half of the seam goes into the same
# library rather than one of its own: the generated code calls Bridge.cpp and
# Bridge.cpp calls the generated code, and two static libraries that need each
# other are a link order nobody can write down.
corrosion_add_cxxbridge(xpcog-bridge
    CRATE xpcog_gpui
    FILES ffi.rs)

target_sources(xpcog-bridge PRIVATE
    bridge/Bridge.cpp
    bridge/Bridge.hpp)

# PUBLIC because the generated header includes Bridge.hpp.
target_include_directories(xpcog-bridge PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/bridge")

target_link_libraries(xpcog-bridge
    PUBLIC  xpcog-uicore xpcog-codecs
    PRIVATE XPCog::warnings)

if(XPCOG_WITH_MIDI)
    target_compile_definitions(xpcog-bridge PRIVATE XPCOG_HAVE_SC55_PANEL=1)
    target_link_libraries(xpcog-bridge PRIVATE vendor-nuked-sc55)
endif()

# The window's app_id on Wayland, which is how a compositor finds the icon and
# the desktop file. One spelling, the root CMakeLists.txt's.
target_compile_definitions(xpcog-bridge PRIVATE XPCOG_DESKTOP_ID="${XPCOG_DESKTOP_ID}")

set_target_properties(xpcog-bridge PROPERTIES FOLDER app-gpui)

add_executable(xpcog-gpui main.cpp)

# What the crate itself needs from the system, which a static library cannot
# say for itself: `cargo rustc -- --print native-static-libs` is where this list
# comes from, less the C runtime the C++ link brings anyway. GPUI opens Wayland,
# Vulkan and the rest at run time, so only its X11 and font dependencies are
# link-time ones. From the distribution through pkg-config, never vcpkg: these
# are the desktop's own libraries.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XPCOG_GPUI_NATIVE REQUIRED IMPORTED_TARGET
        xcb freetype2 xkbcommon xkbcommon-x11)
    target_link_libraries(xpcog_gpui INTERFACE PkgConfig::XPCOG_GPUI_NATIVE ${CMAKE_DL_LIBS})
endif()

target_link_libraries(xpcog-gpui PRIVATE xpcog-bridge xpcog_gpui XPCog::warnings)

# Beside the assets, like the CLI: AssetPath.hpp resolves them relative to the
# binary.
add_dependencies(xpcog-gpui xpcog-assets)

# The target is named for what it is built on; the file is named for what it
# is. `XPCog` is what the desktop entry, the installer and every shortcut a
# listener already has are pointed at.
set_target_properties(xpcog-gpui PROPERTIES
    OUTPUT_NAME "XPCog"
    FOLDER app-gpui)

if(WIN32)
    # The icon, the manifest and the version block Explorer reads. The
    # resource script is configured, so the version in it is the project's and
    # is written nowhere else.
    set(XPCOG_COPYRIGHT "Copyright © 2026 the XPCog authors. Copyright © 2005–2026 Vincent Spader, Christopher Snowhill and the Cog authors.")
    set(XPCOG_RC_VERSION
        "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
    file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}/assets/icons/xpcog.ico" XPCOG_RC_ICON)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/XPCog.manifest" XPCOG_RC_MANIFEST)
    configure_file(XPCog.rc.in "${CMAKE_CURRENT_BINARY_DIR}/XPCog.rc" @ONLY)
    target_sources(xpcog-gpui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/XPCog.rc")
    # rc.exe's dependencies are invisible to the build otherwise, and a changed
    # icon would not relink.
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/XPCog.rc"
        APPEND PROPERTY OBJECT_DEPENDS "${XPCOG_RC_ICON};${XPCOG_RC_MANIFEST}")
    # The manifest is the resource script's; the linker must not write a
    # second one.
    target_link_options(xpcog-gpui PRIVATE "/MANIFEST:NO")

    # A window, not a console -- and main.cpp's entry point there is wmain,
    # for the reason it gives, which the linker has to be told when the
    # subsystem is not the console's.
    set_target_properties(xpcog-gpui PROPERTIES WIN32_EXECUTABLE ON)
    target_link_options(xpcog-gpui PRIVATE "/ENTRY:wmainCRTStartup")

    # Rust always links the release C runtime, and the few crates that compile
    # C++ of their own (cxx's glue is one) follow it. In a Debug tree
    # everything else here is built against the debug runtime, and MSVC refuses
    # to link C++ objects that disagree about that. So those crates are told to
    # use the debug runtime too, and the release one Rust's own objects name
    # is left off the line: the two export the same functions.
    corrosion_set_env_vars(xpcog_gpui
        "CFLAGS=$<$<CONFIG:Debug>:-MDd>"
        "CXXFLAGS=$<$<CONFIG:Debug>:-MDd>")
    target_link_options(xpcog-gpui PRIVATE "$<$<CONFIG:Debug>:/NODEFAULTLIB:msvcrt>")
else()
    install(TARGETS xpcog-gpui RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    xpcog_install_linux_runtime(xpcog-gpui)
endif()
