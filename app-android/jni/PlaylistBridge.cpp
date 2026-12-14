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
#include "TrackText.hpp"
#include "Translations.hpp"

#include "xpcog/core/library/Library.hpp"
#include "xpcog/core/library/PlaylistView.hpp"

#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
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
                            entry->track > 0 ? std::to_string(entry->track) : std::string{},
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

/// The rows, in every playlist, that play the file at `path` -- the file
/// itself or a track of it ("album.flac#3").
std::vector<std::pair<PlaylistSet::Id, TrackId>> rowsOf(app::Session& session, const std::string& path) {
    std::vector<std::pair<PlaylistSet::Id, TrackId>> rows;
    const std::filesystem::path wanted{path};
    PlaylistSet& set = session.playlists();
    for (std::size_t i = 0; i < set.size(); ++i) {
        const PlaylistSet::Item& item = set.at(i);
        for (const PlaylistEntry& entry : item.playlist->entries()) {
            if (const auto local = entry.url.withoutFragment().localPath(); local && *local == wanted) {
                rows.emplace_back(item.id, entry.id);
            }
        }
    }
    return rows;
}

/// How many rows, in every playlist, play each of `paths`.
jintArray nativeRowsHolding(JNIEnv* env, jclass, jobjectArray paths) {
    const jsize count = paths == nullptr ? 0 : env->GetArrayLength(paths);
    std::vector<jint> out(static_cast<std::size_t>(count), 0);
    if (app::Session* session = bridgeSession()) {
        for (jsize i = 0; i < count; ++i) {
            auto* path = static_cast<jstring>(env->GetObjectArrayElement(paths, i));
            out[static_cast<std::size_t>(i)] = static_cast<jint>(rowsOf(*session, toUtf8(env, path)).size());
            env->DeleteLocalRef(path);
        }
    }
    jintArray array = env->NewIntArray(count);
    env->SetIntArrayRegion(array, 0, count, out.data());
    return array;
}

/// Takes the rows that play `path` out of every playlist, before the file
/// itself is deleted: the one on screen through the commands, so it can be
/// undone like any removal, the others directly.
void nativeForgetFile(JNIEnv* env, jclass, jstring path) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return;
    }
    const auto rows = rowsOf(*session, toUtf8(env, path));
    std::vector<TrackId> shown;
    for (const auto& [playlist, id] : rows) {
        if (id == session->currentTrack()) {
            session->playback().stop();
        }
        if (playlist == session->playlists().shownId()) {
            shown.push_back(id);
        } else if (Playlist* other = session->playlists().playlist(playlist)) {
            other->remove({id});
        }
    }
    if (!shown.empty()) {
        session->commands().remove(std::move(shown));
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

// --- the playlists --------------------------------------------------------

/// Each playlist as four strings: id, title, "1" when it plays and "1" when
/// it is shown, then its track count; five per playlist, in order.
jobjectArray nativePlaylists(JNIEnv* env, jclass) {
    std::vector<std::string> out;
    if (app::Session* session = bridgeSession()) {
        const PlaylistSet& set = session->playlists();
        for (std::size_t i = 0; i < set.size(); ++i) {
            const PlaylistSet::Item& item = set.at(i);
            out.push_back(std::to_string(item.id));
            out.push_back(session->playlistTitle(item.id));
            out.push_back(item.id == set.playingId() ? "1" : "0");
            out.push_back(item.id == set.shownId() ? "1" : "0");
            out.push_back(std::to_string(item.playlist->size()));
        }
    }
    return toArray(env, out);
}

void nativeShowPlaylist(JNIEnv*, jclass, jlong id) {
    if (app::Session* session = bridgeSession(); session != nullptr && session->playlists().playlist(id) != nullptr) {
        session->playlists().show(id);
    }
}

/// A new, empty playlist, shown; named `name`, or "Playlist N" when blank.
/// With `row` at 0 or more, it starts with a copy of that row's track.
void nativeNewPlaylist(JNIEnv* env, jclass, jstring name, jint row) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return;
    }
    std::vector<TrackId> tracks;
    if (const TrackId id = row >= 0 ? trackOf(row) : kInvalidTrackId; id != kInvalidTrackId) {
        tracks.push_back(id);
    }
    const PlaylistSet::Id made = session->newPlaylist(tracks);
    if (std::string text = toUtf8(env, name); !text.empty()) {
        session->playlists().rename(made, std::move(text));
    }
}

void nativeRenamePlaylist(JNIEnv* env, jclass, jlong id, jstring name) {
    if (app::Session* session = bridgeSession()) {
        session->playlists().rename(id, toUtf8(env, name));
    }
}

/// Stops playback first when it is the one playing; never the last one.
void nativeDeletePlaylist(JNIEnv*, jclass, jlong id) {
    if (app::Session* session = bridgeSession()) {
        session->deletePlaylist(id);
    }
}

void nativeMovePlaylist(JNIEnv*, jclass, jlong id, jint position) {
    if (app::Session* session = bridgeSession(); session != nullptr && position >= 0) {
        session->playlists().move(id, static_cast<std::size_t>(position));
    }
}

/// A copy of the row's track at the end of playlist `target`.
void nativeCopyToPlaylist(JNIEnv*, jclass, jint row, jlong target) {
    app::Session* session = bridgeSession();
    if (const TrackId id = trackOf(row); session != nullptr && row >= 0 && id != kInvalidTrackId) {
        session->addToPlaylist({id}, target);
    }
}

// --- search, order, moving -------------------------------------------------

void nativeSetFilter(JNIEnv* env, jclass, jstring text) {
    if (app::Session* session = bridgeSession()) {
        session->view().setFilter(toUtf8(env, text));
    }
}

/// Columns as PlaylistView numbers them; -1 for playlist order.
void nativeSetSort(JNIEnv*, jclass, jint column, jboolean ascending) {
    if (app::Session* session = bridgeSession()) {
        const Column chosen = column < 0 || column >= static_cast<jint>(Column::Count)
                                  ? PlaylistView::kNoSort
                                  : static_cast<Column>(column);
        session->view().setSort(chosen, ascending == JNI_TRUE);
    }
}

jint nativeSortColumn(JNIEnv*, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr || session->view().sortColumn() == PlaylistView::kNoSort) {
        return -1;
    }
    return static_cast<jint>(session->view().sortColumn());
}

/// Moves row `from` to sit where row `to` is now; only in playlist order,
/// where rows are the playlist's own.
void nativeMoveRow(JNIEnv*, jclass, jint from, jint to) {
    app::Session* session = bridgeSession();
    if (session == nullptr || from == to || from < 0 || to < 0) {
        return;
    }
    const PlaylistView& view = session->view();
    if (view.sortColumn() != PlaylistView::kNoSort || !view.filter().empty()) {
        return;
    }
    const TrackId moving = view.trackAt(static_cast<std::size_t>(from));
    // Moving down lands after the row at `to`: before the one after it.
    const std::size_t anchorRow = static_cast<std::size_t>(to > from ? to + 1 : to);
    const TrackId     anchor    = anchorRow < view.rowCount() ? view.trackAt(anchorRow) : kInvalidTrackId;
    if (moving != kInvalidTrackId) {
        session->commands().move({moving}, anchor);
    }
}

/// Reads the tags of every track in the shown playlist again.
void nativeReloadTags(JNIEnv*, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return;
    }
    std::vector<TrackId> ids;
    for (const PlaylistEntry& entry : session->playlists().shown().entries()) {
        ids.push_back(entry.id);
    }
    if (!ids.empty()) {
        session->reloadTracks(ids);
    }
}

// --- one track's details ----------------------------------------------------

/// The Info sheet's rows for a row (-1, what plays) as label and value pairs,
/// fields without a value left out; the desktop panel's fields and wording.
jobjectArray nativeInfo(JNIEnv* env, jclass, jint row) {
    app::Session* session = bridgeSession();
    const TrackId id      = trackOf(row);
    const PlaylistEntry* entry =
        session != nullptr && id != kInvalidTrackId ? session->playlists().find(id) : nullptr;
    std::vector<std::string> out;
    if (entry != nullptr) {
        const auto  values = app::info::describe(*entry, session->library());
        const auto& labels = app::info::fieldLabels();
        for (std::size_t field = 0; field < values.size(); ++field) {
            if (!values[field].empty()) {
                out.push_back(app::tr(labels[field]));
                out.push_back(values[field]);
            }
        }
    }
    return toArray(env, out);
}

const JNINativeMethod kMethods[] = {
    {"playlists", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativePlaylists)},
    {"showPlaylist", "(J)V", reinterpret_cast<void*>(nativeShowPlaylist)},
    {"newPlaylist", "(Ljava/lang/String;I)V", reinterpret_cast<void*>(nativeNewPlaylist)},
    {"renamePlaylist", "(JLjava/lang/String;)V", reinterpret_cast<void*>(nativeRenamePlaylist)},
    {"deletePlaylist", "(J)V", reinterpret_cast<void*>(nativeDeletePlaylist)},
    {"movePlaylist", "(JI)V", reinterpret_cast<void*>(nativeMovePlaylist)},
    {"copyToPlaylist", "(IJ)V", reinterpret_cast<void*>(nativeCopyToPlaylist)},
    {"setFilter", "(Ljava/lang/String;)V", reinterpret_cast<void*>(nativeSetFilter)},
    {"setSort", "(IZ)V", reinterpret_cast<void*>(nativeSetSort)},
    {"sortColumn", "()I", reinterpret_cast<void*>(nativeSortColumn)},
    {"moveRow", "(II)V", reinterpret_cast<void*>(nativeMoveRow)},
    {"reloadTags", "()V", reinterpret_cast<void*>(nativeReloadTags)},
    {"info", "(I)[Ljava/lang/String;", reinterpret_cast<void*>(nativeInfo)},
    {"nowArtHash", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeNowArtHash)},
    {"row", "(I)[Ljava/lang/String;", reinterpret_cast<void*>(nativeRow)},
    {"artwork", "(Ljava/lang/String;)[B", reinterpret_cast<void*>(nativeArtwork)},
    {"toggleQueued", "(I)V", reinterpret_cast<void*>(nativeToggleQueued)},
    {"toggleStopAfter", "(I)V", reinterpret_cast<void*>(nativeToggleStopAfter)},
    {"stopsAfterCurrent", "()Z", reinterpret_cast<void*>(nativeStopsAfterCurrent)},
    {"remove", "(I)V", reinterpret_cast<void*>(nativeRemove)},
    {"clear", "()V", reinterpret_cast<void*>(nativeClear)},
    {"rowsHolding", "([Ljava/lang/String;)[I", reinterpret_cast<void*>(nativeRowsHolding)},
    {"forgetFile", "(Ljava/lang/String;)V", reinterpret_cast<void*>(nativeForgetFile)},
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
