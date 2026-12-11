// The desktop's own event sources, for a frontend whose loop is not theirs.
//
// Everything in platform/src/linux that talks to the session bus -- MPRIS, the
// notifications, the StatusNotifierItem tray -- is GDBus, and GDBus delivers on
// the thread-default GMainContext of whoever made the connection. While the
// Linux player was GTK that context was being iterated already, because a GTK
// main loop *is* a GMainLoop on it, and none of that code had to say so.
//
// A frontend with a loop of its own has to do the iterating. This is the one
// call it makes, from the interface's thread, as often as it wants the desktop
// answered: a method call from a panel's media widget waits for the next one, so
// a few tens of milliseconds is the budget.
//
// Nothing here blocks, and where there is no such context -- Windows, whose
// integrations are driven by the window's message loop the frontend already
// runs -- it does nothing.

#pragma once

namespace xpcog::platform {

/// Dispatches whatever the desktop integration has pending, and returns. Call
/// on the interface's thread only.
void pumpEvents();

}  // namespace xpcog::platform
