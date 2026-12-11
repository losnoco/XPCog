#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace xpcog::platform {

/// One running player per desktop session, and a way for a second launch to
/// give the first what it was started with.
///
/// The toolkits used to do this: GApplication on Linux, the Windows App SDK's
/// AppInstance on Windows. It is here now because the interface no longer
/// comes with either, and because it has to be settled before anything else is
/// opened -- two players on one library is the thing being prevented.
///
/// Linux owns the desktop ID on the session bus and answers
/// org.freedesktop.Application, which is exactly what GApplication did: a
/// launcher that activates over D-Bus, or an older XPCog that is still
/// running, sees no difference. Windows uses a named pipe, one per session.
class SingleInstance {
public:
    /// What a later launch was started with: local paths (absolute) and URLs,
    /// as text. Empty means it was started with nothing, which still asks for
    /// the window.
    using Handler = std::function<void(std::vector<std::string>)>;

    /// Claims the instance named `id` (the desktop ID), or, when another
    /// process has it, gives that process `arguments` and says so through
    /// isPrimary(). Never null. Where the claim cannot be made at all -- no
    /// session bus -- the answer is primary: a player that starts twice is
    /// better than one that does not start.
    [[nodiscard]] static std::unique_ptr<SingleInstance> claim(
        const std::string& id, const std::vector<std::string>& arguments);

    SingleInstance()          = default;
    virtual ~SingleInstance() = default;

    SingleInstance(const SingleInstance&)            = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    /// False when another process holds the instance and has been handed the
    /// arguments; the caller's job is then to exit.
    [[nodiscard]] virtual bool isPrimary() const = 0;

    /// Who is told about later launches. Launches that arrived before a
    /// handler was set are delivered when it is. On Linux the call arrives on
    /// the thread that iterates the default main context; on Windows on a
    /// thread of its own, so the handler posts to wherever it wants to be.
    virtual void setHandler(Handler handler) = 0;
};

}  // namespace xpcog::platform
