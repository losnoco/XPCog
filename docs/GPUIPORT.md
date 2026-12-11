# The GPUI frontend

`docs/GTKPORT.md` is the record of the Linux player moving to GTK4, and
`docs/WINUIPORT.md` of the Windows one moving to WinUI 3. This is the record of
both being replaced by one interface, written in Rust on GPUI Kit, and of what
had to change below it for that to work.

## Why

Two native frontends meant every interface feature was written twice --
`app-gtk/` in C++ against GTK's C API, `app-winui/` in C++/WinRT -- and kept at
parity by hand. About 23,000 lines between them, for one player. The layering
that made a second and a third frontend possible (`uicore/`, `platform/`, the
rule that nothing below the application names a toolkit) is the same thing
that makes replacing both with one a matter of writing the one.

What is given up is the native look: no libadwaita, no WinUI controls, no
desktop-drawn menu bar. That is the trade, and it was made on purpose.

## What the three names mean here

- **GPUI Kit** (`gpui-kit`, pinned exactly in `app-gpui/Cargo.toml`) is the
  widget set: buttons, inputs, sliders, tabs, menus, dialogs, the settings
  pages, the theme. It bundles GPUI itself, GPUI Component and their shared
  base, and pins a pre-release GPUI snapshot of its own -- which is why the
  version is exact and an upgrade is a decision.
- **Taffy** is GPUI's layout engine. Every element here is laid out through
  GPUI's style API, which is Taffy's flexbox and grid; the painted elements
  (seek bar, meters, spectrum, oscilloscope, the SC-55 panel) take their box
  from the same pass and draw inside it. Nothing is positioned by hand.
- **AccessKit** is how GPUI talks to screen readers -- AT-SPI on Linux, UI
  Automation on Windows. Kit's components bring their own roles and names. The
  elements this crate draws itself declare theirs: the seek bar is a slider
  with a time for a value, a meter is a meter with a level in decibels, the
  playlist is a table of named rows and cells.

## Shape

```
xpcog-gpui (C++ main.cpp) ── xpcog_gpui (Rust static library: GPUI Kit)
                                 │  cxx bridge (app-gpui/src/ffi.rs)
                             xpcog-bridge (C++, no toolkit) ── xpcog-uicore ── platform / codecs / core
```

**CMake stays in charge.** The engine, the codecs and their vcpkg dependencies
are CMake's to put on a link line, so the crate is a static library that a
three-line C++ `main` links, and Corrosion (fetched at a pinned tag) is how
CMake drives cargo. `Cargo.lock` is committed and the build passes `--locked`.
The crate has no version of its own to keep in step: the player's version
reaches it at run time, through the bridge, from `Version.hpp`.

**The bridge is a facade, not a binding.** `app-gpui/bridge/Bridge.{hpp,cpp}`
is one flat C++ class over `app::Session`, declared to Rust in `src/ffi.rs`.
It names no toolkit and `cmake/CheckNoToolkit.cmake` scans it like the layers
below. Three rules shape it:

- *Everything arrives on one thread.* `Session`'s dispatcher posts a boxed
  task; the bridge hands it to Rust, which sends it down one channel that a
  single foreground GPUI task drains. Signals from `Session` go down the same
  channel as `Event` values and are re-emitted by the `Player` entity that the
  views subscribe to. A posted task is queued, never run in place.
- *Pull, do not copy.* The playlist table asks for `row_count()` and
  `cell_text(row, column)` as it draws. A fifty-thousand-row playlist is never
  mirrored into Rust.
- *The tables stay where they were.* Menus, context menus, key bindings and
  the tray menu are built from `uicore`'s command tables; translated strings
  come from `uicore`'s catalogue through `tr()`; preference lists come from
  `SettingChoices`. The interface holds no second copy of any of them.

**GLib still has to turn.** MPRIS, notifications and the status notifier are
GDBus, and assume something is iterating the default `GMainContext`. GTK did;
GPUI runs its own loop. The bridge iterates the context from a foreground
timer, and `platform/` is untouched.

## What moved into `platform/`

Things each old frontend got from its toolkit, and the new one does not:

- **Single instance and file hand-over** -- `SingleInstance.hpp`. On Linux it
  owns the desktop ID on the session bus and serves
  `org.freedesktop.Application` (what `GApplication` did); on Windows a named
  pipe, replacing the Windows App SDK's `AppInstance`. No bus, no pipe: the
  launch is the only instance.
- **The Windows tray icon** -- `WindowsTrayIcon.cpp`, `Shell_NotifyIcon`
  behind the existing `TrayIcon.hpp`, with balloon notifications.
- **A window that lasts the run** -- `AnchorWindow.hpp`. Media keys and the
  taskbar are bound to an `HWND`. GPUI cannot hide a window, only close it, so
  the main window is closed and made again for the mini player and for the
  tray; the system media controls are bound to a hidden window that is not.
  The taskbar button follows the main window through
  `TaskbarIntegration::setWindow`.

## Colours from the album art

A new setting, `themeFromAlbumArt`, off by default, on Preferences →
Appearance. `app-gpui/src/theme/`:

- The cover is decoded and shrunk to 64×64 off the interface thread, then
  reduced by median cut **in OKLab** to eight colours. The seed is the one
  with the highest chroma × √(share of the picture); a plain product would
  hand most covers to their background. Colours below a chroma floor are
  greys and are never the seed. A cover with nothing else has no seed, and
  the theme stays plain.
- Only the seed's **hue** is taken. Every accent (primary, focus ring,
  selection, sliders, progress, links, the active row) gets that hue at a
  lightness chosen for light or dark mode, then moved further if that is what
  it takes for white or near-black text on it to reach WCAG's 4.5:1. The
  window's surfaces lean toward the hue too, and are first brought a short way
  in from black or white -- neither holds a colour -- by an amount a unit test
  holds to what the theme's text can still be read on.
- A change of track fades from one set of colours to the next in OKLab over a
  quarter of a second.

With the setting off, or no cover, the theme is the desktop's light or dark
and the desktop's accent colour (`platform::accentColour()`) where it has one.

## Tests

- `xpcog-gpui --selftest` -- "the GPUI player walks its interface" in ctest.
  The real player over a rehearsal session: settings in memory, a temporary
  data directory, an output that plays to nowhere, no tray and no bus name. It
  opens files, plays, visits every pane, every Preferences page, the tag
  editor, About, the mini player and back, and fails on a wrong answer or on
  any error GPUI logs. `XPCOG_SELFTEST_HOLD=<step>` pauses it at a step for a
  screenshot.
- The same walk reads the **accessibility tree** and fails on a control with
  no name, a slider with no value, a table whose rows are not named. GPUI
  builds that tree only while an assistive technology is listening, so on
  Linux the test runs through `tests/gpui/with-accessibility.sh`: a private
  session bus with `org.a11y.Status.IsEnabled` set. Where that cannot be
  arranged the walk prints `SKIPPED` for the step rather than passing it --
  read for that line, as for any skip.
- `xpcog-gpui-tests` -- the crate's unit tests (palette, contrast, fades,
  parsing), run by `cargo test`. Linux only; `tests/CMakeLists.txt` says why.
- `xpcog-tests` and `xpcog-uicore-tests` are what they were.

## Deliberate differences from the players this replaces

- **The playlist table is this crate's own**, not Kit's `Table`, which has no
  multiple selection and no row dragging. It is a virtual list of rows with
  the header, column resizing, sorting, selection and drag-and-drop written
  on GPUI's primitives.
- **The panes can be dragged.** The file tree, Info and Lyrics, and each tool
  are panels of Kit's dock around the playlist: dragged by the title to
  another edge, beside another pane, or into a group of tabs with one. The
  arrangement is saved with the window. Neither player this replaces could do
  it, and the wxWidgets one before them could -- with panes that also floated,
  which Kit's dock does not offer. A pane closed from the View menu or its own
  button is hidden where it stands, so it comes back where it was put.
  While a screen reader is listening the panes are drawn in their starting
  places without the dock: Kit's dock reuses a panel's drawing between
  frames, and GPUI 0.3.16 leaves a reused view out of that frame's
  accessibility tree, so a docked playlist would come and go from under the
  reader. The self-test reads the tree in that mode.
- **A window is closed, not hidden.** Going to the mini player or to the tray
  closes the main window and coming back makes a new one. The playlist and
  playback are the session's and are untouched; an open dialog or a scroll
  position is not kept.
- **"Keep the mini player on top" applies the next time the mini player
  opens**, since a GPUI window's kind is fixed when it is made.
- **File pickers have no format filter.** GPUI's prompt takes none.
- **Text preferences apply as they are typed**; there is no Apply button.
- **Values in the Info pane cannot be selected** with the mouse.
- **The file tree does not watch the disk**; it reads a folder when it is
  opened.
- **The Last.fm preferences page is absent**, as `XPCOG_WITH_LASTFM` is off in
  every preset.

## Requirements this adds

- A Rust toolchain (edition 2024) wherever the player is built. `linux-headless`
  and any `XPCOG_BUILD_APP=OFF` build need none.
- Vulkan on Linux and Direct3D 11 on Windows at run time. A machine with
  neither loses the player; `xpcog-cli` still works.
- The network the first time it is built: cargo fetches the crates, against
  the committed `Cargo.lock` and with `--locked`. The AUR package and the
  Flatpak already reach the network during the build, for vcpkg, so neither
  vendors them. A packager who must build offline wants `cargo vendor`.
