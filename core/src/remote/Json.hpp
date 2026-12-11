// The player's structs as JSON, and JSON back into the few things a request
// carries.
//
// Here rather than beside the structs because nlohmann is linked PRIVATE to
// xpcog-core: PlayerControl.hpp names std:: types precisely so the parser stays
// out of core's public surface, and this is the file that is allowed to know
// about both.
//
// Serialisation happens on the HTTP thread, not under the gate. The gate returns
// plain structs and this turns them into bytes afterwards, which is the
// difference between holding the interface thread for a hop and holding it for a
// hop plus however long it takes to format ten thousand playlist rows.

#pragma once

#include "xpcog/core/remote/PlayerControl.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace xpcog::remote {

/// "playing", "paused" or "stopped".
[[nodiscard]] const char* stateName(const Status& status);

/// Cog's NowPlaying: when stopped, `status` and nothing else.
[[nodiscard]] nlohmann::json nowPlayingJson(const Status& status,
                                            const std::optional<TrackDetail>& track);
/// Cog's Status, and three fields of this player's own.
[[nodiscard]] nlohmann::json statusJson(const Status& status,
                                        const std::optional<TrackDetail>& track);
/// Cog's Entry, and the id.
[[nodiscard]] nlohmann::json entryJson(const TrackSummary& track);
/// Cog's TrackInfo. A field the track does not have is left out.
[[nodiscard]] nlohmann::json trackInfoJson(const TrackDetail& track, bool rawTags);
[[nodiscard]] nlohmann::json toJson(const PlaylistInfo& playlist);
[[nodiscard]] nlohmann::json toJson(const SignalPath& path);
[[nodiscard]] nlohmann::json toJson(const SettingInfo& setting);
[[nodiscard]] nlohmann::json toJson(const EqualizerState& equalizer);
[[nodiscard]] nlohmann::json toJson(const JobStatus& job);

/// Reads a list of track ids out of `field`.
///
/// nullopt when the field is missing or is not an array of numbers, which the
/// caller turns into a 400 naming the field -- an id list that silently became
/// empty would be a delete that quietly did nothing.
[[nodiscard]] std::optional<std::vector<TrackId>> readIds(const nlohmann::json& body,
                                                          std::string_view field);

/// Reads a number, refusing a bool -- JSON says `true` is not 1, and a client
/// that sent one has a bug worth reporting rather than rounding off.
[[nodiscard]] std::optional<double> readNumber(const nlohmann::json& body,
                                               std::string_view field);

[[nodiscard]] std::optional<bool> readBool(const nlohmann::json& body,
                                           std::string_view field);

[[nodiscard]] std::optional<std::string> readString(const nlohmann::json& body,
                                                    std::string_view field);

}  // namespace xpcog::remote
