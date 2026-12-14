#pragma once

#include <jni.h>

namespace xpcog::android {

/// Binds co.losno.xpcog.engine.NativePlaylist: the shown playlist's rows and
/// what can be done to them, and what the Now Playing screen shows beyond the
/// engine's state. From JNI_OnLoad.
bool registerPlaylist(JNIEnv* env);

}  // namespace xpcog::android
