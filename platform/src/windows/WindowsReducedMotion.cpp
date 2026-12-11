#include <xpcog/platform/ReducedMotion.hpp>

#include <windows.h>

namespace xpcog::platform {

bool prefersReducedMotion() {
    // Settings > Accessibility > Visual effects > Animation effects. The same
    // switch the shell's own windows and controls obey, which is why it is
    // this one and not SPI_GETANIMATION, which is only minimise and restore.
    BOOL animations = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) == 0) {
        return false;
    }
    return animations == FALSE;
}

}  // namespace xpcog::platform
