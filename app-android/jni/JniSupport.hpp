#pragma once

// What every bridge that calls into Kotlin from an engine thread needs: an
// environment on threads the JVM did not start, and strings both ways.

#include <jni.h>

#include <string>

namespace xpcog::android {

/// Remembered once, from JNI_OnLoad, before any other call here.
void setJavaVm(JavaVM* vm);

/// The calling thread's environment, attaching it on its first call if the JVM
/// did not start it; it is detached again when the thread exits. Null only if
/// attaching failed.
[[nodiscard]] JNIEnv* currentEnv();

/// UTF-16 from the JVM to UTF-8, properly: GetStringUTFChars gives *modified*
/// UTF-8, which spells a supplementary character as two three-byte halves.
[[nodiscard]] std::string toUtf8(JNIEnv* env, jstring value);

/// The reverse, through String(byte[], "UTF-8"), which replaces what it cannot
/// decode where NewStringUTF would abort the process. A local reference.
[[nodiscard]] jstring toJString(JNIEnv* env, const std::string& value);

/// Clears a pending exception, if any, so the next JNI call is legal. True if
/// there was one: the Kotlin side failed and its answer is not to be used.
bool clearException(JNIEnv* env);

}  // namespace xpcog::android
