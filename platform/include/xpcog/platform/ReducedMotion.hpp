// Whether the desktop has been asked to keep still.
//
// Every desktop has the switch and none of them calls it the same thing:
// Windows has "Animation effects" in Accessibility, GNOME "Reduce Animation",
// Plasma an animation speed whose last notch is "instant". A person turns it on
// because movement on the screen makes them ill or costs them their place, so
// an interface that animates has to ask -- and has to ask the OS, because the
// toolkit this player is drawn with does not.
//
// No handle argument: this is a property of the session, not of a window.

#pragma once

namespace xpcog::platform {

/// True where the session asks for less motion; false where it does not, where
/// it has no such switch, and where the question could not be put.
///
/// Not cached, because the answer can change while the player is running. On
/// Linux it is a few calls on the session bus, so ask when something happens --
/// a window coming forward -- and not from a paint handler.
[[nodiscard]] bool prefersReducedMotion();

}  // namespace xpcog::platform
