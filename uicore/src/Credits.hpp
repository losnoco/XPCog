// What XPCog is built out of, for About to credit.
//
// One table below the interface, because a licence list has to be right rather
// than convenient: the wx and GTK dialogs each kept their own once, and the GTK
// one shipped 2.0.0 with none at all. Kept by hand rather than generated -- a
// library dropped from the build should be removed from here deliberately, not
// vanish silently, and a library added should be credited by someone who read
// its licence.
//
// Four groups, because they answer different questions. The player's own
// components are in every build; the interface's rows are what it is drawn
// with; the decoders a given build contains depend on how it was configured
// (the Formats list says what *this* build plays); and the data rows are not
// code at all but are compiled in or shipped beside the binary, and are
// credited to whoever made them whether or not a licence was ever stated.

#pragma once

#include <span>

namespace xpcog::app {

struct Component {
    /// A proper noun, never translated.
    const char* name;
    /// The licence as a reader would recognise it -- "public domain", "zlib
    /// licence" -- or for data the rights holder. An SPDX identifier where a
    /// toolkit has a licence of its own for it (MIT, Apache-2.0, BSD-3-Clause,
    /// the GPL and LGPL "-or-later" and "-only" forms, MPL-2.0); SPDX's names for the rest, like
    /// "blessing" for SQLite's, mean nothing on screen. Never translated: it
    /// is checked against the component, not read as prose.
    const char* licence;
    /// What it does here. Marked for translation; look it up with tr().
    const char* purpose;
};

/// In every build that has a player.
[[nodiscard]] std::span<const Component> playerComponents();

/// What the interface is built on, and the desktop libraries platform/ talks
/// to on Linux.
[[nodiscard]] std::span<const Component> gpuiComponents();

/// The decoder and tag libraries, whichever of them this build contains.
[[nodiscard]] std::span<const Component> codecComponents();

/// Data compiled into the binary or shipped beside it.
[[nodiscard]] std::span<const Component> dataComponents();

}  // namespace xpcog::app
