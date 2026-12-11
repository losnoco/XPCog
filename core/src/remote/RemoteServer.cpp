#include "xpcog/core/remote/RemoteServer.hpp"

#include "CallGate.hpp"
#include "RateLimit.hpp"
#include "Router.hpp"
#include "Routes.hpp"

#include "xpcog/core/Version.hpp"
#include "xpcog/core/remote/Token.hpp"

// Included here and nowhere a public header can see it. httplib.h pulls in
// <winsock2.h> on Windows, and a core header dragging that into every
// translation unit that includes it would be a fresh category of problem -- so
// the server lives behind Impl and the include stays in this file.
#include <httplib.h>

#include <nlohmann/json.hpp>

#include <cctype>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace xpcog::remote {

// The shared response shapes live here rather than in Routes.cpp because the
// router needs them for the answers no handler ever produces -- 401, 404, 405,
// 413 -- and a route that failed validation and a request that never reached one
// should not answer in two different shapes.
RawResponse jsonResponse(const nlohmann::json& body, int status) {
    RawResponse response;
    response.status = status;
    response.body   = body.dump();
    return response;
}

RawResponse jsonError(int status, std::string_view code, std::string_view message,
                      std::string_view field) {
    // Cog's shape: `error` is the sentence. The code and the field are this
    // player's, beside it, so a client written against Cog reads what it
    // expects and one written against this can still branch on a name.
    nlohmann::json body;
    body["error"] = message;
    body["code"]  = code;
    if (!field.empty()) {
        body["field"] = field;
    }
    return jsonResponse(body, status);
}

RawResponse interfaceBusy() {
    RawResponse response =
        jsonError(503, "ui_busy", "The player did not answer in time.");
    response.headers.emplace_back("Retry-After", "1");
    return response;
}

RawResponse outcomeResponse(Outcome outcome, const nlohmann::json& body) {
    switch (outcome) {
        case Outcome::Ok:
            if (body.is_null()) {
                // A command that worked and has nothing to say, as Cog answers
                // one.
                RawResponse done;
                done.status = 204;
                done.contentType.clear();
                return done;
            }
            return jsonResponse(body);
        case Outcome::Busy: {
            // A start or stop is in flight and the player would silently decline.
            // Saying so is the difference between an API that reports what
            // happened and one that reports what was asked.
            RawResponse response = jsonError(
                409, "busy", "A track is starting or stopping; try again shortly.");
            response.headers.emplace_back("Retry-After", "1");
            return response;
        }
        case Outcome::NotFound:
            return jsonError(404, "not_found", "No such track, key or preset.");
        case Outcome::Rejected:
            return jsonError(400, "bad_request", "The player refused that value.");
        case Outcome::ReadOnly:
            return jsonError(403, "read_only",
                             "That is session state rather than a setting.");
        case Outcome::Unsupported:
            return jsonError(501, "not_implemented", "This player cannot do that.");
    }
    return jsonError(500, "internal", "Unreachable.");
}

namespace {

/// The bearer token in an Authorization header, or empty when there is not one
/// in the shape this accepts.
///
/// The scheme is compared case-insensitively because RFC 7235 says it is
/// case-insensitive, and a client that sends "bearer" is not wrong.
std::string_view bearerToken(std::string_view authorization) {
    constexpr std::string_view kScheme = "bearer ";
    if (authorization.size() <= kScheme.size()) {
        return {};
    }
    for (std::size_t i = 0; i < kScheme.size(); ++i) {
        const char given = static_cast<char>(
            std::tolower(static_cast<unsigned char>(authorization[i])));
        if (given != kScheme[i]) {
            return {};
        }
    }
    std::string_view token = authorization.substr(kScheme.size());
    while (!token.empty() && token.front() == ' ') {
        token.remove_prefix(1);
    }
    return token;
}

/// Is `text` a dotted-quad in 127.0.0.0/8?
///
/// Parsed by hand rather than with inet_pton, because this has to answer the
/// same on three platforms without dragging a socket header into a file that
/// otherwise has none, and because a strict parse is the whole point: anything
/// with a character left over -- "127.0.0.1.example.com", "127.0.0.1 " -- is not
/// an address and must not be read as one.
bool isLoopbackIPv4(std::string_view text) {
    unsigned    first = 0;
    std::size_t at    = 0;
    for (int octet = 0; octet < 4; ++octet) {
        if (octet > 0) {
            if (at >= text.size() || text[at] != '.') {
                return false;
            }
            ++at;
        }
        const std::size_t start = at;
        unsigned          value = 0;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
            value = value * 10 + static_cast<unsigned>(text[at] - '0');
            if (value > 255) {
                return false;
            }
            ++at;
        }
        if (at == start || at - start > 3) {
            return false;
        }
        if (octet == 0) {
            first = value;
        }
    }
    return at == text.size() && first == 127;
}

/// Did this connection come from the machine the player is running on?
///
/// The peer is what the socket reports -- getpeername() by way of httplib's
/// remote_addr -- rather than anything the client said, so there is nothing here
/// to forge: a request carrying "X-Forwarded-For: 127.0.0.1" is not loopback,
/// and a packet with a spoofed loopback source never completes a handshake
/// because the answers go to the address it claimed.
///
/// Both families, and the mapped form in between: a socket bound to :: and
/// connected to over IPv4 reports "::ffff:127.0.0.1".
bool isLoopbackPeer(std::string_view peer) {
    constexpr std::string_view kMapped = "::ffff:";
    if (peer.size() > kMapped.size()) {
        bool mapped = true;
        for (std::size_t i = 0; i < kMapped.size(); ++i) {
            const char given =
                static_cast<char>(std::tolower(static_cast<unsigned char>(peer[i])));
            if (given != kMapped[i]) {
                mapped = false;
                break;
            }
        }
        if (mapped) {
            peer.remove_prefix(kMapped.size());
        }
    }
    return peer == "::1" || isLoopbackIPv4(peer);
}

// --- Host and Origin --------------------------------------------------------
//
// Cog's two checks, for Cog's reason: a page in any browser on this machine can
// reach localhost, and the token is not what stops it when the listener has
// switched the token off for local programs. What only a browser would send is
// refused instead -- a host name that DNS could have rebound to this address,
// or an Origin that is not this server.

/// The host of a Host header, without its port or the brackets of an IPv6
/// literal, and whether it was bracketed.
struct HostHeader {
    std::string host;
    std::string port;
    bool        bracketed = false;
    bool        valid     = false;
};

HostHeader parseHost(std::string_view header) {
    while (!header.empty() && (header.front() == ' ' || header.front() == '\t')) {
        header.remove_prefix(1);
    }
    while (!header.empty() && (header.back() == ' ' || header.back() == '\t')) {
        header.remove_suffix(1);
    }
    HostHeader parsed;
    if (header.empty()) {
        return parsed;
    }
    std::string_view rest;
    if (header.front() == '[') {
        const std::size_t end = header.find(']');
        if (end == std::string_view::npos) {
            return parsed;
        }
        parsed.host      = std::string{header.substr(1, end - 1)};
        parsed.bracketed = true;
        rest             = header.substr(end + 1);
    } else {
        const std::size_t colon = header.rfind(':');
        parsed.host = std::string{header.substr(0, colon)};
        rest = colon == std::string_view::npos ? std::string_view{} : header.substr(colon);
    }
    if (!rest.empty()) {
        if (rest.front() != ':') {
            return parsed;
        }
        parsed.port = std::string{rest.substr(1)};
    }
    for (char& c : parsed.host) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    parsed.valid = !parsed.host.empty();
    return parsed;
}

bool isIPv4Literal(std::string_view text) {
    int         octets = 0;
    std::size_t at     = 0;
    while (at < text.size()) {
        const std::size_t start = at;
        unsigned          value = 0;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
            value = value * 10 + static_cast<unsigned>(text[at] - '0');
            if (value > 255) {
                return false;
            }
            ++at;
        }
        if (at == start || at - start > 3) {
            return false;
        }
        ++octets;
        if (at == text.size()) {
            break;
        }
        if (text[at] != '.') {
            return false;
        }
        ++at;
        if (at == text.size()) {
            return false;
        }
    }
    return octets == 4;
}

/// Loose on purpose: hex digits, colons and dots, with a zone allowed after a
/// percent sign. A DNS name cannot contain a colon, so nothing that could be
/// rebound passes for one of these.
bool isIPv6Literal(std::string_view text) {
    const std::size_t zone = text.find('%');
    if (zone != std::string_view::npos) {
        text = text.substr(0, zone);
    }
    if (text.find(':') == std::string_view::npos) {
        return false;
    }
    for (const char c : text) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex && c != ':' && c != '.') {
            return false;
        }
    }
    return true;
}

bool endsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           text.substr(text.size() - suffix.size()) == suffix;
}

/// An address cannot be rebound to another server, and localhost is this
/// machine. Bound wider than loopback, names on the local network's own
/// `.local` are allowed too: they resolve nowhere else.
bool isAllowedHost(const HostHeader& host, bool beyondLoopback) {
    if (host.host == "localhost" || isIPv4Literal(host.host) ||
        isIPv6Literal(host.host)) {
        return true;
    }
    return beyondLoopback &&
           (endsWith(host.host, ".local") || endsWith(host.host, ".local."));
}

/// Is `origin` this very server? Only a browser sends the header, and the only
/// pages served here are this server's own.
bool isOwnOrigin(std::string_view origin, const HostHeader& host) {
    const std::size_t scheme = origin.find("://");
    if (scheme == std::string_view::npos) {
        return false;
    }
    const bool       secure = origin.substr(0, scheme) == "https";
    std::string_view rest   = origin.substr(scheme + 3);
    const std::size_t slash = rest.find('/');
    if (slash != std::string_view::npos) {
        rest = rest.substr(0, slash);
    }
    const HostHeader from = parseHost(rest);
    if (!from.valid || from.host != host.host) {
        return false;
    }
    const std::string fallback = secure ? "443" : "80";
    return (from.port.empty() ? fallback : from.port) ==
           (host.port.empty() ? std::string{"80"} : host.port);
}

bool isLoopbackAddress(std::string_view address) {
    return address == "localhost" || address == "::1" || isLoopbackIPv4(address);
}

/// The media type of a Content-Type, lower-cased and without its parameters.
std::string mediaType(std::string_view contentType) {
    const std::size_t end = contentType.find(';');
    if (end != std::string_view::npos) {
        contentType = contentType.substr(0, end);
    }
    while (!contentType.empty() && contentType.front() == ' ') {
        contentType.remove_prefix(1);
    }
    while (!contentType.empty() && contentType.back() == ' ') {
        contentType.remove_suffix(1);
    }
    std::string type{contentType};
    for (char& c : type) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return type;
}

bool isBlank(std::string_view body) {
    for (const char c : body) {
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            return false;
        }
    }
    return true;
}

/// The one answer for every way a request can fail to authenticate.
///
/// Missing, malformed and wrong are the same response down to the byte. A client
/// that could tell them apart could learn whether a token exists, whether it is
/// the right length, and eventually more; and none of that is worth the
/// diagnostic. The realm names the player so a browser's prompt says who is
/// asking.
RawResponse unauthorized() {
    RawResponse response = jsonError(401, "unauthorized", "A bearer token is required.");
    response.headers.emplace_back("WWW-Authenticate",
                                  R"(Bearer realm="XPCog", error="invalid_token")");
    return response;
}

}  // namespace

struct RemoteServer::Impl {
    IPlayerControl& control;
    Dispatcher      dispatch;
    ServerConfig    config;

    RateLimit       rateLimit;
    Router          router;
    CallGate        gate;
    httplib::Server server;
    std::thread     thread;
    int             port = 0;

    Impl(IPlayerControl& c, Dispatcher d, ServerConfig cfg)
        : control(c),
          dispatch(std::move(d)),
          config(std::move(cfg)),
          gate(control, dispatch, config.callTimeout) {}
};

RemoteServer::RemoteServer(IPlayerControl& control, Dispatcher dispatch,
                           ServerConfig config)
    : impl_(std::make_unique<Impl>(control, std::move(dispatch), std::move(config))) {}

RemoteServer::~RemoteServer() { stop(); }

bool RemoteServer::start(std::string* error) {
    // Refused rather than served open. A server with no token is not a
    // convenience, it is every process on the network holding the transport.
    if (impl_->config.token.empty()) {
        if (error != nullptr) {
            *error = "no access token";
        }
        return false;
    }

    // One handler per method, each matching every path, because routing is
    // handle()'s job and cpp-httplib's own router would be a second table to
    // keep in step with the one the OpenAPI document is generated from.
    //
    // Registered as route handlers rather than through
    // set_pre_routing_handler(), and that is not a style choice: httplib reads
    // the request body only *after* a matcher has matched, so a pre-routing
    // handler sees an empty body on every POST, PUT and PATCH. It cost a
    // socket test to notice, because handle() is fed a body directly everywhere
    // else and could not have shown it.
    auto serve = [this](const httplib::Request& in, httplib::Response& out) {
        RawRequest request;
        request.method = in.method;
        request.path   = in.path;
        // in.path is already decoded and stripped of the query; the raw target
        // is where the query still is.
        const std::size_t mark = in.target.find('?');
        request.query = (mark == std::string::npos) ? std::string{}
                                                    : in.target.substr(mark + 1);
        request.body          = in.body;
        request.contentType   = in.get_header_value("Content-Type");
        request.authorization  = in.get_header_value("Authorization");
        request.acceptEncoding = in.get_header_value("Accept-Encoding");
        request.host          = in.get_header_value("Host");
        request.origin        = in.get_header_value("Origin");
        request.peer          = in.remote_addr;

        const RawResponse answer = handle(request);
        for (const auto& [name, value] : answer.headers) {
            out.set_header(name, value);
        }
        out.status = answer.status;
        // A 204 has no body and so no type, and httplib would otherwise send
        // "Content-Length: 0" with a Content-Type describing nothing.
        if (!answer.contentType.empty()) {
            out.set_content(answer.body, answer.contentType);
        }
    };

    impl_->server.Get(".*", serve);
    impl_->server.Post(".*", serve);
    impl_->server.Put(".*", serve);
    impl_->server.Patch(".*", serve);
    impl_->server.Delete(".*", serve);

    // One socket option, spelled differently on either side, and *not* httplib's
    // default on either.
    //
    // What is wanted is the same in both places: one XPCog owns the port, and a
    // second one -- or a stale one that has not exited -- is told the port is
    // taken rather than quietly sharing it. Sharing is the dangerous outcome,
    // because the kernel then hands each request to whichever process it likes
    // and a remote control drives an arbitrary one of two players; it also means
    // a clash is never reported, so the preferences pane could never say so.
    //
    // httplib's default_socket_options sets SO_REUSEPORT where the platform has
    // it, which is exactly that sharing. Right for a web server behind a load
    // balancer, wrong here.
    //
    // The names then invert. On POSIX, SO_REUSEADDR permits rebinding a port
    // whose previous socket is in TIME_WAIT -- what makes a port change in the
    // preferences pane take effect without a wait -- and still refuses a second
    // live listener. On Windows the same constant means something else entirely:
    // it *allows* binding a port another socket is actively listening on, which
    // is the hijack the POSIX option prevents. SO_EXCLUSIVEADDRUSE is the one
    // that means there what SO_REUSEADDR means everywhere else.
    //
    // Found by the socket test, on CI, having shipped in 1.5.0 -- there is no
    // Windows here to have caught it earlier.
    impl_->server.set_socket_options([](socket_t sock) {
#ifdef _WIN32
        httplib::set_socket_opt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    });

    // Bounded on purpose. cpp-httplib is a thread per connection, so without a
    // cap two clients holding keep-alive open can starve everything else.
    impl_->server.new_task_queue = [] { return new httplib::ThreadPool(4); };
    impl_->server.set_keep_alive_max_count(8);
    impl_->server.set_read_timeout(5, 0);
    // A body cap, or POST /playlist/tracks with a hundred thousand URLs is an
    // out-of-memory rather than a 413: httplib buffers a whole body before any
    // of this sees it.
    impl_->server.set_payload_max_length(1024U * 1024U);

    // Port 0 means "any free one", and the two calls are genuinely different:
    // bind_to_port answers a bool, so it cannot say which port it got, and only
    // bind_to_any_port returns one. Tests ask for 0 so they never collide with
    // whatever else is listening on the machine running them.
    if (impl_->config.port == 0) {
        impl_->port = impl_->server.bind_to_any_port(impl_->config.address);
        if (impl_->port <= 0) {
            if (error != nullptr) {
                *error = "could not bind " + impl_->config.address;
            }
            return false;
        }
    } else if (impl_->server.bind_to_port(impl_->config.address, impl_->config.port)) {
        impl_->port = impl_->config.port;
    } else {
        if (error != nullptr) {
            *error = "could not bind " + impl_->config.address + ":" +
                     std::to_string(impl_->config.port);
        }
        return false;
    }

    impl_->thread = std::thread([this] { impl_->server.listen_after_bind(); });
    // Waiting for the accept loop rather than returning into a race: a caller
    // that connects the moment start() answers would otherwise sometimes arrive
    // before there is anything listening.
    impl_->server.wait_until_ready();
    return true;
}

void RemoteServer::stop() {
    if (impl_ == nullptr) {
        return;
    }
    // The gate first, so requests waiting on the interface thread are released
    // at once rather than each sitting out its full timeout before the listener
    // can join. Then the socket, then the thread -- and only after all three may
    // the owner destroy the IPlayerControl this holds a reference to.
    impl_->gate.close();
    impl_->server.stop();
    if (impl_->thread.joinable()) {
        impl_->thread.join();
    }
    impl_->port = 0;
}

int RemoteServer::boundPort() const { return impl_ == nullptr ? 0 : impl_->port; }

RawResponse RemoteServer::handle(const RawRequest& request) {
    RawResponse response = answer(request);
    if (request.method == "HEAD") {
        response.body.clear();
    }
    // On everything, the refusals included, and cheap. nosniff is what stops a
    // JSON error body being read as something executable by a browser that went
    // looking.
    response.headers.emplace_back("X-Content-Type-Options", "nosniff");
    response.headers.emplace_back("Cache-Control", "no-store");
    // Deliberately no CORS headers at all. A page on another origin cannot reach
    // this even holding a stolen token, and there is nothing to preflight past.
    return response;
}

RawResponse RemoteServer::answer(const RawRequest& request) {
    // HEAD is GET without the body, on every route that has a GET.
    const std::string_view method = request.method == "HEAD" ? "GET" : request.method;

    // Matched first, and not yet acted on: whether a token is needed depends on
    // the route, and an unknown path must still be answered 401 rather than 404
    // to somebody who has not shown one.
    const Router::Match match = impl_->router.find(method, request.path);
    const bool          open  = match.route != nullptr && match.route->open;

    // Host and Origin before the token, and for every route, the open ones
    // included: these are what stop a page in a browser, and the pages a browser
    // can be talked into fetching are exactly the ones that need no token.
    const HostHeader host = parseHost(request.host);
    if (!host.valid || !isAllowedHost(host, !isLoopbackAddress(impl_->config.address))) {
        return jsonError(403, "forbidden", "Host not allowed.");
    }
    if (!request.origin.empty() && !isOwnOrigin(request.origin, host)) {
        return jsonError(403, "forbidden", "Cross-origin requests are not allowed.");
    }

    // The exemption for a connection from this machine is off unless it was
    // asked for -- granted by default it would mean every process on the
    // machine holds the transport, which is not the promise the preferences
    // pane makes.
    //
    // Checked after the token rather than before it, so a request that carries
    // the right one is not answered differently depending on where it came from,
    // and so the constant-time compare runs for every request that has a token
    // at all.
    const bool authenticated =
        constantTimeEquals(bearerToken(request.authorization), impl_->config.token) ||
        (impl_->config.allowLoopbackWithoutToken && isLoopbackPeer(request.peer));

    if (!open && !authenticated) {
        const std::chrono::milliseconds penalty = impl_->rateLimit.noteFailure(request.peer);
        if (penalty.count() > 0) {
            std::this_thread::sleep_for(penalty);
        }
        return unauthorized();
    }
    if (authenticated) {
        impl_->rateLimit.noteSuccess(request.peer);
    }

    if (match.route == nullptr) {
        if (match.allowed.empty()) {
            return jsonError(404, "not_found", "No such endpoint.");
        }
        // The path exists under other methods, which is a different mistake from
        // a wrong path and worth saying so -- otherwise the reader goes looking
        // for a typo in a URL that is correct.
        RawResponse response = jsonError(405, "method_not_allowed", "Method not allowed.");
        std::string allow;
        for (const std::string_view allowed : match.allowed) {
            if (!allow.empty()) {
                allow += ", ";
            }
            allow += allowed;
        }
        response.headers.emplace_back("Allow", allow);
        return response;
    }

    if (match.route->writes && !impl_->config.allowWrite) {
        return jsonError(403, "read_only",
                         "This server is configured to allow reads only.");
    }

    // An empty body is no arguments. Anything else has to say it is JSON --
    // which a form on somebody else's page cannot do without a preflight this
    // server never answers -- and has to be an object.
    //
    // Parsed non-throwing, because this is bytes off a socket and an exception
    // escaping into httplib's worker is not a way to answer 400.
    nlohmann::json body = nlohmann::json::object();
    if (!isBlank(request.body)) {
        if (mediaType(request.contentType) != "application/json") {
            return jsonError(415, "unsupported_media_type",
                             "Send the request body as application/json.");
        }
        body = nlohmann::json::parse(request.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) {
            return jsonError(400, "bad_request",
                             "The request body must be a JSON object.");
        }
    }

    const Query query{request.query};
    const Ctx   ctx{impl_->gate, request, query, match.path, body};

    return match.route->handler(ctx);
}


bool remoteServerAvailable() noexcept { return true; }

}  // namespace xpcog::remote
