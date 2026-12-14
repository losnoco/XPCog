// Static tag reading via TagLib. Replaces the family of Cog metadata readers
// (Plugins/VorbisMetadataReader, ID3, APEv2, ...) with one format-agnostic
// reader, which is what TagLib's PropertyMap interface exists to provide.
//
// Cog reaches for a per-format reader plugin and stops at the first that claims
// the extension. TagLib covers every format in M1's scope and most of M6's, so a
// single reader at default priority is the base layer; a format-specific reader
// registered above it supplements rather than replaces, because the registry
// merges in priority order.

#include "TagLibChapters.hpp"

#include "xpcog/core/FileAccess.hpp"
#include "xpcog/core/FilePath.hpp"
#include "xpcog/core/PluginRegistry.hpp"

#include <fileref.h>
#include <tdebuglistener.h>
#include <tfile.h>
#include <tiostream.h>
#include <tpropertymap.h>
#include <tvariant.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace xpcog {
namespace {

[[nodiscard]] std::string toUtf8(const TagLib::String& text) {
    return text.to8Bit(/*unicode=*/true);
}

/// Cog stores tag names lowercased (PlaylistEntry.m:608) and MetadataMap
/// normalises the same way; TagLib hands back uppercase. Converting here keeps
/// the tag names a user sees identical to Cog's.
[[nodiscard]] std::string lowercased(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    return text;
}

/// TagLib writes parse complaints straight to stderr by default. Scanning a
/// music folder legitimately hands it JPEGs, text files and half-copied
/// downloads, so the default turns a normal scan into a wall of noise the user
/// can do nothing about. Failures are reported through the return value.
class SilentDebugListener : public TagLib::DebugListener {
public:
    void printMessage(const TagLib::String&) override {}
};

void silenceTagLibOnce() {
    static SilentDebugListener listener;
    static const bool          installed = [] {
        TagLib::setDebugListener(&listener);
        return true;
    }();
    static_cast<void>(installed);
}

/// A read-only TagLib stream over a file opened through the file access seam,
/// for a path TagLib may not open by name itself -- a folder granted through
/// Android's storage framework. Only reading is ever asked of it: the writer
/// opens files by name and so declines these, which leaves tag editing where
/// the platform allows it.
class SeamStream final : public TagLib::IOStream {
public:
    SeamStream(std::string name, ReadableFilePtr file)
        : name_(std::move(name)), file_(std::move(file)), size_(file_->size()) {}

    TagLib::FileName name() const override { return name_.c_str(); }

    TagLib::ByteVector readBlock(size_t length) override {
        TagLib::ByteVector block(static_cast<unsigned int>(length), 0);
        const std::int64_t got =
            length == 0 ? 0
                        : file_->readAt(block.data(), static_cast<std::int64_t>(length), position_);
        block.resize(static_cast<unsigned int>(got > 0 ? got : 0));
        position_ += block.size();
        return block;
    }

    void writeBlock(const TagLib::ByteVector& /*data*/) override {}
    void insert(const TagLib::ByteVector& /*data*/, TagLib::offset_t /*start*/,
                size_t /*replace*/) override {}
    void removeBlock(TagLib::offset_t /*start*/, size_t /*length*/) override {}
    bool readOnly() const override { return true; }
    bool isOpen() const override { return true; }

    void seek(TagLib::offset_t offset, Position p) override {
        TagLib::offset_t target = offset;
        if (p == Current) {
            target += position_;
        } else if (p == End) {
            target += size_;
        }
        position_ = target < 0 ? 0 : target;
    }

    TagLib::offset_t tell() const override { return position_; }
    TagLib::offset_t length() override { return size_; }
    void truncate(TagLib::offset_t /*length*/) override {}

private:
    std::string      name_;
    ReadableFilePtr  file_;
    TagLib::offset_t size_     = 0;
    TagLib::offset_t position_ = 0;
};

/// TagLib open on one file, with the stream it reads from when there is one.
struct TagFile {
    // Declared first, so it outlives the FileRef that reads from it.
    std::unique_ptr<SeamStream> stream;
    TagLib::FileRef             ref;
};

/// By name where the platform lets TagLib open the path itself, which is
/// everywhere but Android, and then exactly as before; otherwise over a stream
/// through the file access seam. TagLib picks the format from the name's
/// extension either way, and the stream carries the real path for that.
[[nodiscard]] TagFile openTagFile(const std::filesystem::path& path, bool audioProperties) {
    TagFile    opened;
    const auto access = fileAccess();
    if (access->opensByPath(path)) {
        opened.ref = TagLib::FileRef{TagLib::FileName{path.c_str()}, audioProperties};
        return opened;
    }
    ReadableFilePtr file = access->openRead(path);
    if (!file) {
        return opened;
    }
    opened.stream = std::make_unique<SeamStream>(pathToUtf8(path), std::move(file));
    opened.ref    = TagLib::FileRef{opened.stream.get(), audioProperties};
    return opened;
}

MetadataMap readWithTagLib(const Url& url) {
    silenceTagLibOnce();

    MetadataMap tags;

    const auto path = url.localPath();
    if (!path) {
        // TagLib opens the container itself and seeks freely, so it needs a real
        // file. Archive and HTTP sources get a reader over ISource in M6; the
        // descriptor's shape does not change when that lands.
        return tags;
    }

    // A fragment names a cue track or subsong, not a different file: the tags
    // belong to the file itself.
    TagFile         opened = openTagFile(*path, /*audioProperties=*/false);
    TagLib::FileRef& file  = opened.ref;
    if (file.isNull() || file.file() == nullptr) {
        return tags;
    }

    for (const auto& [key, values] : file.properties()) {
        const std::string name = lowercased(toUtf8(key));
        for (const auto& value : values) {
            tags.add(name, toUtf8(value));
        }
    }

    // A file with chapters is an album of them -- an audiobook, say -- and
    // its own title names the whole. Cog's reader makes the same
    // substitution, so the chapter rows, whose titles come from the decoder,
    // sit under one album name.
    if (hasTagLibChapters(file.file())) {
        if (const MetaValue* title = tags.find("title"); title != nullptr) {
            if (const auto* values = std::get_if<std::vector<std::string>>(title);
                values != nullptr) {
                tags.set("album", *values);
                tags.remove("title");
            }
        }
    }

    // Cover art. Only the first picture is kept: Cog shows one image, and
    // carrying a booklet's worth of scans through the playlist would grow the
    // library by tens of megabytes for something nothing displays.
    for (const auto& picture : file.complexProperties("PICTURE")) {
        const auto data = picture.find("data");
        if (data == picture.end()) {
            continue;
        }
        const TagLib::ByteVector bytes = data->second.value<TagLib::ByteVector>();
        if (bytes.isEmpty()) {
            continue;
        }
        const auto* begin = reinterpret_cast<const std::byte*>(bytes.data());
        tags.setBytes("albumart",
                      std::vector<std::byte>{begin, begin + bytes.size()});
        break;
    }

    return tags;
}

ChapterList readChaptersWithTagLib(const Url& url) {
    silenceTagLibOnce();

    const auto path = url.localPath();
    if (!path) {
        return {};
    }

    // With audio properties: the last MP4 chapter ends at the file's length.
    TagFile opened = openTagFile(*path, /*audioProperties=*/true);
    if (opened.ref.isNull() || opened.ref.file() == nullptr) {
        return {};
    }
    return readTagLibChapters(opened.ref);
}

}  // namespace

/// The writer half of this codec lives in TagLibWriter.cpp; declared here
/// because this is where the registrar that binds them is.
MetadataCapabilities probeTagsWithTagLib(const Url& url);
bool writeTagsWithTagLib(const Url& url, const MetadataMap& tags, MetadataWriteOptions& options);
bool writeTagsWithChaptersWithTagLib(const Url& url, const MetadataMap& tags,
                                     const ChapterList& chapters,
                                     MetadataWriteOptions& options);

}  // namespace xpcog

void xpcog_register_taglib(xpcog::PluginRegistry& r) {
    r.addMetadataReader({
        .name         = "TagLibReader",
        .priority     = xpcog::kDefaultPriority,
        .extensions   = {},  // format-agnostic: offered for everything
        .read         = &xpcog::readWithTagLib,
        .readChapters = &xpcog::readChaptersWithTagLib,
        .available    = nullptr,
    });

    // Same format-agnostic stance as the reader: an empty extension list
    // means "try this writer for anything and let the probe decide". The
    // probe is what knows -- save-ability belongs to the container TagLib
    // opens, not to the extension.
    r.addMetadataWriter({
        .name          = "TagLibWriter",
        .priority      = xpcog::kDefaultPriority,
        .extensions    = {},
        .write         = &xpcog::writeTagsWithTagLib,
        .writeChapters = &xpcog::writeTagsWithChaptersWithTagLib,
        .probe         = &xpcog::probeTagsWithTagLib,
        .available     = nullptr,
    });
}
