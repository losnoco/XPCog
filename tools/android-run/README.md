# android-run

Runs an Android executable from the build tree on a device or emulator, as if it
were a host program: same arguments, same output, same exit status.

```sh
tools/android-run/android-run.sh -- build/android-arm64-debug/bin/xpcog-cli codecs
```

It exists for `ctest`. An `android-*` build sets it as `xpcog-tests`'
`CROSSCOMPILING_EMULATOR` (`tests/CMakeLists.txt`) and asks Catch2 to discover
the tests at test time rather than after the build, so
`ctest --preset android-arm64-debug` lists and runs the suite on a phone. A build
needs no device; only the tests do.

| Option | |
|---|---|
| `--strip TOOL` | strip the binary before pushing it; a debug `xpcog-tests` is mostly debug information |
| `--libdir DIR` | push every `*.so` in `DIR` beside it (`libvgmstream.so`) |
| `--data DIR` | push `DIR` into the working directory, for a test that opens files relative to it |

Every directory beside the executable goes too, because the assets CMake copies
there (`soundfonts/`, `equalizer/`) are found relative to the executable, and the
device directory, `/data/local/tmp/xpcog-run/<name>`, keeps that layout.

`adb` is `$ADB`, else `$ANDROID_HOME`'s, else the SDK's default location, else the
one on `PATH`. `ANDROID_SERIAL` picks a device when several are attached.

## Why the push is cached

`ctest` runs each of a thousand test cases as its own invocation. Pushing a
forty-megabyte binary for each would take longer than the tests do, so a stamp
file beside the executable records the build and device the push was for, and
the push only happens again when either changes or the binary is no longer on
the device. A lock serialises it, so `ctest -j` does not push the same file
from several processes at once.

## What it costs

Each test case is one `adb shell` round trip, about 0.17 s over wireless
debugging, against the 16 s the whole suite takes when the binary runs once on
the phone. In parallel that hardly matters: `ctest -j8` ran all 1020 cases on a
phone over wireless debugging in 25 s.
