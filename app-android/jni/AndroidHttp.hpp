// The platform's HTTP stack as the engine's transport; see AndroidHttp.cpp.

#pragma once

#include <jni.h>

namespace xpcog::android {

/// Binds co.losno.xpcog.net.PlatformHttp and installs the transport over it.
/// Called from JNI_OnLoad, so it is in place before anything makes a request.
/// False when the Kotlin class is missing or does not match.
bool installPlatformHttp(JavaVM* vm, JNIEnv* env);

}  // namespace xpcog::android
