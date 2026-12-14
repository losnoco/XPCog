// Where the native side has no way to open a URL. On Android that is
// the Activity's job: the player opens the links it shows from Kotlin, and
// the one native caller, the Last.fm account, is not built there.
//
// Defined rather than left out because the uicore library still holds that
// caller, and the test binary links all of uicore. A file of its own, as for
// every other seam, so the choice stays in CMakeLists.txt.

#include "xpcog/platform/OpenUrl.hpp"

namespace xpcog::platform {

void openInBrowser(const std::string& /*url*/) {}

}  // namespace xpcog::platform
