#include "JniSupport.hpp"

#include <cstdint>

namespace xpcog::android {
namespace {

JavaVM* g_vm = nullptr;

/// Detaches the thread from the JVM when it exits, if this attached it.
struct Attachment {
    bool attached = false;
    ~Attachment() {
        if (attached && g_vm != nullptr) {
            g_vm->DetachCurrentThread();
        }
    }
};

}  // namespace

void setJavaVm(JavaVM* vm) {
    g_vm = vm;
}

JNIEnv* currentEnv() {
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    thread_local Attachment attachment;
    JavaVMAttachArgs        args{JNI_VERSION_1_6, "XPCog engine", nullptr};
    if (g_vm->AttachCurrentThread(&env, &args) != JNI_OK) {
        return nullptr;
    }
    attachment.attached = true;
    return env;
}

/// UTF-16 from the JVM to UTF-8, properly: GetStringUTFChars gives *modified*
/// UTF-8, which spells a supplementary character as two three-byte halves.
std::string toUtf8(JNIEnv* env, jstring value) {
    std::string out;
    if (value == nullptr) {
        return out;
    }
    const jsize   length = env->GetStringLength(value);
    const jchar*  chars  = env->GetStringChars(value, nullptr);
    if (chars == nullptr) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(length));
    for (jsize i = 0; i < length; ++i) {
        std::uint32_t c = chars[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < length && chars[i + 1] >= 0xDC00 &&
            chars[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (chars[i + 1] - 0xDC00);
            ++i;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    env->ReleaseStringChars(value, chars);
    return out;
}

/// The reverse, through String(byte[], "UTF-8"), which replaces what it cannot
/// decode where NewStringUTF would abort the process.
jstring toJString(JNIEnv* env, const std::string& value) {
    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(value.size()));
    env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(value.size()),
                            reinterpret_cast<const jbyte*>(value.data()));
    jclass    stringClass = env->FindClass("java/lang/String");
    jmethodID init        = env->GetMethodID(stringClass, "<init>", "([BLjava/lang/String;)V");
    jstring   charset     = env->NewStringUTF("UTF-8");
    auto*     out = static_cast<jstring>(env->NewObject(stringClass, init, bytes, charset));
    env->DeleteLocalRef(charset);
    env->DeleteLocalRef(bytes);
    env->DeleteLocalRef(stringClass);
    return out;
}

bool clearException(JNIEnv* env) {
    if (env->ExceptionCheck() == JNI_FALSE) {
        return false;
    }
    env->ExceptionClear();
    return true;
}

}  // namespace xpcog::android
