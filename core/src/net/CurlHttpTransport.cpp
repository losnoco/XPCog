// The libcurl transport: the one built in on Windows and Linux. Compiled only
// when XPCOG_WITH_CURL is on; NullHttpTransport.cpp stands in otherwise.
//
// One easy handle per request rather than a reused one. The reuse would buy a
// kept-alive connection, and API calls arrive minutes apart while a stream holds
// its one connection for hours, so what it would actually buy is shared mutable
// state between threads for no saving.
//
// Notes on libcurl specifically:
//
//   * CURLOPT_HTTP09_ALLOWED is what makes SHOUTcast work at all. A server
//     answering "ICY 200 OK" is not speaking HTTP, and libcurl rejects the
//     response outright without it. Allowed, libcurl treats the reply as
//     HTTP/0.9 -- no headers, body from the first byte -- which is exactly the
//     shape IcyDemux's in-body header parser expects.
//
//   * No CURLOPT_LOW_SPEED_TIME. A stream that is paused stops draining, its
//     sink blocks on purpose, and libcurl would count that as a stalled
//     transfer. The streaming source checks for stalls on its reading side,
//     where "no data for ten seconds" can only mean the network.
//
//   * Cancellation is asked of the sink from the progress callback, which
//     libcurl calls about once a second even when nothing arrives, so a
//     transfer blocked on a silent server still ends promptly.
//
//   * CURLOPT_NOSIGNAL, because every caller is a worker thread, and without it
//     a DNS timeout can longjmp out of another thread's alarm handler.

#include "BuiltinHttpTransport.hpp"

#include "xpcog/core/Version.hpp"

#include <curl/curl.h>

#include <array>
#include <memory>
#include <string>

namespace xpcog::detail {
namespace {

/// libcurl wants one global init before any handle exists. Never paired with
/// curl_global_cleanup: it is not safe to call while another thread might still
/// be inside libcurl, and a process that is exiting does not need it.
void ensureCurlInitialised() {
    static const bool once = [] {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        return true;
    }();
    (void)once;
}

struct Transfer {
    IHttpResponseSink* sink    = nullptr;
    bool               stopped = false;
};

std::size_t onHeader(char* data, std::size_t size, std::size_t count, void* user) {
    auto*             transfer = static_cast<Transfer*>(user);
    const std::size_t bytes    = size * count;

    std::string_view line{data, bytes};
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (!transfer->sink->header(line)) {
        transfer->stopped = true;
        return 0;
    }
    return bytes;
}

std::size_t onBody(char* data, std::size_t size, std::size_t count, void* user) {
    auto*             transfer = static_cast<Transfer*>(user);
    const std::size_t bytes    = size * count;
    // Returning short is how libcurl is told to stop.
    if (!transfer->sink->body({reinterpret_cast<const std::byte*>(data), bytes})) {
        transfer->stopped = true;
        return 0;
    }
    return bytes;
}

int onProgress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* transfer = static_cast<Transfer*>(user);
    if (transfer->sink->cancelled()) {
        transfer->stopped = true;
        return 1;
    }
    return 0;
}

class CurlHttpTransport final : public IHttpTransport {
public:
    HttpResult perform(const HttpRequest& request, IHttpResponseSink& sink) override {
        HttpResult result;

        std::unique_ptr<CURL, void (*)(CURL*)> handle(curl_easy_init(), [](CURL* h) {
            if (h != nullptr) {
                curl_easy_cleanup(h);
            }
        });
        if (!handle) {
            result.error = "could not initialise libcurl";
            return result;
        }
        CURL* h = handle.get();

        Transfer                          transfer{&sink};
        std::array<char, CURL_ERROR_SIZE> errorBuffer{};

        std::unique_ptr<curl_slist, void (*)(curl_slist*)> headers(nullptr,
                                                                    &curl_slist_free_all);
        for (const auto& [name, value] : request.headers) {
            headers.reset(curl_slist_append(headers.release(), (name + ": " + value).c_str()));
        }
        if (headers) {
            curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers.get());
        }

        curl_easy_setopt(h, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(h, CURLOPT_MAXREDIRS, static_cast<long>(request.maxRedirects));
        if (request.httpsRedirectsOnly) {
            curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        }
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT,
                         static_cast<long>(request.connectTimeoutSeconds));
        if (request.timeoutSeconds > 0) {
            curl_easy_setopt(h, CURLOPT_TIMEOUT, static_cast<long>(request.timeoutSeconds));
        }
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_HTTP09_ALLOWED, 1L);
        // libcurl copies the string, so the temporary is fine.
        curl_easy_setopt(h, CURLOPT_USERAGENT, std::string{userAgent()}.c_str());
        curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errorBuffer.data());

        curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &onHeader);
        curl_easy_setopt(h, CURLOPT_HEADERDATA, &transfer);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &onBody);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, &onProgress);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, &transfer);

        if (request.method == "POST") {
            curl_easy_setopt(h, CURLOPT_POST, 1L);
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, request.body.c_str());
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body.size()));
        }

        const CURLcode code = curl_easy_perform(h);
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &result.status);
        result.completed = (code == CURLE_OK);
        if (!result.completed && !transfer.stopped) {
            result.error = (errorBuffer[0] != '\0') ? errorBuffer.data()
                                                    : curl_easy_strerror(code);
        }
        return result;
    }
};

}  // namespace

std::shared_ptr<IHttpTransport> builtinHttpTransport() {
    static const std::shared_ptr<IHttpTransport> transport = [] {
        ensureCurlInitialised();
        return std::make_shared<CurlHttpTransport>();
    }();
    return transport;
}

}  // namespace xpcog::detail
