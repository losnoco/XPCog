#!/usr/bin/env bash
#
# Run an Android executable from the build tree on a device or emulator, as if
# it were a host program: same arguments, same stdout and stderr, same exit
# status. That is the contract CMake's CROSSCOMPILING_EMULATOR expects, and it
# is what lets plain `ctest` drive xpcog-tests on a phone -- Catch2 discovers
# the tests through this (DISCOVERY_MODE PRE_TEST) and then runs each one
# through it.
#
#   android-run.sh [--strip TOOL] [--libdir DIR]... [--data DIR]... -- EXE [ARGS...]
#
#   --strip TOOL   strip EXE with TOOL before pushing (the NDK's llvm-strip). A
#                  debug xpcog-tests is several hundred megabytes, nearly all
#                  of it debug information a device run never reads.
#   --libdir DIR   push every *.so in DIR beside EXE. libvgmstream is shared
#                  even under a static triplet (ports/vgmstream says why).
#   --data DIR     push DIR into the device directory under its own name, so a
#                  test that opens "golden/x" relative to its working directory
#                  finds it there.
#
# Every directory beside EXE goes too: the assets CMake copies next to the
# binaries (soundfonts/, equalizer/) are found relative to the executable, and
# the device directory reproduces that layout.
#
# The device is adb's choice: ANDROID_SERIAL selects one when several are
# attached. adb itself is $ADB, else $ANDROID_HOME's, else the SDK's default
# location, else the one on PATH.
#
# Pushing is done once per build of EXE and device, not once per test: ctest
# runs a thousand test cases, each a separate invocation of this script, and a
# stamp file beside EXE records what the device already has. A lock serialises
# the push so `ctest -j` does not race itself.

set -uo pipefail

die() { echo "android-run: $*" >&2; exit 2; }

strip_tool=""
libdirs=()
datadirs=()
while [ $# -gt 0 ]; do
    case "$1" in
        --strip)  strip_tool="${2:-}"; shift 2 ;;
        --libdir) libdirs+=("${2:-}"); shift 2 ;;
        --data)   datadirs+=("${2:-}"); shift 2 ;;
        --)       shift; break ;;
        -*)       die "unknown option '$1'" ;;
        *)        break ;;
    esac
done
[ $# -ge 1 ] || die "usage: android-run.sh [options] -- EXE [ARGS...]"

exe="$1"; shift
[ -f "$exe" ] || die "no such executable: $exe"

if [ -n "${ADB:-}" ]; then
    adb="$ADB"
elif [ -n "${ANDROID_HOME:-}" ] && [ -x "$ANDROID_HOME/platform-tools/adb" ]; then
    adb="$ANDROID_HOME/platform-tools/adb"
elif [ -x "$HOME/Android/Sdk/platform-tools/adb" ]; then
    adb="$HOME/Android/Sdk/platform-tools/adb"
else
    adb="$(command -v adb)" || die "adb not found; set ADB or ANDROID_HOME"
fi

serial="$("$adb" get-serialno 2>/dev/null)"
[ -n "$serial" ] && [ "$serial" != "unknown" ] ||
    die "no device: connect one (or start an emulator) and check 'adb devices'"

name="$(basename "$exe")"
exe_dir="$(cd "$(dirname "$exe")" && pwd)"
remote="/data/local/tmp/xpcog-run/$name"

# --- push, once per build and device -------------------------------------

stamp="$exe_dir/.$name.android-run.$(printf '%s' "$serial" | tr -c 'A-Za-z0-9._-' '_')"
want="$(stat -c '%Y %s' "$exe") ${libdirs[*]-} ${datadirs[*]-}"

push() {
    local upload="$exe"
    if [ -n "$strip_tool" ]; then
        upload="$exe_dir/.$name.android-run.stripped"
        if [ ! -f "$upload" ] || [ "$exe" -nt "$upload" ]; then
            "$strip_tool" -o "$upload" "$exe" || die "strip failed"
        fi
    fi

    "$adb" shell "rm -rf '$remote' && mkdir -p '$remote/tmp' '$remote/home'" ||
        die "cannot create $remote on the device"
    "$adb" push "$upload" "$remote/$name" >/dev/null || die "push of $name failed"
    "$adb" shell "chmod 755 '$remote/$name'" || die "chmod failed"

    local dir lib
    for dir in "$exe_dir"/*/; do
        [ -d "$dir" ] || continue
        "$adb" push "${dir%/}" "$remote/" >/dev/null || die "push of $dir failed"
    done
    for dir in ${libdirs[@]+"${libdirs[@]}"}; do
        for lib in "$dir"/*.so; do
            [ -f "$lib" ] || continue
            "$adb" push "$lib" "$remote/" >/dev/null || die "push of $lib failed"
        done
    done
    for dir in ${datadirs[@]+"${datadirs[@]}"}; do
        [ -d "$dir" ] || die "no such data directory: $dir"
        "$adb" push "$dir" "$remote/" >/dev/null || die "push of $dir failed"
    done
    printf '%s\n' "$want" > "$stamp"
}

(
    flock 9
    # The stamp alone would trust a device whose /data/local/tmp was cleared
    # since -- a reboot of an emulator, or someone tidying up -- so the binary
    # being there is checked too. One round trip; the push it saves is the slow
    # part.
    if [ ! -f "$stamp" ] || [ "$(cat "$stamp")" != "$want" ] ||
       ! "$adb" shell "test -x '$remote/$name'"; then
        push
    fi
) 9>"$exe_dir/.$name.android-run.lock" || exit $?

# --- run -----------------------------------------------------------------

# An output file named on the command line (`--out FILE`, `-o FILE`) is a host
# path, which the device cannot open: Catch2's own test discovery passes one.
# The binary writes to a file on the device instead, and it is pulled back to
# the path asked for once the run is over.
host_out=""
device_out=""
args=()
while [ $# -gt 0 ]; do
    case "$1" in
        --out|-o)
            host_out="${2:-}"
            device_out="$remote/tmp/out.$$"
            args+=("$1" "$device_out")
            shift 2 ;;
        *)
            args+=("$1"); shift ;;
    esac
done

# Each argument single-quoted for the device's shell, with any ' inside it
# closed, escaped and reopened. Catch2 test names carry spaces, brackets and
# commas, and none of them may be interpreted on the far side.
quoted=""
for arg in ${args[@]+"${args[@]}"}; do
    quoted+=" '${arg//\'/\'\\\'\'}'"
done

command="cd '$remote' && LD_LIBRARY_PATH='$remote' TMPDIR='$remote/tmp' HOME='$remote/home' ./'$name'$quoted"
if [ -z "$host_out" ]; then
    exec "$adb" shell "$command"
fi

"$adb" shell "$command"
status=$?
"$adb" pull "$device_out" "$host_out" >/dev/null || die "could not pull $device_out"
"$adb" shell "rm -f '$device_out'" >/dev/null
exit "$status"
