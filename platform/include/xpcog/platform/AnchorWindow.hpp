#pragma once

namespace xpcog::platform {

/// A native window that exists for as long as the process does and is never
/// shown, for the integrations that must be bound to one: on Windows the
/// System Media Transport Controls take an HWND and keep it.
///
/// An interface whose own windows last the whole run can hand over one of
/// those instead. This is for one whose windows come and go -- the main window
/// closed for the mini player, or for the tray -- where anything bound to a
/// window of the interface's would be bound to a window that is gone.
///
/// An HWND on Windows, made on first call on the calling thread, which must be
/// one that runs a message loop. nullptr everywhere else: nothing there wants
/// a window.
[[nodiscard]] void* anchorWindow();

}  // namespace xpcog::platform
