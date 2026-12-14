// HTTP on Android: the engine's requests made by the platform's own stack.
//
// A request has to honour what the system and the user set -- the Wi-Fi proxy,
// certificates the user installed, the app's network security config -- and
// only java.net.HttpURLConnection knows those; libcurl knows none of them. So
// this is the IHttpTransport core installs in place of curl's
// (core/include/xpcog/core/net/HttpTransport.hpp), and the request itself is
// made in Kotlin, by co.losno.xpcog.net.PlatformHttp, which calls back here
// with the status, the header lines and the body as they arrive.
//
// perform() runs on whichever thread asked -- the HTTP source's worker, the
// scrobbler's, the lyrics lookup's -- none of which the JVM knows. Each is
// attached on its first request and detached when it exits.

#include "AndroidHttp.hpp"
#include "JniSupport.hpp"

#include "xpcog/core/Version.hpp"
#include "xpcog/core/net/HttpTransport.hpp"

#include <android/log.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace xpcog::android {
namespace {

constexpr const char* kTag = "XPCog";

jclass    g_class   = nullptr;  // global reference to PlatformHttp
jmethodID g_perform = nullptr;

/// One request's state, reached from the callbacks through the handle Kotlin
/// passes back. Lives on perform()'s stack: PlatformHttp makes no call with the
/// handle once perform has returned.
struct Transfer {
    IHttpResponseSink*     sink   = nullptr;
    long                   status = 0;
    std::vector<jbyte>     buffer;
};

Transfer* transferFrom(jlong handle) {
    return reinterpret_cast<Transfer*>(static_cast<std::intptr_t>(handle));
}

// --- the callbacks PlatformHttp makes --------------------------------------

void nativeStatus(JNIEnv*, jclass, jlong handle, jint status) {
    transferFrom(handle)->status = status;
}

jboolean nativeHeader(JNIEnv* env, jclass, jlong handle, jstring line) {
    return transferFrom(handle)->sink->header(toUtf8(env, line)) ? JNI_TRUE : JNI_FALSE;
}

jboolean nativeBody(JNIEnv* env, jclass, jlong handle, jbyteArray data, jint length) {
    Transfer* transfer = transferFrom(handle);
    // Copied out rather than pinned: the sink may block -- the HTTP source's
    // ring applies back-pressure -- and a pinned array must not be held across
    // a wait.
    transfer->buffer.resize(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(data, 0, length, transfer->buffer.data());
    const auto* bytes = reinterpret_cast<const std::byte*>(transfer->buffer.data());
    return transfer->sink->body({bytes, static_cast<std::size_t>(length)}) ? JNI_TRUE
                                                                           : JNI_FALSE;
}

jboolean nativeCancelled(JNIEnv*, jclass, jlong handle) {
    return transferFrom(handle)->sink->cancelled() ? JNI_TRUE : JNI_FALSE;
}

const JNINativeMethod kCallbacks[] = {
    {"onStatus", "(JI)V", reinterpret_cast<void*>(&nativeStatus)},
    {"onHeader", "(JLjava/lang/String;)Z", reinterpret_cast<void*>(&nativeHeader)},
    {"onBody", "(J[BI)Z", reinterpret_cast<void*>(&nativeBody)},
    {"isCancelled", "(J)Z", reinterpret_cast<void*>(&nativeCancelled)},
};

// --- the transport ----------------------------------------------------------

class AndroidHttpTransport final : public IHttpTransport {
public:
    HttpResult perform(const HttpRequest& request, IHttpResponseSink& sink) override {
        HttpResult result;
        JNIEnv*    env = currentEnv();
        if (env == nullptr) {
            result.error = "could not attach to the Java VM";
            return result;
        }

        // Local references made on a native thread are never freed by a return
        // to Java; a frame frees them all at the end.
        if (env->PushLocalFrame(32) != JNI_OK) {
            result.error = "out of memory";
            return result;
        }

        jclass       stringClass = env->FindClass("java/lang/String");
        const auto   count       = static_cast<jsize>(request.headers.size() * 2 + 2);
        jobjectArray headers     = env->NewObjectArray(count, stringClass, nullptr);
        jsize        index       = 0;
        const auto   put = [&](const std::string& text) {
            jstring value = toJString(env, text);
            env->SetObjectArrayElement(headers, index++, value);
            env->DeleteLocalRef(value);
        };
        // The transport's one addition, as the contract says.
        put("User-Agent");
        put(std::string{userAgent()});
        for (const auto& [name, value] : request.headers) {
            put(name);
            put(value);
        }

        jbyteArray body = nullptr;
        if (!request.body.empty()) {
            body = env->NewByteArray(static_cast<jsize>(request.body.size()));
            env->SetByteArrayRegion(body, 0, static_cast<jsize>(request.body.size()),
                                    reinterpret_cast<const jbyte*>(request.body.data()));
        }

        Transfer transfer;
        transfer.sink = &sink;
        auto*    outcome = static_cast<jstring>(env->CallStaticObjectMethod(
            g_class, g_perform, toJString(env, request.method), toJString(env, request.url),
            headers, body, static_cast<jint>(request.connectTimeoutSeconds * 1000),
            static_cast<jint>(request.timeoutSeconds * 1000),
            static_cast<jint>(request.maxRedirects),
            request.httpsRedirectsOnly ? JNI_TRUE : JNI_FALSE,
            static_cast<jlong>(reinterpret_cast<std::intptr_t>(&transfer))));

        if (env->ExceptionCheck()) {
            // PlatformHttp catches what the network throws; anything that gets
            // here is a bug on that side, and must not unwind into the engine.
            env->ExceptionDescribe();
            env->ExceptionClear();
            result.error = "the platform HTTP request failed unexpectedly";
        } else if (outcome == nullptr) {
            result.completed = true;
        } else {
            // Empty when the sink stopped it, which is not an error to report.
            result.error = toUtf8(env, outcome);
        }
        result.status = transfer.status;

        env->PopLocalFrame(nullptr);
        return result;
    }
};

}  // namespace

bool installPlatformHttp(JavaVM* vm, JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/net/PlatformHttp");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "PlatformHttp is missing");
        return false;
    }
    if (env->RegisterNatives(found, kCallbacks, sizeof kCallbacks / sizeof kCallbacks[0]) !=
        JNI_OK) {
        return false;
    }
    g_perform = env->GetStaticMethodID(
        found, "perform",
        "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BIIIZJ)Ljava/lang/String;");
    if (g_perform == nullptr) {
        return false;
    }
    // Held for good: a thread the JVM did not start cannot find an app class by
    // name, since FindClass there searches the system loader only.
    g_class = static_cast<jclass>(env->NewGlobalRef(found));
    env->DeleteLocalRef(found);

    installHttpTransport(std::make_shared<AndroidHttpTransport>());
    return true;
}

}  // namespace xpcog::android
