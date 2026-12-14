// Files on Android: shared storage through the Storage Access Framework.
//
// An app from Play may not open /storage by path; it reads what the listener
// granted, folder by folder, through the system's document provider. The engine
// keeps naming those files by path all the same -- a cue sheet, a playlist or a
// .minipsf that names a file beside it joins that name onto a path, and the
// join has to keep working -- so this is the IFileAccess core asks
// (core/include/xpcog/core/FileAccess.hpp), and it turns each path under
// /storage into a document in whichever granted folder holds it. The lookup and
// the provider calls are in Kotlin, co.losno.xpcog.storage.PlatformFiles; what
// crosses back is a file descriptor, read here with pread() like any other.
//
// Everything outside /storage -- the app's own files, the assets copied out of
// the APK -- is the filesystem's, as it is on every other platform.

#include "AndroidFiles.hpp"
#include "JniSupport.hpp"

#include "xpcog/core/FileAccess.hpp"
#include "xpcog/core/FilePath.hpp"

#include <android/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>

namespace xpcog::android {
namespace {

constexpr const char* kTag = "XPCog";

jclass    g_class  = nullptr;  // global reference to PlatformFiles
jmethodID g_open   = nullptr;
jmethodID g_status = nullptr;
jmethodID g_list   = nullptr;

/// Shared storage, which only the provider reaches. /sdcard is the same place
/// by its older name, and a path typed or pasted in that form is answered too.
[[nodiscard]] bool isSharedStorage(const std::filesystem::path& path) {
    const std::string text = pathToUtf8Generic(path);
    return text.starts_with("/storage/") || text.starts_with("/sdcard/") || text == "/sdcard";
}

/// A descriptor the provider opened, read by offset.
class ProviderFile final : public IReadableFile {
public:
    explicit ProviderFile(int fd) : fd_(fd) {}
    ~ProviderFile() override { ::close(fd_); }
    ProviderFile(const ProviderFile&)            = delete;
    ProviderFile& operator=(const ProviderFile&) = delete;

    std::int64_t readAt(void* buffer, std::int64_t bytes, std::int64_t offset) override {
        if (bytes <= 0) {
            return 0;
        }
        for (;;) {
            const ssize_t got = ::pread(fd_, buffer, static_cast<std::size_t>(bytes),
                                        static_cast<off_t>(offset));
            if (got < 0 && errno == EINTR) {
                continue;
            }
            return got < 0 ? -1 : static_cast<std::int64_t>(got);
        }
    }

    std::int64_t size() override {
        struct stat info {};
        return ::fstat(fd_, &info) == 0 ? static_cast<std::int64_t>(info.st_size) : -1;
    }

private:
    int fd_;
};

[[nodiscard]] FileKind kindFrom(jlong value) {
    switch (value) {
        case 0: return FileKind::File;
        case 1: return FileKind::Directory;
        default: return FileKind::Other;
    }
}

class AndroidFileAccess final : public IFileAccess {
public:
    ReadableFilePtr openRead(const std::filesystem::path& path) override {
        if (!isSharedStorage(path)) {
            return filesystem_->openRead(path);
        }
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return nullptr;
        }
        jstring    name = toJString(env, pathToUtf8(path));
        const jint fd   = env->CallStaticIntMethod(g_class, g_open, name);
        env->DeleteLocalRef(name);
        if (clearException(env) || fd < 0) {
            return nullptr;
        }
        return std::make_unique<ProviderFile>(fd);
    }

    std::optional<FileStatus> status(const std::filesystem::path& path) override {
        if (!isSharedStorage(path)) {
            return filesystem_->status(path);
        }
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return std::nullopt;
        }
        jstring name   = toJString(env, pathToUtf8(path));
        auto*   answer = static_cast<jlongArray>(
            env->CallStaticObjectMethod(g_class, g_status, name));
        env->DeleteLocalRef(name);
        if (clearException(env) || answer == nullptr) {
            return std::nullopt;
        }
        jlong values[3] = {};
        env->GetLongArrayRegion(answer, 0, 3, values);
        env->DeleteLocalRef(answer);
        if (clearException(env)) {
            return std::nullopt;
        }
        return FileStatus{kindFrom(values[0]), values[1], values[2]};
    }

    std::optional<std::vector<DirectoryEntry>> list(
        const std::filesystem::path& directory) override {
        if (!isSharedStorage(directory)) {
            return filesystem_->list(directory);
        }
        JNIEnv* env = currentEnv();
        if (env == nullptr) {
            return std::nullopt;
        }
        jstring name   = toJString(env, pathToUtf8(directory));
        auto*   answer = static_cast<jobjectArray>(
            env->CallStaticObjectMethod(g_class, g_list, name));
        env->DeleteLocalRef(name);
        if (clearException(env) || answer == nullptr) {
            return std::nullopt;
        }
        // Each entry is its kind as one letter, then its name: f, d or o.
        std::vector<DirectoryEntry> entries;
        const jsize                 count = env->GetArrayLength(answer);
        entries.reserve(static_cast<std::size_t>(count));
        for (jsize i = 0; i < count; ++i) {
            auto*             item = static_cast<jstring>(env->GetObjectArrayElement(answer, i));
            const std::string text = toUtf8(env, item);
            env->DeleteLocalRef(item);
            if (text.size() < 2) {
                continue;
            }
            DirectoryEntry entry;
            entry.kind = text[0] == 'f'   ? FileKind::File
                         : text[0] == 'd' ? FileKind::Directory
                                          : FileKind::Other;
            entry.name = pathFromUtf8(std::string_view{text}.substr(1));
            entries.push_back(std::move(entry));
        }
        env->DeleteLocalRef(answer);
        return entries;
    }

    bool opensByPath(const std::filesystem::path& path) override {
        return !isSharedStorage(path);
    }

private:
    std::shared_ptr<IFileAccess> filesystem_ = filesystemAccess();
};

}  // namespace

bool installPlatformFiles(JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/storage/PlatformFiles");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "PlatformFiles is missing");
        return false;
    }
    g_open   = env->GetStaticMethodID(found, "open", "(Ljava/lang/String;)I");
    g_status = env->GetStaticMethodID(found, "status", "(Ljava/lang/String;)[J");
    g_list   = env->GetStaticMethodID(found, "list", "(Ljava/lang/String;)[Ljava/lang/String;");
    if (g_open == nullptr || g_status == nullptr || g_list == nullptr) {
        return false;
    }
    // Held for good: a thread the JVM did not start cannot find an app class by
    // name, since FindClass there searches the system loader only.
    g_class = static_cast<jclass>(env->NewGlobalRef(found));
    env->DeleteLocalRef(found);

    installFileAccess(std::make_shared<AndroidFileAccess>());
    return true;
}

}  // namespace xpcog::android
