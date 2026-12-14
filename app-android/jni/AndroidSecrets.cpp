// The password store on Android: a key in the Android Keystore that never
// leaves it, and the records it encrypts kept in the app's private storage.
//
// platform::SecretStore is what ListenBrainzAccount keeps its token in -- the
// Credential Manager on Windows, libsecret on Linux. Here it is
// co.losno.xpcog.storage.Secrets, in Kotlin, because the Keystore is reached
// through the Java API; this file is the SecretStore that calls it, installed
// through platform's factory hook (SecretStore.hpp) since platform links
// nothing of the app's.

#include "AndroidSecrets.hpp"
#include "JniSupport.hpp"

#include "xpcog/platform/SecretStore.hpp"

#include <android/log.h>

#include <memory>
#include <string>

namespace xpcog::android {
namespace {

constexpr const char* kTag = "XPCog";

jclass    g_class     = nullptr;  // global reference to Secrets
jmethodID g_available = nullptr;
jmethodID g_save      = nullptr;
jmethodID g_load      = nullptr;
jmethodID g_erase     = nullptr;

class KeystoreSecretStore final : public platform::SecretStore {
public:
    bool isAvailable(std::string* why) const override {
        JNIEnv* env = currentEnv();
        const bool ok =
            env != nullptr && env->CallStaticBooleanMethod(g_class, g_available) == JNI_TRUE;
        if (env != nullptr && clearException(env)) {
            return false;
        }
        if (!ok && why != nullptr) {
            *why = "The Android Keystore is not available on this device.";
        }
        return ok;
    }

    bool save(const std::string& service, const std::string& user,
              const std::string& secret) override {
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return false;
        }
        jstring a = toJString(env, service);
        jstring b = toJString(env, user);
        jstring c = toJString(env, secret);
        const bool ok = env->CallStaticBooleanMethod(g_class, g_save, a, b, c) == JNI_TRUE;
        env->DeleteLocalRef(a);
        env->DeleteLocalRef(b);
        env->DeleteLocalRef(c);
        return !clearException(env) && ok;
    }

    bool load(const std::string& service, std::string* user, std::string* secret) const override {
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return false;
        }
        jstring name   = toJString(env, service);
        auto*   record = static_cast<jobjectArray>(env->CallStaticObjectMethod(g_class, g_load, name));
        env->DeleteLocalRef(name);
        if (clearException(env) || record == nullptr) {
            return false;
        }
        auto* first  = static_cast<jstring>(env->GetObjectArrayElement(record, 0));
        auto* second = static_cast<jstring>(env->GetObjectArrayElement(record, 1));
        if (user != nullptr) {
            *user = toUtf8(env, first);
        }
        if (secret != nullptr) {
            *secret = toUtf8(env, second);
        }
        env->DeleteLocalRef(first);
        env->DeleteLocalRef(second);
        env->DeleteLocalRef(record);
        return true;
    }

    bool erase(const std::string& service) override {
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return false;
        }
        jstring    name = toJString(env, service);
        const bool ok   = env->CallStaticBooleanMethod(g_class, g_erase, name) == JNI_TRUE;
        env->DeleteLocalRef(name);
        return !clearException(env) && ok;
    }
};

}  // namespace

bool installPlatformSecrets(JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/storage/Secrets");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "Secrets is missing");
        return false;
    }
    g_available = env->GetStaticMethodID(found, "available", "()Z");
    g_save      = env->GetStaticMethodID(found, "save",
                                         "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z");
    g_load      = env->GetStaticMethodID(found, "load", "(Ljava/lang/String;)[Ljava/lang/String;");
    g_erase     = env->GetStaticMethodID(found, "erase", "(Ljava/lang/String;)Z");
    if (g_available == nullptr || g_save == nullptr || g_load == nullptr || g_erase == nullptr) {
        return false;
    }
    g_class = static_cast<jclass>(env->NewGlobalRef(found));
    env->DeleteLocalRef(found);

    platform::setSecretStoreFactory(
        [] { return std::make_unique<KeystoreSecretStore>(); });
    return true;
}

}  // namespace xpcog::android
