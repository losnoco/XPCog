// The spectrum and the oscilloscope over Now Playing's art: one frame of
// either, read from the playback tap when Compose draws one.
#pragma once

#include <jni.h>

namespace xpcog::android {

bool registerVisualizer(JNIEnv* env);

}  // namespace xpcog::android
