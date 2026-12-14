# The native half of the Android player: libxpcog.so.
#
# The engine, every codec, the application layer and the JNI bridge in front of
# them, as one shared library the Kotlin half loads with System.loadLibrary.
# Gradle does not build this -- it would mean teaching Gradle about vcpkg and
# the presets -- it packages what the android-* preset built; see
# app-android/README.md.

add_library(xpcog-android SHARED
    jni/AndroidHttp.cpp
    jni/Bridge.cpp)

# The library's file name is what Kotlin loads, so it is fixed here rather than
# following the target's.
set_target_properties(xpcog-android PROPERTIES
    OUTPUT_NAME xpcog
    FOLDER app)

target_link_libraries(xpcog-android PRIVATE
    xpcog-uicore
    xpcog-codecs
    xpcog-platform
    xpcog-core
    android
    log
    XPCog::warnings)

# The bridge exports JNI_OnLoad and nothing else of its own; everything it
# links is reached through it. Hiding the rest keeps the dynamic symbol table to
# what the runtime looks up, and lets the linker drop what nothing calls.
target_link_options(xpcog-android PRIVATE
    "-Wl,--exclude-libs,ALL"
    "-Wl,--gc-sections")

# Not yet handled: the assets the engine finds beside its executable on other
# platforms -- the SoundFont bank, the equaliser presets. Inside an APK there
# is no such directory (the executable is the runtime's), so MIDI without a
# configured bank and the bundled presets are missing on Android for now; see
# app-android/README.md.
