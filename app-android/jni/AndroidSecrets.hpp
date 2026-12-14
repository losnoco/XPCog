#pragma once

#include <jni.h>

namespace xpcog::android {

/// Makes platform::SecretStore::create() answer with the Keystore-backed store
/// in co.losno.xpcog.storage.Secrets. From JNI_OnLoad, after setJavaVm().
bool installPlatformSecrets(JNIEnv* env);

}  // namespace xpcog::android
