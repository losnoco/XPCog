#include "xpcog/platform/EventPump.hpp"

#include <glib.h>

namespace xpcog::platform {

void pumpEvents() {
    // The default context, because that is the one GDbusMediaIntegration and
    // the rest took their connections on. Bounded: a source that re-arms itself
    // every iteration must not be able to hold the interface's thread here.
    GMainContext* context = g_main_context_default();
    for (int i = 0; i < 64 && g_main_context_iteration(context, FALSE) != FALSE; ++i) {
    }
}

}  // namespace xpcog::platform
