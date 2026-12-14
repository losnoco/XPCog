#pragma once

// Reading the listener's files through one seam.
//
// Whatever opens a track, lists a folder or looks for a file beside another one
// asks fileAccess(). On Windows and Linux that is the filesystem itself, and
// answers exactly as std::filesystem and stdio did before this existed. On
// Android it is not enough: music lives under /storage, which an app from Play
// may not open by path, only through the Storage Access Framework and only in
// the folders the listener granted. The Android player installs an IFileAccess
// that answers for those paths.
//
// The URLs stay file:// paths throughout. That is the point: a cue sheet, a
// playlist, a .minipsf or a MIDI file that names something beside itself joins
// that name onto a path, and the join is the same on every platform; only the
// opening differs.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace xpcog {

/// A file opened for reading. Used from one thread at a time.
class IReadableFile {
public:
    virtual ~IReadableFile() = default;

    /// Up to `bytes` from `offset` into `buffer`: the count read, 0 at the end
    /// of the file, -1 on an error.
    virtual std::int64_t readAt(void* buffer, std::int64_t bytes, std::int64_t offset) = 0;

    /// The file's length in bytes, or -1 when it cannot be told.
    [[nodiscard]] virtual std::int64_t size() = 0;
};

using ReadableFilePtr = std::unique_ptr<IReadableFile>;

enum class FileKind { File, Directory, Other };

struct FileStatus {
    FileKind     kind = FileKind::Other;
    std::int64_t size = 0;
    /// Seconds on a clock this interface does not name. Only ever compared with
    /// another stamp of the same file, to tell whether it changed.
    std::int64_t modified = 0;
};

struct DirectoryEntry {
    /// The entry's own name, not the path to it.
    std::filesystem::path name;
    /// Directory only for a real directory: a link to one is Other, so a walk
    /// that descends into directories cannot be led round a loop. A link to a
    /// file is File, as it always was.
    FileKind kind = FileKind::Other;
};

class IFileAccess {
public:
    virtual ~IFileAccess() = default;

    /// The file at `path`, or null when it cannot be opened.
    [[nodiscard]] virtual ReadableFilePtr openRead(const std::filesystem::path& path) = 0;

    /// What is at `path`, or nullopt when nothing is or it cannot be reached.
    [[nodiscard]] virtual std::optional<FileStatus> status(
        const std::filesystem::path& path) = 0;

    /// The entries of `directory`, in no particular order, or nullopt when it
    /// cannot be listed.
    [[nodiscard]] virtual std::optional<std::vector<DirectoryEntry>> list(
        const std::filesystem::path& directory) = 0;

    /// Whether a library may be handed `path` to open by name itself. True for
    /// the filesystem. False where only this interface reaches the file, and
    /// then the code that would have passed a library a path reads the bytes
    /// through openRead() and passes those instead -- which is why TagLib,
    /// libarchive and the rest behave exactly as before wherever this is true.
    [[nodiscard]] virtual bool opensByPath(const std::filesystem::path& path) = 0;
};

/// Makes `access` the answer to fileAccess(); null puts the filesystem back.
/// Install before anything opens a file: an open in flight keeps the one it
/// started with.
void installFileAccess(std::shared_ptr<IFileAccess> access);

/// The installed access, or the filesystem when none is installed.
[[nodiscard]] std::shared_ptr<IFileAccess> fileAccess();

/// The filesystem itself, for an installed access to fall back on for paths
/// it does not answer for.
[[nodiscard]] std::shared_ptr<IFileAccess> filesystemAccess();

// --- conveniences over fileAccess() -----------------------------------------

[[nodiscard]] bool isRegularFile(const std::filesystem::path& path);
[[nodiscard]] bool isDirectory(const std::filesystem::path& path);

/// The whole of a file no longer than `maxBytes`, or nullopt when it cannot be
/// read, is longer, or changes length while being read.
[[nodiscard]] std::optional<std::vector<std::byte>> readWholeFile(
    const std::filesystem::path& path, std::int64_t maxBytes);

}  // namespace xpcog
