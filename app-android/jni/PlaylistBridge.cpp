// The playlist as the Android player draws it: a row's text, its art and its
// marks (playing, queued, stop after, failed), and the edits a row offers.
// Rows are the shown playlist's view rows, the numbering the rest of the
// bridge uses (playRow, rowText).
//
// Main thread only, like the rest of the bridge.

#include "PlaylistBridge.hpp"
#include "BridgeAccess.hpp"
#include "JniSupport.hpp"
#include "Session.hpp"

#include "xpcog/core/library/Library.hpp"
#include "xpcog/core/library/PlaylistView.hpp"

#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace xpcog::android {
namespace {

using Column = PlaylistView::Column;

jobjectArray toArray(JNIEnv* env, const std::vector<std::string>& values) {
    jclass       stringClass = env->FindClass("java/lang/String");
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(values.size()), stringClass, nullptr);
    for (std::size_t i = 0; i < values.size(); ++i) {
        jstring item = toJString(env, values[i]);
        env->SetObjectArrayElement(out, static_cast<jsize>(i), item);
        env->DeleteLocalRef(item);
    }
    env->DeleteLocalRef(stringClass);
    return out;
}

const PlaylistEntry* entryAtRow(int row) {
    app::Session* session = bridgeSession();
    if (session == nullptr || row < 0) {
        return nullptr;
    }
    return session->view().entryAt(static_cast<std::size_t>(row));
}

/// The row's track, or the playing one for row -1.
TrackId trackOf(int row) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return kInvalidTrackId;
    }
    if (row < 0) {
        return session->currentTrack();
    }
    return session->view().trackAt(static_cast<std::size_t>(row));
}

/// Title, artist, album, length text, art hash, current, failed, queue
/// position (-1 when not queued), stop after, length in seconds.
jobjectArray nativeRow(JNIEnv* env, jclass, jint row) {
    app::Session*        session = bridgeSession();
    const PlaylistEntry* entry   = entryAtRow(row);
    if (session == nullptr || entry == nullptr) {
        return toArray(env, {});
    }
    const auto index = static_cast<std::size_t>(row);
    return toArray(env, {
                            session->view().text(index, Column::Title),
                            session->view().text(index, Column::Artist),
                            session->view().text(index, Column::Album),
                            session->view().text(index, Column::Length),
                            entry->artHash,
                            entry->id == session->currentTrack() ? "1" : "0",
                            entry->error ? "1" : "0",
                            std::to_string(entry->queuePosition),
                            entry->stopAfter ? "1" : "0",
                            std::to_string(entry->duration()),
                        });
}

jbyteArray nativeArtwork(JNIEnv* env, jclass, jstring hash) {
    app::Session* session = bridgeSession();
    const std::string key = toUtf8(env, hash);
    if (session == nullptr || key.empty() || session->library() == nullptr) {
        return nullptr;
    }
    const std::vector<std::byte> bytes = session->library()->artwork(key);
    if (bytes.empty()) {
        return nullptr;
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(bytes.size()));
    env->SetByteArrayRegion(out, 0, static_cast<jsize>(bytes.size()),
                            reinterpret_cast<const jbyte*>(bytes.data()));
    return out;
}

void nativeToggleQueued(JNIEnv*, jclass, jint row) {
    app::Session* session = bridgeSession();
    if (const TrackId id = trackOf(row); session != nullptr && id != kInvalidTrackId) {
        session->commands().toggleQueued({id});
    }
}

void nativeToggleStopAfter(JNIEnv*, jclass, jint row) {
    app::Session* session = bridgeSession();
    if (const TrackId id = trackOf(row); session != nullptr && id != kInvalidTrackId) {
        session->commands().toggleStopAfter({id});
        bumpStateRevision();
    }
}

jboolean nativeStopsAfterCurrent(JNIEnv*, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return JNI_FALSE;
    }
    const PlaylistEntry* entry = session->playlists().find(session->currentTrack());
    return entry != nullptr && entry->stopAfter ? JNI_TRUE : JNI_FALSE;
}

void nativeRemove(JNIEnv*, jclass, jint row) {
    app::Session* session = bridgeSession();
    if (const TrackId id = trackOf(row); session != nullptr && row >= 0 && id != kInvalidTrackId) {
        if (id == session->currentTrack()) {
            session->playback().stop();
        }
        session->commands().remove({id});
    }
}

void nativeClear(JNIEnv*, jclass) {
    if (app::Session* session = bridgeSession()) {
        session->playback().stop();
        session->commands().clear();
    }
}

/// The shown rows' lengths together, for the playlist's footer.
jdouble nativeTotalSeconds(JNIEnv*, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return 0.0;
    }
    double total = 0.0;
    for (std::size_t row = 0; row < session->view().rowCount(); ++row) {
        if (const PlaylistEntry* entry = session->view().entryAt(row)) {
            total += std::max(entry->duration(), 0.0);
        }
    }
    return total;
}

jstring nativePlaylistName(JNIEnv* env, jclass) {
    app::Session* session = bridgeSession();
    return toJString(env, session != nullptr
                              ? session->playlistTitle(session->playlists().shownId())
                              : std::string{});
}

/// The playing track's format, as MobileCog's Now Playing shows it:
/// "FLAC · 16-bit/44.1 kHz · 1012 kbps". Depth only where the file has one of
/// its own: lossy and synthesised audio report the decoder's.
jstring nativeNowFormat(JNIEnv* env, jclass, jboolean withBitrate) {
    app::Session* session = bridgeSession();
    const PlaylistEntry* entry =
        session != nullptr ? session->playlists().find(session->currentTrack()) : nullptr;
    if (entry == nullptr) {
        return toJString(env, "");
    }
    const TrackProperties& properties = entry->properties;
    const std::string      encoding{properties.encoding};
    std::vector<std::string> parts;
    if (const std::string codec{properties.codec}; !codec.empty()) {
        parts.push_back(codec);
    }
    std::string quality;
    if (properties.format.bitsPerSample > 0 && encoding != "lossy" && encoding != "synthesized" &&
        !properties.format.isFloat()) {
        quality = std::to_string(properties.format.bitsPerSample) + "-bit";
    }
    if (properties.format.sampleRate > 0) {
        char rate[32];
        std::snprintf(rate, sizeof rate, "%g kHz", std::round(properties.format.sampleRate) / 1000.0);
        quality += (quality.empty() ? "" : "/") + std::string{rate};
    }
    if (!quality.empty()) {
        parts.push_back(quality);
    }
    if (withBitrate == JNI_TRUE && properties.bitrateKbps > 0) {
        parts.push_back(std::to_string(properties.bitrateKbps) + " kbps");
    }
    std::string out;
    for (const std::string& part : parts) {
        out += (out.empty() ? "" : " \xC2\xB7 ") + part;
    }
    return toJString(env, out);
}

/// The playing track's art, by the hash the library keeps it under; empty
/// without any.
jstring nativeNowArtHash(JNIEnv* env, jclass) {
    app::Session* session = bridgeSession();
    const PlaylistEntry* entry =
        session != nullptr ? session->playlists().find(session->currentTrack()) : nullptr;
    return toJString(env, entry != nullptr ? entry->artHash : std::string{});
}

const JNINativeMethod kMethods[] = {
    {"nowArtHash", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeNowArtHash)},
    {"row", "(I)[Ljava/lang/String;", reinterpret_cast<void*>(nativeRow)},
    {"artwork", "(Ljava/lang/String;)[B", reinterpret_cast<void*>(nativeArtwork)},
    {"toggleQueued", "(I)V", reinterpret_cast<void*>(nativeToggleQueued)},
    {"toggleStopAfter", "(I)V", reinterpret_cast<void*>(nativeToggleStopAfter)},
    {"stopsAfterCurrent", "()Z", reinterpret_cast<void*>(nativeStopsAfterCurrent)},
    {"remove", "(I)V", reinterpret_cast<void*>(nativeRemove)},
    {"clear", "()V", reinterpret_cast<void*>(nativeClear)},
    {"totalSeconds", "()D", reinterpret_cast<void*>(nativeTotalSeconds)},
    {"playlistName", "()Ljava/lang/String;", reinterpret_cast<void*>(nativePlaylistName)},
    {"nowFormat", "(Z)Ljava/lang/String;", reinterpret_cast<void*>(nativeNowFormat)},
};

}  // namespace

bool registerPlaylist(JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/engine/NativePlaylist");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, "XPCog", "NativePlaylist is missing");
        return false;
    }
    const bool ok =
        env->RegisterNatives(found, kMethods, sizeof kMethods / sizeof kMethods[0]) == JNI_OK;
    env->DeleteLocalRef(found);
    return ok;
}

}  // namespace xpcog::android
