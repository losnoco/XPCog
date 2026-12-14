// The installed transport, and the request-and-answer client over it.

#include "xpcog/core/net/HttpTransport.hpp"

#include "BuiltinHttpTransport.hpp"

#include <mutex>
#include <utility>

namespace xpcog {
namespace {

/// Long enough for a slow mobile link, short enough that a submission worker
/// stuck on a dead host is not stuck for a whole track.
constexpr int kTimeoutSeconds = 20;

/// A response body that large is not one of ours: Last.fm's largest reply here
/// is a few hundred bytes. Bounded so a misdirected request at a radio stream
/// cannot fill memory.
constexpr std::size_t kMaxBody = 1U << 20;

std::mutex& installedMutex() {
    static std::mutex mutex;
    return mutex;
}
std::shared_ptr<IHttpTransport>& installed() {
    static std::shared_ptr<IHttpTransport> transport;
    return transport;
}

/// Keeps the body, ignores the headers, never cancels: an API call is short,
/// and its caller's thread is one it is happy to block.
class BodySink final : public IHttpResponseSink {
public:
    bool header(std::string_view) override { return true; }

    bool body(std::span<const std::byte> data) override {
        if (body_.size() + data.size() > kMaxBody) {
            tooLarge_ = true;
            return false;
        }
        body_.append(reinterpret_cast<const char*>(data.data()), data.size());
        return true;
    }

    bool cancelled() override { return false; }

    std::string body_;
    bool        tooLarge_ = false;
};

class TransportHttpClient final : public IHttpClient {
public:
    explicit TransportHttpClient(std::shared_ptr<IHttpTransport> transport)
        : transport_(std::move(transport)) {}

    HttpResponse post(std::string_view url, const HttpParams& params) override {
        return perform("POST", std::string{url}, formEncode(params),
                       {{"Content-Type", "application/x-www-form-urlencoded"}});
    }

    HttpResponse get(std::string_view url, const HttpParams& params) override {
        return get(url, params, {});
    }

    HttpResponse postJson(std::string_view url, std::string_view body,
                          const HttpHeaders& headers) override {
        HttpHeaders all{{"Content-Type", "application/json"}};
        all.insert(all.end(), headers.begin(), headers.end());
        return perform("POST", std::string{url}, std::string{body}, all);
    }

    HttpResponse get(std::string_view url, const HttpParams& params,
                     const HttpHeaders& headers) override {
        std::string target{url};
        if (!params.empty()) {
            target += (target.find('?') == std::string::npos) ? '?' : '&';
            target += formEncode(params);
        }
        return perform("GET", std::move(target), {}, headers);
    }

private:
    HttpResponse perform(std::string method, std::string url, std::string body,
                         HttpHeaders headers) {
        HttpRequest request;
        request.method                = std::move(method);
        request.url                   = std::move(url);
        request.body                  = std::move(body);
        request.headers               = std::move(headers);
        request.connectTimeoutSeconds = kTimeoutSeconds;
        request.timeoutSeconds        = kTimeoutSeconds;
        request.maxRedirects          = 5;
        request.httpsRedirectsOnly    = true;

        BodySink         sink;
        const HttpResult result = transport_->perform(request, sink);

        HttpResponse response;
        if (result.completed) {
            response.status = result.status;
            response.body   = std::move(sink.body_);
            return response;
        }
        // A failed request has no body worth reading, and handing back a partial
        // one would let a caller parse half a reply.
        if (!result.error.empty()) {
            response.error = result.error;
        } else if (sink.tooLarge_) {
            response.error = "the response was larger than any this program expects";
        } else {
            response.error = "the request did not complete";
        }
        return response;
    }

    std::shared_ptr<IHttpTransport> transport_;
};

}  // namespace

void installHttpTransport(std::shared_ptr<IHttpTransport> transport) {
    const std::lock_guard lock(installedMutex());
    installed() = std::move(transport);
}

std::shared_ptr<IHttpTransport> httpTransport() {
    {
        const std::lock_guard lock(installedMutex());
        if (installed()) {
            return installed();
        }
    }
    return detail::builtinHttpTransport();
}

std::unique_ptr<IHttpClient> makeHttpClient() {
    auto transport = httpTransport();
    if (!transport) {
        return nullptr;
    }
    return std::make_unique<TransportHttpClient>(std::move(transport));
}

std::unique_ptr<IHttpClient> makeCurlHttpClient() {
    auto transport = detail::builtinHttpTransport();
    if (!transport) {
        return nullptr;
    }
    return std::make_unique<TransportHttpClient>(std::move(transport));
}

bool httpClientAvailable() noexcept { return httpTransport() != nullptr; }

}  // namespace xpcog
