#pragma once

// What the other native files reach the bridge's engine through: the session,
// its settings and the main thread. All of it from the main thread only, the
// one Kotlin calls in on, except postToMain(), which is for any thread.

#include <functional>

namespace xpcog {
class Settings;
namespace app {
class Session;
}
}  // namespace xpcog

namespace xpcog::android {

/// Null until the engine has started.
[[nodiscard]] app::Session* bridgeSession();
[[nodiscard]] Settings*     bridgeSettings();

/// Runs `work` on the main thread, from any thread.
void postToMain(std::function<void()> work);

/// Tells Kotlin, on its next tick, that something on screen may need redrawing.
void bumpStateRevision();

}  // namespace xpcog::android
