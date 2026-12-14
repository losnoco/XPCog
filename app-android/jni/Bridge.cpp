// The engine behind a JNI bridge: what the Kotlin player calls into.
//
// The Android player is two halves. This file is the native one -- the same
// Session the GTK and WinUI players drive, with a dispatcher and a handful of
// calls in front of it -- and app-android/app/ is the Kotlin one. Everything
// below runs on the main thread: every native method is called from it, and
// the dispatcher hands work from the engine's own threads back to it.
//
// The interface polls rather than being called back. Each tick it asks
// stateRevision() and playlistRevision(), and only when one has moved does it
// read what changed; the playlist's rows it reads lazily, as the list scrolls
// them into view. That keeps every crossing in one direction -- Kotlin calls
// C++ -- so there is no JNIEnv to cache on a thread that did not attach, no
// global reference to a Kotlin object for C++ to keep alive, and no question
// of which side owns the other.
//
// Methods are bound with RegisterNatives in JNI_OnLoad rather than found by
// their mangled names, so the Kotlin class can move without a rename here going
// unnoticed until a call fails at run time: a missing method fails the load.

#include "AndroidFiles.hpp"
#include "AndroidHttp.hpp"
#include "AndroidSecrets.hpp"
#include "BridgeAccess.hpp"
#include "JniSupport.hpp"
#include "PlaylistBridge.hpp"
#include "VisualizerBridge.hpp"
#include "Preferences.hpp"
#include "PlaybackController.hpp"
#include "Session.hpp"
#include "Translations.hpp"

#include "xpcog/core/AssetPath.hpp"
#include "xpcog/core/PluginRegistry.hpp"
#include "xpcog/core/Settings.hpp"
#include "xpcog/core/Url.hpp"
#include "xpcog/core/audio/Waveform.hpp"
#include "xpcog/core/library/Library.hpp"
#include "xpcog/core/library/PlaylistView.hpp"
#include "xpcog/platform/SettingsStore.hpp"

#include <android/log.h>
#include <android/looper.h>
#include <fcntl.h>
#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace xpcog;

constexpr const char* kTag = "XPCog";

// --- the dispatcher ------------------------------------------------------
//
// Session's contract is "run this on the interface's thread, from any thread".
// On Android that thread is the one whose ALooper the activity runs on. A pipe
// registered with that looper wakes it, and the callback drains a queue under a
// lock. The write end is non-blocking: a full pipe already has a wake pending,
// and the queue holds the work, so a dropped byte loses nothing.

class MainThreadQueue {
public:
    bool attach() {
        looper_ = ALooper_forThread();
        if (looper_ == nullptr || ::pipe2(fds_, O_CLOEXEC | O_NONBLOCK) != 0) {
            return false;
        }
        ALooper_acquire(looper_);
        return ALooper_addFd(looper_, fds_[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT,
                             &MainThreadQueue::onReadable, this) == 1;
    }

    void post(std::function<void()> work) {
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(work));
        }
        const char byte = 1;
        [[maybe_unused]] const ssize_t written = ::write(fds_[1], &byte, 1);
    }

private:
    static int onReadable(int fd, int /*events*/, void* data) {
        char sink[64];
        while (::read(fd, sink, sizeof sink) > 0) {
        }
        static_cast<MainThreadQueue*>(data)->drain();
        return 1;  // keep the callback registered
    }

    void drain() {
        std::deque<std::function<void()>> batch;
        {
            std::lock_guard lock(mutex_);
            batch.swap(queue_);
        }
        for (auto& work : batch) {
            work();
        }
    }

    ALooper*                          looper_ = nullptr;
    int                               fds_[2] = {-1, -1};
    std::mutex                        mutex_;
    std::deque<std::function<void()>> queue_;
};

// --- the engine ----------------------------------------------------------

struct NowPlaying {
    std::string title;
    std::string artist;
    std::string album;
    std::string artHash;
    double      duration = 0.0;
};

class Engine {
public:
    bool start(const std::string& filesDir, const std::string& cacheDir,
               const std::string& assetDir, const std::string& systemLanguages) {
        // CommonSettings finds the settings file, the library and the cache by
        // the XDG variables -- which is what they are for -- so the app's own
        // directories go there before anything reads them. See
        // platform/CMakeLists.txt.
        ::setenv("HOME", filesDir.c_str(), 1);
        ::setenv("XDG_CONFIG_HOME", (filesDir + "/config").c_str(), 1);
        ::setenv("XDG_DATA_HOME", (filesDir + "/data").c_str(), 1);
        ::setenv("XDG_CACHE_HOME", cacheDir.c_str(), 1);

        // The SoundFont bank and the equaliser presets, copied out of the APK
        // by the Kotlin side; there is no directory beside our executable for
        // AssetPath to find them in. Empty when the copy failed, which leaves
        // MIDI without a bank and the presets empty rather than stopping.
        if (!assetDir.empty()) {
            setAssetDirectory(std::filesystem::path{assetDir});
        }

        if (!queue_.attach()) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "no looper on the calling thread");
            return false;
        }

        store_    = platform::makeNativeSettingsStore();
        settings_ = std::make_unique<Settings>(*store_);
        settings_->applyMigrations();
        app::installNeutralTranslations(languageFor(settings_->Language(), systemLanguages));

        registry_ = std::make_unique<PluginRegistry>();
        registry_->setSettings(settings_.get());
        registerAllCodecs(*registry_);

        session_ = std::make_unique<app::Session>(
            *registry_, *settings_, [this](std::function<void()> work) { queue_.post(std::move(work)); });

        subscriptions_.push_back(session_->playbackStateChanged.connect([this](bool playing, bool paused) {
            playing_ = playing;
            paused_  = paused;
            ++stateRevision_;
        }));
        subscriptions_.push_back(session_->positionChanged.connect([this](double position, double duration) {
            position_ = position;
            if (duration > 0.0) {
                now_.duration = duration;
            }
        }));
        subscriptions_.push_back(session_->trackChanged.connect(
            [this](TrackId, const PlaylistEntry* entry, bool) {
                now_ = {};
                if (entry != nullptr) {
                    now_.title    = entry->title();
                    now_.artist   = std::string(entry->artist);
                    now_.album    = std::string(entry->album);
                    now_.artHash  = entry->artHash;
                    now_.duration = entry->duration();
                }
                ++stateRevision_;
            }));
        subscriptions_.push_back(session_->view().rebuilt.connect([this] { ++playlistRevision_; }));
        // A playlist added, renamed, moved or shown, which the title and its
        // menu say.
        subscriptions_.push_back(session_->playlistsChanged.connect([this] { ++playlistRevision_; }));
        subscriptions_.push_back(session_->view().rowChanged.connect([this](std::size_t) { ++playlistRevision_; }));
        subscriptions_.push_back(session_->scanStarted.connect([this] {
            scanning_  = true;
            scanDone_  = 0;
            scanTotal_ = 0;
            ++stateRevision_;
        }));
        subscriptions_.push_back(session_->scanProgress.connect([this](int done, int total) {
            scanDone_  = done;
            scanTotal_ = total;
            ++stateRevision_;
        }));
        subscriptions_.push_back(session_->scanFinished.connect([this] {
            scanning_ = false;
            ++playlistRevision_;
            ++stateRevision_;
        }));
        subscriptions_.push_back(session_->status.connect([this](const std::string&) { ++stateRevision_; }));
        // The seek bar's shape: null when off, stopped or unreadable, partial
        // while the analysis runs.
        subscriptions_.push_back(session_->waveformUpdated.connect(
            [this](const std::shared_ptr<const WaveformSummary>& summary) {
                waveform_ = summary;
                ++waveformRevision_;
            }));

        session_->attachDesktop(nullptr);
        session_->start();
        return true;
    }

    app::Session& session() { return *session_; }
    [[nodiscard]] const PluginRegistry& registry() const { return *registry_; }
    Settings&     settings() { return *settings_; }
    void          post(std::function<void()> work) { queue_.post(std::move(work)); }

    [[nodiscard]] bool started() const { return session_ != nullptr; }

    bool        playing_ = false;
    bool        paused_  = false;
    double      position_ = 0.0;
    NowPlaying  now_;
    /// What is being added: done of total, a total of 0 while the folders
    /// are still being counted.
    bool         scanning_  = false;
    int          scanDone_  = 0;
    int          scanTotal_ = 0;
    std::int64_t stateRevision_    = 0;
    std::int64_t playlistRevision_ = 0;
    std::shared_ptr<const WaveformSummary> waveform_;
    std::int64_t                           waveformRevision_ = 0;

private:
    /// The catalogue to load. The setting when it names one; when it is empty,
    /// which is "follow the system", the first of the system's languages that
    /// has a catalogue -- the list Android's own locale settings give, most
    /// preferred first, as BCP 47 tags separated by commas. English otherwise,
    /// which is the msgids as written. The GTK player does the same with
    /// GLib's list (app-gtk/src/Localization.cpp).
    static std::string languageFor(const std::string& setting, const std::string& system) {
        const auto options = app::availableLanguages();
        const auto known   = [&](std::string_view code) {
            for (const app::LanguageOption& option : options) {
                if (!option.code.empty() && option.code == code) {
                    return true;
                }
            }
            return false;
        };
        if (!setting.empty()) {
            return known(setting) ? setting : std::string{};
        }
        std::string_view rest = system;
        while (!rest.empty()) {
            const std::size_t comma = rest.find(',');
            std::string_view  tag   = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            const std::string_view language = tag.substr(0, tag.find('-'));
            if (known(language)) {
                return std::string{language};
            }
        }
        return {};
    }

    MainThreadQueue                  queue_;
    std::unique_ptr<ISettingsStore>  store_;
    std::unique_ptr<Settings>        settings_;
    std::unique_ptr<PluginRegistry>  registry_;
    std::unique_ptr<app::Session>    session_;
    std::vector<Subscription>        subscriptions_;
};

// One per process, made on the first start() and never destroyed: the process
// is the player's lifetime on Android, and the OS reclaims it whole.
Engine* g_engine = nullptr;

std::string toString(JNIEnv* env, jstring value) {
    if (value == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    std::string out   = chars != nullptr ? chars : "";
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

// NewStringUTF wants *modified* UTF-8 and aborts the process on bytes it does
// not accept -- a tag in some other encoding, a four-byte emoji. Going through
// a byte array and String(bytes, UTF_8) decodes leniently instead.
jstring toJString(JNIEnv* env, const std::string& value) {
    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(value.size()));
    env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(value.size()),
                            reinterpret_cast<const jbyte*>(value.data()));
    jclass    stringClass = env->FindClass("java/lang/String");
    jmethodID init        = env->GetMethodID(stringClass, "<init>", "([BLjava/lang/String;)V");
    jstring   charset     = env->NewStringUTF("UTF-8");
    auto*     out         = static_cast<jstring>(env->NewObject(stringClass, init, bytes, charset));
    env->DeleteLocalRef(charset);
    env->DeleteLocalRef(bytes);
    env->DeleteLocalRef(stringClass);
    return out;
}

bool ready() { return g_engine != nullptr && g_engine->started(); }

// --- the methods ---------------------------------------------------------

jboolean nativeStart(JNIEnv* env, jobject, jstring filesDir, jstring cacheDir,
                     jstring assetDir, jstring systemLanguages) {
    if (ready()) {
        return JNI_TRUE;
    }
    g_engine = new Engine;
    return g_engine->start(toString(env, filesDir), toString(env, cacheDir),
                           toString(env, assetDir), toString(env, systemLanguages))
               ? JNI_TRUE
               : JNI_FALSE;
}

void nativeTick(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().tick();
    }
}

void nativeSave(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().save();
    }
}

void nativePlayPause(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().playback().playPause();
    }
}

void nativeStop(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().playback().stop();
    }
}

void nativeNext(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().playback().next();
    }
}

void nativePrevious(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().playback().previous();
    }
}

void nativeSeek(JNIEnv*, jobject, jdouble seconds) {
    if (ready()) {
        g_engine->session().playback().seek(seconds);
    }
}

void nativePlayRow(JNIEnv*, jobject, jint row) {
    if (!ready() || row < 0) {
        return;
    }
    const TrackId id = g_engine->session().view().trackAt(static_cast<std::size_t>(row));
    if (id != kInvalidTrackId) {
        g_engine->session().playback().playTrack(id);
    }
}

void nativeAddPaths(JNIEnv* env, jobject, jobjectArray paths) {
    if (!ready() || paths == nullptr) {
        return;
    }
    std::vector<Url> urls;
    const jsize      count = env->GetArrayLength(paths);
    urls.reserve(static_cast<std::size_t>(count));
    for (jsize i = 0; i < count; ++i) {
        auto* path = static_cast<jstring>(env->GetObjectArrayElement(paths, i));
        urls.push_back(Url::fromLocalPath(std::filesystem::path{toString(env, path)}));
        env->DeleteLocalRef(path);
    }
    g_engine->session().addUrls(urls);
}

/// Files another app handed the player: added unless the playlist has them,
/// and the first played (Session::openUrls).
void nativeOpenPaths(JNIEnv* env, jobject, jobjectArray paths) {
    if (!ready() || paths == nullptr) {
        return;
    }
    std::vector<Url> urls;
    const jsize      count = env->GetArrayLength(paths);
    for (jsize i = 0; i < count; ++i) {
        auto* path = static_cast<jstring>(env->GetObjectArrayElement(paths, i));
        urls.push_back(Url::fromLocalPath(std::filesystem::path{toString(env, path)}));
        env->DeleteLocalRef(path);
    }
    g_engine->session().openUrls(urls);
}

/// A stream another app handed the player, opened the same way.
jboolean nativeOpenUrl(JNIEnv* env, jobject, jstring text) {
    if (!ready()) {
        return JNI_FALSE;
    }
    const auto url = Url::parse(toString(env, text));
    if (!url) {
        return JNI_FALSE;
    }
    g_engine->session().openUrls({*url});
    return JNI_TRUE;
}

/// Whether a file by this name is one the player can open: a decoder's
/// extension, or a container's (a playlist, a cue sheet, an archive).
jboolean nativeCanOpen(JNIEnv* env, jobject, jstring name) {
    if (!ready()) {
        return JNI_FALSE;
    }
    std::string extension = std::filesystem::path{toString(env, name)}.extension().string();
    if (extension.size() < 2) {
        return JNI_FALSE;
    }
    extension.erase(0, 1);
    std::ranges::transform(extension, extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const PluginRegistry& registry = g_engine->registry();
    if (registry.isPlayableExtension(extension)) {
        return JNI_TRUE;
    }
    for (const ContainerDescriptor& container : registry.containers()) {
        if (std::ranges::find(container.extensions, extension) != container.extensions.end()) {
            return JNI_TRUE;
        }
    }
    return JNI_FALSE;
}

/// A stream or a remote file, by URL. False when the text is not one.
jboolean nativeAddUrl(JNIEnv* env, jobject, jstring text) {
    if (!ready()) {
        return JNI_FALSE;
    }
    const auto url = Url::parse(toString(env, text));
    if (!url) {
        return JNI_FALSE;
    }
    g_engine->session().addUrls({*url});
    return JNI_TRUE;
}

jint nativeRowCount(JNIEnv*, jobject) {
    return ready() ? static_cast<jint>(g_engine->session().view().rowCount()) : 0;
}

/// Column numbers are PlaylistView::Column's; the Kotlin side names them.
jstring nativeRowText(JNIEnv* env, jobject, jint row, jint column) {
    if (!ready() || row < 0 || column < 0 ||
        column >= static_cast<jint>(PlaylistView::Column::Count)) {
        return toJString(env, {});
    }
    return toJString(env, g_engine->session().view().text(static_cast<std::size_t>(row),
                                                           static_cast<PlaylistView::Column>(column)));
}

jint nativeCurrentRow(JNIEnv*, jobject) {
    if (!ready()) {
        return -1;
    }
    auto& session = g_engine->session();
    const std::optional<std::size_t> row = session.view().rowForTrack(session.currentTrack());
    return row ? static_cast<jint>(*row) : -1;
}

jlong nativeStateRevision(JNIEnv*, jobject) { return ready() ? g_engine->stateRevision_ : 0; }
jlong nativePlaylistRevision(JNIEnv*, jobject) { return ready() ? g_engine->playlistRevision_ : 0; }

jlong nativeWaveformRevision(JNIEnv*, jobject) { return ready() ? g_engine->waveformRevision_ : 0; }

/// The playing track's waveform as bytes: bucket count and buckets analysed,
/// each four bytes little-endian, then the peaks, then the RMS levels; empty
/// without one.
jbyteArray nativeWaveform(JNIEnv* env, jobject) {
    const std::shared_ptr<const WaveformSummary> shape = ready() ? g_engine->waveform_ : nullptr;
    if (!shape || shape->bucketCount == 0 || shape->peak.size() < shape->bucketCount ||
        shape->rms.size() < shape->bucketCount) {
        return env->NewByteArray(0);
    }
    const std::uint32_t count = shape->bucketCount;
    std::vector<std::uint8_t> bytes(8 + 2 * static_cast<std::size_t>(count));
    for (int i = 0; i < 4; ++i) {
        bytes[i]     = static_cast<std::uint8_t>(count >> (8 * i));
        bytes[4 + i] = static_cast<std::uint8_t>(shape->analysed >> (8 * i));
    }
    std::copy_n(shape->peak.begin(), count, bytes.begin() + 8);
    std::copy_n(shape->rms.begin(), count, bytes.begin() + 8 + count);
    jbyteArray out = env->NewByteArray(static_cast<jsize>(bytes.size()));
    env->SetByteArrayRegion(out, 0, static_cast<jsize>(bytes.size()), reinterpret_cast<const jbyte*>(bytes.data()));
    return out;
}
jboolean nativeIsPlaying(JNIEnv*, jobject) { return ready() && g_engine->playing_ ? JNI_TRUE : JNI_FALSE; }
jboolean nativeIsPaused(JNIEnv*, jobject) { return ready() && g_engine->paused_ ? JNI_TRUE : JNI_FALSE; }
jdouble nativePosition(JNIEnv*, jobject) { return ready() ? g_engine->position_ : 0.0; }
jdouble nativeDuration(JNIEnv*, jobject) { return ready() ? g_engine->now_.duration : 0.0; }

jstring nativeNowTitle(JNIEnv* env, jobject) { return toJString(env, ready() ? g_engine->now_.title : ""); }
jstring nativeNowArtist(JNIEnv* env, jobject) { return toJString(env, ready() ? g_engine->now_.artist : ""); }
jstring nativeNowAlbum(JNIEnv* env, jobject) { return toJString(env, ready() ? g_engine->now_.album : ""); }

/// Scanning (0 or 1), done, total.
jintArray nativeScan(JNIEnv* env, jobject) {
    const jint values[3] = {ready() && g_engine->scanning_ ? 1 : 0, ready() ? g_engine->scanDone_ : 0,
                            ready() ? g_engine->scanTotal_ : 0};
    jintArray out = env->NewIntArray(3);
    env->SetIntArrayRegion(out, 0, 3, values);
    return out;
}

void nativeCancelScans(JNIEnv*, jobject) {
    if (ready()) {
        g_engine->session().cancelScans();
    }
}

jstring nativeStatus(JNIEnv* env, jobject) {
    return toJString(env, ready() ? g_engine->session().lastStatus() : "");
}

/// The playing track's cover, as the file's own bytes (JPEG or PNG), or null.
jbyteArray nativeNowArtwork(JNIEnv* env, jobject) {
    if (!ready() || g_engine->now_.artHash.empty() || g_engine->session().library() == nullptr) {
        return nullptr;
    }
    const std::vector<std::byte> bytes = g_engine->session().library()->artwork(g_engine->now_.artHash);
    if (bytes.empty()) {
        return nullptr;
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(bytes.size()));
    env->SetByteArrayRegion(out, 0, static_cast<jsize>(bytes.size()),
                            reinterpret_cast<const jbyte*>(bytes.data()));
    return out;
}

const JNINativeMethod kMethods[] = {
    {"start", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z",
     reinterpret_cast<void*>(nativeStart)},
    {"tick", "()V", reinterpret_cast<void*>(nativeTick)},
    {"save", "()V", reinterpret_cast<void*>(nativeSave)},
    {"playPause", "()V", reinterpret_cast<void*>(nativePlayPause)},
    {"stop", "()V", reinterpret_cast<void*>(nativeStop)},
    {"next", "()V", reinterpret_cast<void*>(nativeNext)},
    {"previous", "()V", reinterpret_cast<void*>(nativePrevious)},
    {"seek", "(D)V", reinterpret_cast<void*>(nativeSeek)},
    {"playRow", "(I)V", reinterpret_cast<void*>(nativePlayRow)},
    {"addPaths", "([Ljava/lang/String;)V", reinterpret_cast<void*>(nativeAddPaths)},
    {"addUrl", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(nativeAddUrl)},
    {"openPaths", "([Ljava/lang/String;)V", reinterpret_cast<void*>(nativeOpenPaths)},
    {"openUrl", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(nativeOpenUrl)},
    {"canOpen", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(nativeCanOpen)},
    {"rowCount", "()I", reinterpret_cast<void*>(nativeRowCount)},
    {"rowText", "(II)Ljava/lang/String;", reinterpret_cast<void*>(nativeRowText)},
    {"currentRow", "()I", reinterpret_cast<void*>(nativeCurrentRow)},
    {"stateRevision", "()J", reinterpret_cast<void*>(nativeStateRevision)},
    {"playlistRevision", "()J", reinterpret_cast<void*>(nativePlaylistRevision)},
    {"waveformRevision", "()J", reinterpret_cast<void*>(nativeWaveformRevision)},
    {"waveform", "()[B", reinterpret_cast<void*>(nativeWaveform)},
    {"isPlaying", "()Z", reinterpret_cast<void*>(nativeIsPlaying)},
    {"isPaused", "()Z", reinterpret_cast<void*>(nativeIsPaused)},
    {"position", "()D", reinterpret_cast<void*>(nativePosition)},
    {"duration", "()D", reinterpret_cast<void*>(nativeDuration)},
    {"nowTitle", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeNowTitle)},
    {"nowArtist", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeNowArtist)},
    {"nowAlbum", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeNowAlbum)},
    {"status", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeStatus)},
    {"scan", "()[I", reinterpret_cast<void*>(nativeScan)},
    {"cancelScans", "()V", reinterpret_cast<void*>(nativeCancelScans)},
    {"nowArtwork", "()[B", reinterpret_cast<void*>(nativeNowArtwork)},
};

}  // namespace

namespace xpcog::android {

app::Session* bridgeSession() { return ready() ? &g_engine->session() : nullptr; }
Settings*     bridgeSettings() { return ready() ? &g_engine->settings() : nullptr; }

void postToMain(std::function<void()> work) {
    if (g_engine != nullptr) {
        g_engine->post(std::move(work));
    }
}

void bumpStateRevision() {
    if (g_engine != nullptr) {
        ++g_engine->stateRevision_;
    }
}

}  // namespace xpcog::android

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }
    jclass engine = env->FindClass("co/losno/xpcog/engine/NativeEngine");
    if (engine == nullptr ||
        env->RegisterNatives(engine, kMethods, sizeof kMethods / sizeof kMethods[0]) != JNI_OK) {
        return JNI_ERR;
    }
    env->DeleteLocalRef(engine);
    // Before the engine exists, so its first request already goes through the
    // platform's stack.
    xpcog::android::setJavaVm(vm);
    if (!xpcog::android::installPlatformHttp(vm, env)) {
        return JNI_ERR;
    }
    if (!xpcog::android::installPlatformFiles(env)) {
        return JNI_ERR;
    }
    if (!xpcog::android::installPlatformSecrets(env)) {
        return JNI_ERR;
    }
    if (!xpcog::android::registerPreferences(env)) {
        return JNI_ERR;
    }
    if (!xpcog::android::registerPlaylist(env)) {
        return JNI_ERR;
    }
    if (!xpcog::android::registerVisualizer(env)) {
        return JNI_ERR;
    }
    return JNI_VERSION_1_6;
}
