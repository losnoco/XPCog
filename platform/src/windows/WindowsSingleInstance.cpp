#include "xpcog/platform/SingleInstance.hpp"

#include "WinString.hpp"
#include "xpcog/platform/Foreground.hpp"

#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

// A named pipe is both the lock and the channel. Creating it with
// FILE_FLAG_FIRST_PIPE_INSTANCE succeeds for exactly one process; every other
// one finds it taken, writes what it was started with, and leaves. The name
// carries the session, so two people on one machine each get their own player.
//
// This replaces the Windows App SDK's AppInstance, which did the same job for
// the WinUI player and went with it.

namespace xpcog::platform {
namespace {

std::wstring pipeName(const std::string& id) {
    DWORD session = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &session);
    return L"\\\\.\\pipe\\" + toWide(id) + L".Instance." + std::to_wstring(session);
}

/// One launch on the wire: its arguments, UTF-8, a line each. A path cannot
/// hold a newline on Windows, and a URL that does is not a URL.
std::string encode(const std::vector<std::string>& arguments) {
    std::string wire;
    for (const std::string& argument : arguments) {
        wire += argument;
        wire += '\n';
    }
    return wire;
}

std::vector<std::string> decode(const std::string& wire) {
    std::vector<std::string> arguments;
    std::size_t              start = 0;
    while (start < wire.size()) {
        std::size_t end = wire.find('\n', start);
        if (end == std::string::npos) {
            end = wire.size();
        }
        if (end > start) {
            arguments.push_back(wire.substr(start, end - start));
        }
        start = end + 1;
    }
    return arguments;
}

class WindowsSingleInstance final : public SingleInstance {
public:
    WindowsSingleInstance(const std::string& id, const std::vector<std::string>& arguments)
        : name_(pipeName(id)) {
        pipe_ = create(/*first=*/true);
        if (pipe_ != INVALID_HANDLE_VALUE) {
            server_ = std::thread([this] { serve(); });
            return;
        }
        if (::GetLastError() != ERROR_ACCESS_DENIED) {
            return;  // could not be made at all: primary, without a lock
        }
        primary_ = !handOver(arguments);
    }

    ~WindowsSingleInstance() override {
        stopping_ = true;
        if (server_.joinable()) {
            // The server sits in ConnectNamedPipe; connecting is what wakes it.
            const HANDLE wake = ::CreateFileW(name_.c_str(), GENERIC_WRITE, 0, nullptr,
                                              OPEN_EXISTING, 0, nullptr);
            if (wake != INVALID_HANDLE_VALUE) {
                ::CloseHandle(wake);
            }
            server_.join();
        }
        if (pipe_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(pipe_);
        }
    }

    bool isPrimary() const override { return primary_; }

    void setHandler(Handler handler) override {
        std::vector<std::vector<std::string>> waiting;
        Handler                               current;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            handler_ = std::move(handler);
            current  = handler_;
            if (current) {
                waiting.swap(pending_);
            }
        }
        for (std::vector<std::string>& launch : waiting) {
            current(std::move(launch));
        }
    }

private:
    HANDLE create(bool first) const {
        return ::CreateNamedPipeW(
            name_.c_str(),
            PIPE_ACCESS_INBOUND | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0,
            64 * 1024, 0, nullptr);
    }

    bool handOver(const std::vector<std::string>& arguments) const {
        // The running player is about to raise its window, and Windows lets a
        // background process do that only with the foreground one's leave.
        permitForegroundHandover();

        // Busy means the player is reading somebody else's launch; it will be
        // back in a moment.
        HANDLE pipe = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 20 && pipe == INVALID_HANDLE_VALUE; ++attempt) {
            pipe = ::CreateFileW(name_.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                if (::GetLastError() != ERROR_PIPE_BUSY || !::WaitNamedPipeW(name_.c_str(), 250)) {
                    ::Sleep(50);
                }
            }
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            return false;
        }
        const std::string wire = encode(arguments);
        DWORD             written = 0;
        const BOOL sent = wire.empty() ||
                          ::WriteFile(pipe, wire.data(), static_cast<DWORD>(wire.size()),
                                      &written, nullptr);
        ::FlushFileBuffers(pipe);
        ::CloseHandle(pipe);
        return sent != FALSE;
    }

    void serve() {
        while (!stopping_) {
            const BOOL connected =
                ::ConnectNamedPipe(pipe_, nullptr) || ::GetLastError() == ERROR_PIPE_CONNECTED;
            if (stopping_) {
                break;
            }
            if (connected) {
                std::string wire;
                char        buffer[4096];
                DWORD       read = 0;
                while (::ReadFile(pipe_, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
                    wire.append(buffer, read);
                }
                deliver(decode(wire));
            }
            ::DisconnectNamedPipe(pipe_);
        }
    }

    void deliver(std::vector<std::string> launch) {
        Handler current;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!handler_) {
                pending_.push_back(std::move(launch));
                return;
            }
            current = handler_;
        }
        current(std::move(launch));
    }

    std::wstring      name_;
    HANDLE            pipe_    = INVALID_HANDLE_VALUE;
    bool              primary_ = true;
    std::atomic<bool> stopping_{false};
    std::thread       server_;

    std::mutex                            mutex_;
    Handler                               handler_;
    std::vector<std::vector<std::string>> pending_;
};

}  // namespace

std::unique_ptr<SingleInstance> SingleInstance::claim(const std::string& id,
                                                      const std::vector<std::string>& arguments) {
    return std::make_unique<WindowsSingleInstance>(id, arguments);
}

}  // namespace xpcog::platform
