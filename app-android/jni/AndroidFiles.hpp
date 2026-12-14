#pragma once

#include <jni.h>

namespace xpcog::android {

/// Installs the file access that reads shared storage through the Storage
/// Access Framework. From JNI_OnLoad, after setJavaVm().
bool installPlatformFiles(JNIEnv* env);

}  // namespace xpcog::android
