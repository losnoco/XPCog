#pragma once

#include <jni.h>

namespace xpcog::android {

/// Binds co.losno.xpcog.engine.NativePreferences: settings, the equaliser,
/// the ListenBrainz account and the lyrics view. From JNI_OnLoad.
bool registerPreferences(JNIEnv* env);

}  // namespace xpcog::android
