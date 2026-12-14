#include "ArchiveReader.hpp"

#include "common/TextEncoding.hpp"

#include "xpcog/core/FileAccess.hpp"

#include <archive_entry.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

namespace xpcog::codecs {
namespace {

constexpr std::size_t kBlockSize = 64U * 1024U;

[[nodiscard]] ArchivePtr newReader() {
    ArchivePtr handle{archive_read_new(), &archive_read_free};
    if (handle) {
        archive_read_support_filter_all(handle.get());
        archive_read_support_format_all(handle.get());
    }
    return handle;
}

/// The last path component, for the rules that are about a file's own name
/// rather than where it sits.
[[nodiscard]] std::string_view baseName(std::string_view name) {
    const std::size_t slash = name.find_last_of("/\\");
    return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

/// An archive libarchive cannot open by name, read through the file access
/// seam instead. Seekable, because zip and 7z find their directories from the
/// end of the file.
struct SeamArchive {
    ReadableFilePtr        file;
    std::int64_t           position = 0;
    std::int64_t           size     = 0;
    std::vector<std::byte> block    = std::vector<std::byte>(kBlockSize);
};

la_ssize_t seamRead(struct archive* /*handle*/, void* data, const void** buffer) {
    auto*              self = static_cast<SeamArchive*>(data);
    const std::int64_t got  = self->file->readAt(
        self->block.data(), static_cast<std::int64_t>(self->block.size()), self->position);
    if (got < 0) {
        return ARCHIVE_FATAL;
    }
    self->position += got;
    *buffer = self->block.data();
    return static_cast<la_ssize_t>(got);
}

la_int64_t seamSeek(struct archive* /*handle*/, void* data, la_int64_t offset, int whence) {
    auto*        self   = static_cast<SeamArchive*>(data);
    std::int64_t target = offset;
    if (whence == SEEK_CUR) {
        target += self->position;
    } else if (whence == SEEK_END) {
        target += self->size;
    }
    if (target < 0) {
        return ARCHIVE_FATAL;
    }
    self->position = target;
    return target;
}

la_int64_t seamSkip(struct archive* /*handle*/, void* data, la_int64_t request) {
    auto*              self = static_cast<SeamArchive*>(data);
    const std::int64_t skip =
        std::max<std::int64_t>(0, std::min<std::int64_t>(request, self->size - self->position));
    self->position += skip;
    return skip;
}

int seamClose(struct archive* /*handle*/, void* data) {
    delete static_cast<SeamArchive*>(data);
    return ARCHIVE_OK;
}

[[nodiscard]] bool openThroughSeam(struct archive* handle, const std::filesystem::path& path) {
    auto self  = std::make_unique<SeamArchive>();
    self->file = fileAccess()->openRead(path);
    if (!self->file) {
        return false;
    }
    self->size = self->file->size();
    if (self->size < 0) {
        return false;
    }
    archive_read_set_read_callback(handle, &seamRead);
    archive_read_set_seek_callback(handle, &seamSeek);
    archive_read_set_skip_callback(handle, &seamSkip);
    archive_read_set_close_callback(handle, &seamClose);
    // Handed over here: from now on the close callback frees it, whether the
    // open succeeds or not.
    archive_read_set_callback_data(handle, self.release());
    return archive_read_open1(handle) == ARCHIVE_OK;
}

}  // namespace

ArchivePtr openArchiveFile(const std::filesystem::path& path) {
    ArchivePtr handle = newReader();
    if (!handle) {
        return {nullptr, &archive_read_free};
    }

    if (!fileAccess()->opensByPath(path)) {
        if (!openThroughSeam(handle.get(), path)) {
            return {nullptr, &archive_read_free};
        }
        return handle;
    }

#ifdef _WIN32
    const int status =
        archive_read_open_filename_w(handle.get(), path.c_str(), kBlockSize);
#else
    const int status =
        archive_read_open_filename(handle.get(), path.c_str(), kBlockSize);
#endif
    if (status != ARCHIVE_OK) {
        return {nullptr, &archive_read_free};
    }
    return handle;
}

ArchivePtr openArchiveMemory(std::span<const std::byte> bytes) {
    ArchivePtr handle = newReader();
    if (!handle || bytes.empty()) {
        return {nullptr, &archive_read_free};
    }
    if (archive_read_open_memory(handle.get(), bytes.data(), bytes.size()) !=
        ARCHIVE_OK) {
        return {nullptr, &archive_read_free};
    }
    return handle;
}

std::string entryName(struct archive_entry* entry) {
    if (const char* utf8 = archive_entry_pathname_utf8(entry); utf8 != nullptr) {
        return utf8;
    }
    if (const char* raw = archive_entry_pathname(entry); raw != nullptr) {
        return toUtf8(raw);
    }
    return {};
}

std::optional<std::vector<std::byte>> readEntry(struct archive* handle,
                                                std::int64_t    sizeHint) {
    std::vector<std::byte> data;
    if (sizeHint > 0) {
        data.reserve(static_cast<std::size_t>(sizeHint));
    }

    std::byte chunk[kBlockSize];
    for (;;) {
        const la_ssize_t got = archive_read_data(handle, chunk, sizeof(chunk));
        if (got == 0) {
            return data;  // end of the entry
        }
        if (got < 0) {
            return std::nullopt;
        }
        data.insert(data.end(), chunk, chunk + got);
    }
}

bool isArchiveJunk(std::string_view name) {
    if (name.starts_with("__MACOSX/")) {
        return true;
    }
    const std::string_view base = baseName(name);
    // AppleDouble sidecars, which carry the resource fork of the file they are
    // named after and nothing playable.
    return base.starts_with("._") || base == ".DS_Store" || base == "Thumbs.db";
}

}  // namespace xpcog::codecs
