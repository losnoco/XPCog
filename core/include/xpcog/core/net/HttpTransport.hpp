// One HTTP request, from whoever can make it.
//
// Everything this program sends over HTTP goes through here: the streaming
// source in codecs/httpsource (and HLS on top of it, which fetches through
// whatever source claims the scheme) and the request-and-answer client in
// HttpClient.hpp that Last.fm, ListenBrainz and the lyrics lookup use.
//
// **Why a seam.** On Windows and Linux libcurl makes the request, and that is
// the transport built in. On Android it must not: a request there has to honour
// the system's proxy, the certificates the user installed and the app's network
// security policy, and only the platform's own stack knows those. So a platform
// can install its transport before anything asks, and every caller here takes
// whichever is installed without knowing which it got.
//
// **The shape is curl's**, because curl's was already the shape both callers
// were written against: header lines as they arrive, body bytes as they arrive,
// and the right to stop either at any callback. A transport that has its
// headers parsed already -- HttpURLConnection does -- renders them back into
// lines; IcyDemux and the client want lines anyway.

#pragma once

#include "xpcog/core/net/HttpClient.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace xpcog {

/// What to ask for.
struct HttpRequest {
    /// "GET" or "POST".
    std::string method = "GET";
    std::string url;

    /// Sent as given, `Content-Type` and `Range` included; the transport adds
    /// only the `User-Agent`.
    HttpHeaders headers;

    /// Sent as the body when non-empty; a POST with an empty body sends none.
    std::string body;

    /// Seconds to wait for the connection, and for the whole exchange. Zero
    /// for the whole exchange means no limit, which is what a radio stream
    /// that never ends needs.
    int connectTimeoutSeconds = 10;
    int timeoutSeconds        = 0;

    int maxRedirects = 10;

    /// Refuses a redirect to anything but https://. For requests that carry a
    /// session key, where following a redirect to http:// would be a downgrade
    /// nobody asked for.
    bool httpsRedirectsOnly = false;
};

/// Where the answer goes, as it arrives, on the thread that called perform().
///
/// Returning false from either callback ends the transfer, which perform()
/// then reports as not completed. cancelled() is asked between reads and while
/// waiting on the network, so a transfer that is blocked can still be ended
/// promptly; a sink that never cancels may always return false.
class IHttpResponseSink {
public:
    virtual ~IHttpResponseSink() = default;

    /// One header line without its line ending: the status line first, then
    /// `Name: value` lines, then an empty line. After a redirect the next
    /// response's lines follow, starting again from its status line.
    virtual bool header(std::string_view line) = 0;

    virtual bool body(std::span<const std::byte> data) = 0;

    [[nodiscard]] virtual bool cancelled() = 0;
};

/// How a request ended.
struct HttpResult {
    /// True when the response was received to its end. False when the
    /// transport failed, or the sink stopped it.
    bool completed = false;

    /// The final response's status, or 0 when none arrived.
    long status = 0;

    /// Why it did not complete, when the transport knows; empty when the sink
    /// stopped it.
    std::string error;
};

class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;

    /// Makes the request and blocks until it ends. Safe to call from any
    /// thread, and from several at once.
    [[nodiscard]] virtual HttpResult perform(const HttpRequest& request,
                                             IHttpResponseSink& sink) = 0;
};

/// Makes `transport` the one every later request uses, in place of the
/// built-in. Call once, before anything asks -- a platform's startup is the
/// place. Requests already in flight finish on the transport they started on.
void installHttpTransport(std::shared_ptr<IHttpTransport> transport);

/// The installed transport, or else the built-in libcurl one, or null in a
/// build that has neither: one configured without `XPCOG_WITH_CURL` whose
/// platform installed nothing.
[[nodiscard]] std::shared_ptr<IHttpTransport> httpTransport();

}  // namespace xpcog
