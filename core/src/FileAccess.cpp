#include "xpcog/core/FileAccess.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace xpcog {
namespace {

#ifdef _WIN32
/// stdio, because _wfopen is how this tree opens a UTF-16 path everywhere
/// else. Seek-then-read is enough: a file is used from one thread at a time.
class StdioFile final : public IReadableFile {
public:
    explicit StdioFile(std::FILE* file) : file_(file) {}
    ~StdioFile() override { std::fclose(file_); }
    StdioFile(const StdioFile&)            = delete;
    StdioFile& operator=(const StdioFile&) = delete;

    std::int64_t readAt(void* buffer, std::int64_t bytes, std::int64_t offset) override {
        if (bytes <= 0) {
            return 0;
        }
        if (_fseeki64(file_, offset, SEEK_SET) != 0) {
            return -1;
        }
        const std::size_t got =
            std::fread(buffer, 1, static_cast<std::size_t>(bytes), file_);
        if (got == 0 && std::ferror(file_) != 0) {
            return -1;
        }
        return static_cast<std::int64_t>(got);
    }

    std::int64_t size() override {
        const std::int64_t at = _ftelli64(file_);
        if (_fseeki64(file_, 0, SEEK_END) != 0) {
            return -1;
        }
        const std::int64_t end = _ftelli64(file_);
        _fseeki64(file_, at, SEEK_SET);
        return end;
    }

private:
    std::FILE* file_;
};
#else
/// A descriptor read with pread(), so there is no position to keep in step.
/// Buffering is the caller's business -- FileSource keeps its own -- which
/// leaves this the same over a file opened here and over one Android hands
/// across from its storage provider.
class DescriptorFile final : public IReadableFile {
public:
    explicit DescriptorFile(int fd) : fd_(fd) {}
    ~DescriptorFile() override { ::close(fd_); }
    DescriptorFile(const DescriptorFile&)            = delete;
    DescriptorFile& operator=(const DescriptorFile&) = delete;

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
        if (::fstat(fd_, &info) != 0) {
            return -1;
        }
        return static_cast<std::int64_t>(info.st_size);
    }

private:
    int fd_;
};
#endif

class FilesystemAccess final : public IFileAccess {
public:
    ReadableFilePtr openRead(const std::filesystem::path& path) override {
#ifdef _WIN32
        std::FILE* file = _wfopen(path.c_str(), L"rb");
        if (file == nullptr) {
            return nullptr;
        }
        return std::make_unique<StdioFile>(file);
#else
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return nullptr;
        }
        return std::make_unique<DescriptorFile>(fd);
#endif
    }

    std::optional<FileStatus> status(const std::filesystem::path& path) override {
        std::error_code error;
        const auto      what = std::filesystem::status(path, error);
        if (error) {
            return std::nullopt;
        }
        FileStatus result;
        if (std::filesystem::is_regular_file(what)) {
            result.kind = FileKind::File;
            result.size = static_cast<std::int64_t>(std::filesystem::file_size(path, error));
            if (error) {
                return std::nullopt;
            }
        } else if (std::filesystem::is_directory(what)) {
            result.kind = FileKind::Directory;
        } else if (!std::filesystem::exists(what)) {
            return std::nullopt;
        }
        // file_time_type's epoch is unspecified, and only a difference is ever
        // wanted, so the raw tick count stands in for a wall clock. This is the
        // number PluginCache has always stored, so moving its lookup here leaves
        // every cached row valid.
        const auto written = std::filesystem::last_write_time(path, error);
        if (!error) {
            result.modified = std::chrono::duration_cast<std::chrono::seconds>(
                                  written.time_since_epoch())
                                  .count();
        }
        return result;
    }

    std::optional<std::vector<DirectoryEntry>> list(
        const std::filesystem::path& directory) override {
        std::error_code error;
        auto            it = std::filesystem::directory_iterator{
            directory, std::filesystem::directory_options::skip_permission_denied, error};
        if (error) {
            return std::nullopt;
        }
        std::vector<DirectoryEntry> entries;
        for (const auto end = std::filesystem::directory_iterator{}; it != end;
             it.increment(error)) {
            if (error) {
                break;
            }
            DirectoryEntry entry;
            entry.name = it->path().filename();
            std::error_code kindError;
            if (it->is_regular_file(kindError)) {
                entry.kind = FileKind::File;
            } else if (!it->is_symlink(kindError) && it->is_directory(kindError)) {
                entry.kind = FileKind::Directory;
            }
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    bool opensByPath(const std::filesystem::path& /*path*/) override { return true; }
};

std::mutex& installedMutex() {
    static std::mutex mutex;
    return mutex;
}

std::shared_ptr<IFileAccess>& installed() {
    static std::shared_ptr<IFileAccess> access;
    return access;
}

}  // namespace

std::shared_ptr<IFileAccess> filesystemAccess() {
    static const std::shared_ptr<IFileAccess> access = std::make_shared<FilesystemAccess>();
    return access;
}

void installFileAccess(std::shared_ptr<IFileAccess> access) {
    const std::lock_guard lock(installedMutex());
    installed() = std::move(access);
}

std::shared_ptr<IFileAccess> fileAccess() {
    {
        const std::lock_guard lock(installedMutex());
        if (installed()) {
            return installed();
        }
    }
    return filesystemAccess();
}

bool isRegularFile(const std::filesystem::path& path) {
    const auto what = fileAccess()->status(path);
    return what && what->kind == FileKind::File;
}

bool isDirectory(const std::filesystem::path& path) {
    const auto what = fileAccess()->status(path);
    return what && what->kind == FileKind::Directory;
}

std::optional<std::vector<std::byte>> readWholeFile(const std::filesystem::path& path,
                                                    std::int64_t maxBytes) {
    const ReadableFilePtr file = fileAccess()->openRead(path);
    if (!file) {
        return std::nullopt;
    }
    const std::int64_t size = file->size();
    if (size < 0 || size > maxBytes) {
        return std::nullopt;
    }
    std::vector<std::byte> data(static_cast<std::size_t>(size));
    std::int64_t           done = 0;
    while (done < size) {
        const std::int64_t got = file->readAt(data.data() + done, size - done, done);
        if (got <= 0) {
            return std::nullopt;  // shorter than it said, or unreadable
        }
        done += got;
    }
    return data;
}

}  // namespace xpcog
