// Port of Cog Plugins/FileSource/FileSource.m.
//
// Two things from the original are deliberately absent:
//   * SandboxBroker begin/endFolderAccess -- macOS App Sandbox only. What
//     stands in that place now is core's IFileAccess (FileAccess.hpp), which
//     is how the Android player reads through the Storage Access Framework;
//     nothing is needed here beyond asking it.
//   * File_Extractor (fex) archive handling -- that becomes ArchiveSource in M6,
//     rather than being folded into the plain-file reader as Cog does.
//
// Also fixes a latent bug in the original: -tell and -read dereference the FILE*
// without checking it, so calling them on a failed open crashes rather than
// erroring.

#include "xpcog/core/FileAccess.hpp"
#include "xpcog/core/Plugin.hpp"
#include "xpcog/core/PluginRegistry.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

namespace xpcog {
namespace {

/// Decoders read in every size from four bytes up. The file underneath is read
/// by offset with no buffering of its own, so this is what keeps a parser
/// walking a header a field at a time from making a system call per field --
/// the job stdio's buffer did when this read through a FILE*.
constexpr std::int64_t kBufferBytes = 64 * 1024;

class FileSource final : public ISource {
public:
    ~FileSource() override { FileSource::close(); }

    bool open(const Url& url) override {
        close();

        const auto path = url.localPath();
        if (!path) {
            return false;
        }
        file_ = fileAccess()->openRead(*path);
        if (!file_) {
            return false;
        }

        url_ = url;
        return true;
    }

    [[nodiscard]] bool seekable() const override { return file_ != nullptr; }

    bool seek(std::int64_t offset, int whence) override {
        if (!file_) {
            return false;
        }
        std::int64_t target = offset;
        if (whence == SEEK_CUR) {
            target += position_;
        } else if (whence == SEEK_END) {
            const std::int64_t size = file_->size();
            if (size < 0) {
                return false;
            }
            target += size;
        } else if (whence != SEEK_SET) {
            return false;
        }
        if (target < 0) {
            return false;
        }
        // Past the end is allowed, as fseek allows it; the next read returns 0.
        position_ = target;
        return true;
    }

    [[nodiscard]] std::int64_t tell() const override { return file_ ? position_ : -1; }

    std::int64_t read(void* buffer, std::int64_t bytes) override {
        if (!file_ || bytes <= 0) {
            return 0;
        }
        auto*        out  = static_cast<std::byte*>(buffer);
        std::int64_t done = 0;
        while (done < bytes) {
            // What the buffer already holds at the current position.
            if (position_ >= bufferStart_ && position_ < bufferStart_ + bufferLength_) {
                const std::int64_t offset = position_ - bufferStart_;
                const std::int64_t take = std::min(bytes - done, bufferLength_ - offset);
                std::memcpy(out + done, buffer_.data() + offset,
                            static_cast<std::size_t>(take));
                done += take;
                position_ += take;
                continue;
            }
            // A request at least as large as the buffer goes straight through:
            // copying it via the buffer would only add a pass over the bytes.
            if (bytes - done >= kBufferBytes) {
                const std::int64_t got = file_->readAt(out + done, bytes - done, position_);
                if (got < 0) {
                    return done > 0 ? done : -1;
                }
                done += got;
                position_ += got;
                break;
            }
            if (buffer_.empty()) {
                buffer_.resize(static_cast<std::size_t>(kBufferBytes));
            }
            const std::int64_t got = file_->readAt(buffer_.data(), kBufferBytes, position_);
            if (got <= 0) {
                bufferLength_ = 0;
                if (got < 0 && done == 0) {
                    return -1;
                }
                break;  // the end of the file
            }
            bufferStart_  = position_;
            bufferLength_ = got;
        }
        return done;
    }

    void close() override {
        file_.reset();
        position_     = 0;
        bufferStart_  = 0;
        bufferLength_ = 0;
    }

    [[nodiscard]] const Url& url() const override { return url_; }

private:
    ReadableFilePtr        file_;
    std::int64_t           position_     = 0;
    std::vector<std::byte> buffer_;
    std::int64_t           bufferStart_  = 0;
    std::int64_t           bufferLength_ = 0;
    Url                    url_;
};

constexpr std::string_view kSchemes[] = {"file"};

}  // namespace
}  // namespace xpcog

void xpcog_register_filesource(xpcog::PluginRegistry& r) {
    r.addSource({
        .name     = "FileSource",
        .priority = xpcog::kDefaultPriority,
        .schemes  = xpcog::kSchemes,
        .create   = []() -> xpcog::SourcePtr {
            return std::make_unique<xpcog::FileSource>();
        },
        .available = nullptr,
    });
}
