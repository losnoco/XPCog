// Port of Cog Plugins/HTTPSource/HTTPSource.m, over the transport in
// core/net/HttpTransport.hpp rather than NSURLSession: libcurl on Windows and
// Linux, the platform's own HTTP stack where one is installed -- Android's, so
// that a stream honours the system's proxy and certificates.
//
// The shape is Cog's: a worker thread owns the transfer and fills a ring, the
// decoder's thread drains it, and a seek that the ring cannot satisfy restarts
// the request with a Range header. The two pieces most likely to be wrong live
// next door with tests on them -- StreamBuffer for the ring and seek arithmetic,
// IcyDemux for the SHOUTcast framing. What is left here is driving the request.
//
// Two notes on that:
//
//   * The stall timeout is checked in read(), not by the transport. When
//     playback is paused the decoder stops draining, the ring fills, the sink
//     blocks on purpose, and a transport watching its own throughput would
//     count that as a stalled transfer and reconnect every ten seconds of
//     pause. Cog checks the clock on the reading side for the same reason,
//     where "no data for ten seconds" can only mean the network.
//
//   * Cancellation is a generation counter rather than a call into the
//     transport from another thread. The sink compares the generation its
//     request was started with against the current one, so a seek or a close
//     ends the transfer at the transport's next callback without anything
//     racing on its state.

#include "IcyDemux.hpp"
#include "StreamBuffer.hpp"

#include "xpcog/core/Plugin.hpp"
#include "xpcog/core/PluginRegistry.hpp"
#include "xpcog/core/Settings.hpp"
#include "xpcog/core/net/HttpTransport.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace xpcog {
namespace {

using namespace std::chrono_literals;

/// Cog's HTTP_STREAMING_BUFFER_SIZE_DEFAULT and the bounds it accepts.
constexpr std::size_t kBufferSize    = 0x40000;
constexpr std::size_t kMinBufferSize = 0x10000;
constexpr std::size_t kMaxBufferSize = 0x8000000;

/// Cog's rule exactly: out of range, or not a power of two, falls back to the
/// default rather than being clamped. The power-of-two requirement is not
/// fussiness -- StreamBuffer indexes the ring with a mask.
[[nodiscard]] std::size_t bufferSizeFrom(const Settings* settings) {
    if (settings == nullptr) {
        return kBufferSize;
    }
    const auto requested = static_cast<std::size_t>(settings->HttpStreamingBufferSize());
    if (requested < kMinBufferSize || requested > kMaxBufferSize ||
        (requested & (requested - 1)) != 0) {
        return kBufferSize;
    }
    return requested;
}

/// Cog's TIMEOUT: seconds without a byte before the connection is assumed dead.
constexpr auto kStallTimeout = 10s;

/// Cog's redirectsRemaining.
constexpr long kMaxRedirects = 10;

/// How long a reconnect waits before trying again, and how many fruitless
/// attempts in a row end the stream. Cog reconnects immediately and forever,
/// which against a server that is simply down is a hot loop.
constexpr auto kRetryDelay    = 500ms;
constexpr int  kMaxFutileRetries = 5;

class HttpSource final : public ISource {
public:
    ~HttpSource() override { HttpSource::close(); }

    void setSettings(const Settings* settings) override { settings_ = settings; }

    bool open(const Url& url) override {
        close();

        transport_ = httpTransport();
        if (!transport_) {
            return false;
        }

        // Sized here rather than at construction: the registry hands settings
        // over after the source exists, and the ring is cheap to rebuild.
        buffer_ = codecs::StreamBuffer{bufferSizeFrom(settings_)};

        url_       = url;
        requestUrl_ = url.withoutFragment().toString();
        stop_      = false;
        state_     = State::Connecting;
        seekToEnd_ = false;

        worker_ = std::thread([this] { run(); });

        // Wait for the headers, so mimeType() can pick a decoder. A stream that
        // never answers must not hang the caller for ever -- and today the
        // caller can be the GUI thread (see the known gap on synchronous
        // play()), so the cap is barely above the 10 s connect timeout rather
        // than a generous one: a server that accepted the connection but has
        // sent nothing for that long is not about to start.
        std::unique_lock lock(mutex_);
        const bool ready = headersKnown_.wait_for(lock, 12s, [this] {
            return demux_.headersComplete() || state_ == State::Finished ||
                   state_ == State::Aborted;
        });

        if (!ready || state_ == State::Aborted) {
            lock.unlock();
            close();
            return false;
        }
        return true;
    }

    [[nodiscard]] bool seekable() const override {
        const std::lock_guard lock(mutex_);
        return demux_.headers().contentLength > 0;
    }

    bool seek(std::int64_t offset, int whence) override {
        // A decoder measuring the file does seek(0, SEEK_END) then tell(). Cog
        // answers that without a request and refuses every other end-relative
        // seek, having no way to reach a position it cannot name absolutely.
        if (whence == SEEK_END) {
            if (offset != 0) {
                return false;
            }
            const std::lock_guard lock(mutex_);
            if (demux_.headers().contentLength <= 0) {
                return false;
            }
            seekToEnd_ = true;
            return true;
        }

        std::unique_lock lock(mutex_);
        seekToEnd_ = false;

        const std::int64_t target =
            (whence == SEEK_CUR) ? buffer_.tell() + offset : offset;
        if (target < 0) {
            return false;
        }

        if (buffer_.seekWithinWindow(target)) {
            spaceAvailable_.notify_all();
            return true;
        }

        // Out of the window: restart the transfer at the new offset.
        buffer_.reset(target);
        demux_.resetTransport();
        requestRestartLocked();
        lock.unlock();
        spaceAvailable_.notify_all();
        return true;
    }

    [[nodiscard]] std::int64_t tell() const override {
        const std::lock_guard lock(mutex_);
        if (seekToEnd_) {
            return demux_.headers().contentLength;
        }
        return buffer_.tell();
    }

    std::int64_t read(void* out, std::int64_t bytes) override {
        if (bytes <= 0) {
            return 0;
        }

        auto*            dst  = static_cast<std::byte*>(out);
        std::size_t      done = 0;
        const auto       want = static_cast<std::size_t>(bytes);
        std::unique_lock lock(mutex_);

        // Cog leaves seektoend set until the next seek, so tell() keeps
        // answering the file length after the decoder has read past it.
        seekToEnd_ = false;

        while (done < want) {
            buffer_.applyPendingSkip();

            if (const std::size_t got = buffer_.read(dst + done, want - done);
                got > 0) {
                done += got;
                spaceAvailable_.notify_all();
                continue;
            }

            if (stop_ || state_ == State::Aborted) {
                break;
            }
            if (state_ == State::Finished && buffer_.buffered() == 0) {
                // Covers a forward seek left pending past the end: there is
                // nothing further to skip into, so this is the end of input.
                break;
            }

            // Nothing buffered. Cog's timeout check sits exactly here: only a
            // reader that is waiting can tell the difference between a stalled
            // connection and a decoder that simply is not asking.
            if (state_ == State::Streaming &&
                std::chrono::steady_clock::now() - lastData_ > kStallTimeout) {
                requestRestartLocked();
                spaceAvailable_.notify_all();
                continue;
            }

            dataReady_.wait_for(lock, 100ms);
        }

        if (done == 0 && (stop_ || state_ == State::Aborted)) {
            return -1;
        }
        return static_cast<std::int64_t>(done);
    }

    void close() override {
        {
            const std::lock_guard lock(mutex_);
            if (!worker_.joinable() && !stop_) {
                return;
            }
            stop_ = true;
            ++generation_;
        }
        dataReady_.notify_all();
        spaceAvailable_.notify_all();
        headersKnown_.notify_all();

        if (worker_.joinable()) {
            worker_.join();
        }
    }

    [[nodiscard]] const Url& url() const override { return url_; }

    [[nodiscard]] std::string mimeType() const override {
        const std::lock_guard lock(mutex_);
        return demux_.headers().contentType;
    }

    [[nodiscard]] MetadataMap takeUpdatedMetadata() override {
        const std::lock_guard lock(mutex_);
        return demux_.takeUpdatedMetadata();
    }

    void interrupt() override {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
            ++generation_;
        }
        dataReady_.notify_all();
        spaceAvailable_.notify_all();
        headersKnown_.notify_all();
    }

private:
    enum class State : std::uint8_t { Connecting, Streaming, Finished, Aborted };

    /// Ends the transfer in flight and has the worker start a new one from
    /// StreamBuffer::resumeOffset(). Caller holds the lock.
    void requestRestartLocked() {
        ++generation_;
        restartRequested_ = true;
        state_            = State::Connecting;
        lastData_         = std::chrono::steady_clock::now();
    }

    // --- worker thread ------------------------------------------------------

    void run() {
        int futileRetries = 0;

        for (;;) {
            std::uint64_t myGeneration = 0;
            std::int64_t  resumeFrom   = 0;
            {
                const std::lock_guard lock(mutex_);
                if (stop_) {
                    break;
                }
                restartRequested_ = false;
                myGeneration      = generation_;
                resumeFrom        = buffer_.resumeOffset();
                bytesThisRequest_ = 0;
                lastData_         = std::chrono::steady_clock::now();
            }

            const bool completed = performRequest(myGeneration, resumeFrom);

            std::unique_lock lock(mutex_);
            if (stop_) {
                break;
            }
            if (restartRequested_ || generation_ != myGeneration) {
                continue;  // a seek or a stall asked for this; go round again
            }

            const bool gotBytes = bytesThisRequest_ > 0;
            // Only an icy-* header makes a clean close mean "reconnect". A plain
            // response without Content-Length -- chunked, say -- ends when it
            // ends, and treating a missing length as a live stream would
            // reconnect for ever at the end of every such file.
            const bool continuous = demux_.headers().continuous;
            const bool started    = gotBytes || demux_.headersComplete();

            if (completed && !continuous) {
                state_ = State::Finished;
                dataReady_.notify_all();
                headersKnown_.notify_all();
                break;
            }

            if (!started) {
                // Never got anywhere: the URL is wrong, or the host is not
                // there. Retrying would only repeat the same failure.
                state_ = State::Aborted;
                dataReady_.notify_all();
                headersKnown_.notify_all();
                break;
            }

            futileRetries = gotBytes ? 0 : futileRetries + 1;
            if (futileRetries >= kMaxFutileRetries) {
                state_ = State::Aborted;
                dataReady_.notify_all();
                break;
            }

            // Reconnect. The transport state resets -- the new response repeats
            // its headers and restarts the metaint cycle -- but the tags and the
            // buffer belong to the stream and survive.
            demux_.resetTransport();
            state_ = State::Connecting;
            stopping_.wait_for(lock, kRetryDelay, [this] { return stop_; });
        }

        const std::lock_guard lock(mutex_);
        if (state_ != State::Finished) {
            state_ = State::Aborted;
        }
        dataReady_.notify_all();
        headersKnown_.notify_all();
    }

    bool performRequest(std::uint64_t myGeneration, std::int64_t resumeFrom) {
        HttpRequest request;
        request.url          = requestUrl_;
        request.maxRedirects = kMaxRedirects;
        request.headers      = {{"Icy-MetaData", "1"}};
        if (resumeFrom > 0) {
            request.headers.emplace_back("Range", "bytes=" + std::to_string(resumeFrom) + "-");
            // A transport that decompresses transparently would make the offsets
            // a Range names offsets into bytes nobody sees.
            request.headers.emplace_back("Accept-Encoding", "identity");
        }

        Sink sink{this, myGeneration};
        return transport_->perform(request, sink).completed;
    }

    /// The transport's callbacks, for one request: each checks first that a seek,
    /// a stall or a close has not made the request stale.
    class Sink final : public IHttpResponseSink {
    public:
        Sink(HttpSource* self, std::uint64_t generation)
            : self_(self), generation_(generation) {}

        bool header(std::string_view line) override {
            if (self_->stale(generation_)) {
                return false;
            }
            {
                const std::lock_guard lock(self_->mutex_);
                self_->demux_.feedHeaderLine(line);
                self_->lastData_ = std::chrono::steady_clock::now();
                if (self_->demux_.headersComplete() && self_->state_ == State::Connecting) {
                    self_->state_ = State::Streaming;
                }
            }
            self_->headersKnown_.notify_all();
            return true;
        }

        bool body(std::span<const std::byte> data) override {
            if (self_->stale(generation_)) {
                return false;
            }
            const bool ok = self_->demux_.feedBody(
                data, [this](const std::byte* audio, std::size_t length) {
                    return self_->store(audio, length, generation_);
                });
            self_->headersKnown_.notify_all();
            return ok;
        }

        bool cancelled() override { return self_->stale(generation_); }

    private:
        HttpSource*   self_;
        std::uint64_t generation_;
    };

    [[nodiscard]] bool stale(std::uint64_t generation) const {
        const std::lock_guard lock(mutex_);
        return stop_ || generation != generation_;
    }

    /// Moves audio into the ring, waiting while it is full. Returns short only
    /// when the transfer should end.
    std::size_t store(const std::byte* audio, std::size_t length,
                      std::uint64_t generation) {
        std::unique_lock lock(mutex_);
        std::size_t      done = 0;

        while (done < length) {
            if (stop_ || generation != generation_) {
                break;
            }

            if (const std::size_t put = buffer_.write(audio + done, length - done);
                put > 0) {
                done += put;
                bytesThisRequest_ += put;
                lastData_ = std::chrono::steady_clock::now();
                if (state_ == State::Connecting) {
                    state_ = State::Streaming;
                }
                dataReady_.notify_all();
                continue;
            }

            // Full. The decoder is behind, or paused; this is back-pressure
            // rather than a fault, so it waits rather than dropping audio.
            spaceAvailable_.wait_for(lock, 20ms);
        }
        return done;
    }

    mutable std::mutex      mutex_;
    std::condition_variable dataReady_;
    std::condition_variable spaceAvailable_;
    std::condition_variable headersKnown_;
    std::condition_variable stopping_;

    const Settings*      settings_ = nullptr;
    codecs::StreamBuffer buffer_{kBufferSize};
    codecs::IcyDemux     demux_;

    std::shared_ptr<IHttpTransport> transport_;

    Url         url_;
    std::string requestUrl_;
    std::thread worker_;

    State         state_            = State::Connecting;
    bool          stop_             = false;
    bool          restartRequested_ = false;
    bool          seekToEnd_        = false;
    std::uint64_t generation_       = 0;
    std::size_t   bytesThisRequest_ = 0;

    std::chrono::steady_clock::time_point lastData_ =
        std::chrono::steady_clock::now();
};

constexpr std::string_view kSchemes[] = {"http", "https"};

}  // namespace
}  // namespace xpcog

void xpcog_register_httpsource(xpcog::PluginRegistry& r) {
    r.addSource({
        .name     = "HttpSource",
        .priority = xpcog::kDefaultPriority,
        .schemes  = xpcog::kSchemes,
        .create   = []() -> xpcog::SourcePtr {
            return std::make_unique<xpcog::HttpSource>();
        },
        .available = nullptr,
    });
}
