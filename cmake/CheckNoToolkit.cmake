# The layering rules, enforced rather than documented.
#
# Invoked in script mode (cmake -P) by the xpcog-no-toolkit target.
#
# **1. Nothing in C++ anywhere includes a UI toolkit.** There have been four --
# Qt, wxWidgets, then GTK4 on Linux beside WinUI 3 on Windows -- and each was
# removed in its turn (docs/WXPORT.md, GTKPORT.md, WINUIPORT.md, GPUIPORT.md).
# The interface is now a Rust crate on GPUI Kit, so there is no C++ file in
# which a toolkit's header belongs. This is what stops one coming back by
# accident -- a file copied from an older branch, or a habit. If one is ever
# wanted again that is a decision, and a decision can edit this file.
#
# **2. core, codecs, uicore, platform's public headers and the player's bridge
# name no GLib either.** GLib and GIO are not a toolkit, and they are
# legitimate in exactly one place: platform/src/linux, where GDBus is how MPRIS,
# notifications and the tray are spoken. Anywhere lower they would make core
# Linux-only in a way that compiles fine on Linux and is found on the first
# Windows build. The bridge (app-gpui/bridge) is held to the same rule: it is
# a facade over uicore that both platforms compile, and what it needs from the
# desktop it asks platform/ for.
#
# The Rust side needs no scan. The crate cannot include a C++ header at all;
# what it can reach of the layers below is what app-gpui/src/ffi.rs declares.
#
# The check that replaced this one was CheckNoQt.cmake, scoped to core alone. It
# had become tautological: with Qt gone from the tree it could only ever pass.

if(NOT DEFINED XPCOG_ROOT_DIR)
    message(FATAL_ERROR "CheckNoToolkit.cmake: XPCOG_ROOT_DIR not set")
endif()

get_filename_component(XPCOG_ROOT_DIR "${XPCOG_ROOT_DIR}" ABSOLUTE)

# vendor/ is third-party source that is not ours to police, and build trees hold
# generated copies of everything.
set(_excluded "/vendor/" "/build/" "/vcpkg_installed/")

function(xpcog_gather out)
    set(_found "")
    foreach(_dir IN LISTS ARGN)
        file(GLOB_RECURSE _batch
            "${XPCOG_ROOT_DIR}/${_dir}/*.c"
            "${XPCOG_ROOT_DIR}/${_dir}/*.cpp"
            "${XPCOG_ROOT_DIR}/${_dir}/*.h"
            "${XPCOG_ROOT_DIR}/${_dir}/*.hpp"
            "${XPCOG_ROOT_DIR}/${_dir}/*.mm")
        list(APPEND _found ${_batch})
    endforeach()

    set(_kept "")
    foreach(_file IN LISTS _found)
        set(_skip FALSE)
        foreach(_pattern IN LISTS _excluded)
            if(_file MATCHES "${_pattern}")
                set(_skip TRUE)
            endif()
        endforeach()
        if(NOT _skip)
            list(APPEND _kept "${_file}")
        endif()
    endforeach()
    set(${out} "${_kept}" PARENT_SCOPE)
endfunction()

function(xpcog_scan label regex advice)
    set(_offenders "")
    foreach(_file IN LISTS ARGN)
        file(STRINGS "${_file}" _hits REGEX "${regex}")
        if(_hits)
            file(RELATIVE_PATH _rel "${XPCOG_ROOT_DIR}" "${_file}")
            foreach(_hit IN LISTS _hits)
                string(STRIP "${_hit}" _hit)
                list(APPEND _offenders "  ${_rel}: ${_hit}")
            endforeach()
        endif()
    endforeach()

    if(_offenders)
        string(REPLACE ";" "\n" _message "${_offenders}")
        message(FATAL_ERROR "${label}\n${_message}\n${advice}")
    endif()
endfunction()

# --- 1. No toolkit, anywhere -----------------------------------------------
xpcog_gather(_everything core codecs platform uicore app-gpui tools tests packaging)
set(_decision "If it is coming back, that is a decision -- edit cmake/CheckNoToolkit.cmake.")
xpcog_scan(
    "Qt was removed from this project, but Qt includes were found:"
    # Q followed by a capital, which is what every Qt header is: QString,
    # QObject, QtGlobal, QtCore/QApplication. Matching a bare Q caught our own
    # files too -- Query.hpp in core/src/remote was reported as Qt coming back --
    # and a check that cannot tell a false positive from the thing it guards is
    # one people learn to work around.
    "^[ \t]*#[ \t]*include[ \t]*[<\"]Qt?[A-Z]"
    "${_decision}"
    ${_everything})
xpcog_scan(
    "wxWidgets was removed from this project in 3.0.0, but wx includes were found:"
    "^[ \t]*#[ \t]*include[ \t]*[<\"]wx/"
    "${_decision}"
    ${_everything})
xpcog_scan(
    "GTK and libadwaita were removed from this project in 6.0.0, but their includes were found:"
    "^[ \t]*#[ \t]*include[ \t]*[<\"](gtk/|gdk/|adwaita\\.h|graphene|cairo)"
    "${_decision}"
    ${_everything})
xpcog_scan(
    # Microsoft.UI.*, and only that: platform/ uses Windows.* -- SMTC, the
    # taskbar, the credential locker -- which is the operating system, not a
    # toolkit, and is no more a layering fault than calling Win32.
    "WinUI was removed from this project in 6.0.0, but its includes were found:"
    "^[ \t]*#[ \t]*include[ \t]*[<\"](winrt/Microsoft\\.UI|winrt/Microsoft\\.Graphics\\.Canvas|microsoft\\.ui\\.)"
    "${_decision}"
    ${_everything})

# --- 2. No GLib outside platform/src/linux ----------------------------------
set(_glib_regex "^[ \t]*#[ \t]*include[ \t]*[<\"](gio/|glib)")

xpcog_gather(_below core codecs uicore)
xpcog_scan(
    "xpcog-core, xpcog-codecs and xpcog-uicore are built on every platform, but GLib includes were found:"
    "${_glib_regex}"
    "Move the GLib-dependent code to platform/src/linux."
    ${_below})

# platform's *headers* only. Its implementations talk to the OS and may include
# whatever the OS needs; what must not happen is any of that reaching the
# application through an interface.
xpcog_gather(_platform_headers platform/include)
xpcog_scan(
    "platform's public headers must not name GLib, but GLib includes were found:"
    "${_glib_regex}"
    "The interface is what makes the application above it replaceable -- keep GLib inside platform/src/linux."
    ${_platform_headers})

# The bridge is compiled on both platforms, like the layers it is a facade
# over. GDBus needs somebody to iterate GLib's main context and GPUI does not,
# so the bridge does it from a timer -- by calling platform::pumpEvents(), not
# by including <glib.h>.
xpcog_gather(_bridge app-gpui)
xpcog_scan(
    "The player's bridge is compiled on both platforms, but GLib includes were found:"
    "${_glib_regex}"
    "Ask platform/ for it, as Player::pump() does."
    ${_bridge})
