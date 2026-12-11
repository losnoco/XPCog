# Porting Cog: plan, progress and decisions

This is the working document for the port. The README describes what XPCog *is*;
this describes what has been done, what is left, and why each structural choice was
made — including the ones that look arbitrary until you hit the thing they avoid.

Upstream Cog is assumed to be checked out alongside for reference. File references
like `Audio/Chain/ChunkList.m` are paths inside Cog's tree.

**Last compared against Cog at `7d752900f` (2026-11-05).** `git log 7d752900f..` in
a Cog checkout is what has happened since. Everything up to there was read; what
was taken is below under *Deliberate differences*, and most of the rest is iOS,
Quick Look, Sparkle, or macOS window fixes with nothing here to fix.

> **2.0.0 (2026-09-30): Windows and Linux only.** The macOS port was removed, and
> Linux builds the GTK4/libadwaita player in `app-gtk/` with no wx at all; wx is
> the Windows toolkit and nothing else's. Everything below about macOS -- the
> bundle, the icon, the Dock menu, MediaPlayer.framework, the spatializer, the
> triplets -- is a record of work that shipped in 1.x and no longer exists in the
> tree. So is the Cog library and settings import (`cogimport`, File → Import
> from Cog), removed in the same release: it existed for moving off a Mac. Cog's
> XML playlists still open. It is all kept for what it explains, not as a
> description of the code. `docs/GTKPORT.md` step 12 lists what went.

> **6.0.0: one interface, in Rust.** `app-gtk/` and `app-winui/` were replaced
> by `app-gpui/`, a Rust crate on GPUI Kit that is the player on both
> platforms, over a C++ bridge onto the same `app::Session`. Wherever this
> document says what "the GTK player" or "the WinUI player" does, read it as
> how the behaviour came to be; `docs/GPUIPORT.md` records the move and what it
> deliberately does differently. Nothing below the interface changed for it.

---

## What the survey established

| Layer | Live LOC | Verdict |
|---|---|---|
| `Audio/` first-party | 16.1k Obj-C | Rewrite in C++ — all vDSP / Mach / ASBD |
| `Audio/ThirdParty/` | 6.7k C/C++ | Ports nearly as-is |
| UI / app layer | ~17.4k (a further ~5.5k on disk is **dead**, in no `.pbxproj`) | Full rewrite |
| XIBs | 5.7k lines XML, 190 bindings, 165 IBOutlets, 225 IBActions | Hand-rewrite |
| `Plugins/` vendored | ~2.3M | Ships as-is; needs CMake builds |

Three findings shape the whole plan:

1. **`Audio/Plugin.h` is the key asset.** A narrow six-protocol contract that maps
   ~1:1 onto C++ abstract base classes. Preserving it is what makes decoder
   migration incremental rather than a rewrite per format.
2. **`ChunkList` is secretly the format-conversion engine**, not just a FIFO — 1,113
   lines doing DSD→PCM, DoP packing, integer→float, endian swap and HDCD. "Port the
   buffer class" is much bigger than it sounds.
3. **Apple lock-in is concentrated, not diffuse.** Output is 2 files; only
   `CoreAudioDecoder.m` (479 lines), MIDI's `AUPlayer.mm` (~900) and dead QuickTime
   code are hard plugin locks.

`SandboxBroker` (559 lines), `urlBookmark` and the `SandboxToken` entity exist solely
for the Mac App Store sandbox. They are **excised deliberately**, not translated —
but behind a no-op `IFileAccess` seam so the call sites survive.

---

## Structural decisions

### The Qt-free rule enforces itself

`xpcog-core` never links Qt. This is not a style preference: the scanner, library,
playlist model and engine all have to work without a `QCoreApplication` so the CLI
and the tests can exercise them headlessly in CI on all three platforms.

The rule is enforced structurally rather than by review — `xpcog-cli` links no Qt at
all, so a `QtCore` leak breaks that target immediately. `cmake/CheckNoQt.cmake`
reports it earlier with a clearer message. (The CLI is temporary; see the
verification section for what has to take over that job when it goes.)

**Consequence worth knowing:** core cannot use `emit`, `slots`, `signals` or
`foreach` as identifiers. They are Qt macros, and although core does not include Qt,
the *application* includes both. `xpcog::Signal::publish()` is named that way for
exactly this reason.

### Codecs register at compile time

The obvious `static Registrar<FlacDecoder> reg_;` per codec **silently does not
work** with static libraries: the linker only pulls an archive member that resolves
an undefined symbol, so the object file is never extracted and the codec vanishes at
runtime. `--whole-archive` / `-force_load` / `/WHOLEARCHIVE:` are per-linker, bloat
the binary, and fight `-dead_strip` and LTO.

Instead `xpcog_add_codec(NAME flac REGISTER xpcog_register_flac …)` appends to a
CMake global property, and `codecs/CMakeLists.txt` generates a `RegisterAll.cpp` that
calls every registrar in order. Deterministic, breakpointable, no linker flags,
`-DXPCOG_WITH_X=OFF` for free, and single-codec registries in tests. It scales
identically at 8 codecs and at 35.

### Persistence is SQLite in core, not QtSql

Cog has precedent: `Utils/SQLiteStore.m` is 2,247 lines of hand-rolled sqlite3. Core
takes the database path by injection; `xpcog-platform` supplies the per-OS location.

**No `metadataBlob`.** Cog stores an `NSKeyedArchiver` transformable and materialises
`spam`/`indexedSpam` derived properties purely to build a search haystack. A child
table `(entry_id, key, ordinal, value)` round-trips `MetadataMap` losslessly and
makes search an indexable SQL query instead of "deserialise 50k blobs per keystroke".

Dropped columns: `urlBookmark` and the `SandboxToken` entity (sandbox-only);
`deLeted`/`removed` (soft-delete flags deferring Core Data deletion — SQLite just
`DELETE`s); `spotlightLength`/`spotlightTrack`; `queued` (derived from
`queue_position >= 0`); `dbIndex`/`entryId` merged.

**Performance note:** preparing SQL statements per row is what a straightforward
implementation does and it costs more than the inserts. 50k entries went from 3.9 s
to well under a second purely by hoisting them out of the loop (`EntryWriter`).

### Settings are generated from one file

`core/settings/settings.def` is the single source of truth, harvested from Cog's 8
`registerDefaults:` sites plus a grep of the 69 files that read defaults. **The key
strings are identical to Cog's** so an existing plist imports verbatim.

Core reads settings by injection, not a global. Slightly more plumbing; it is exactly
what makes core unit-testable with per-test settings.

### Real-time safety is stricter than Cog

Cog's callback (`Audio/Output/OutputCoreAudio.m:877`) takes an `NSLock` and enters an
`@autoreleasepool` on the real-time thread. XPCog's does `ring.read()`, a per-frame
multiply by the volume and the transport-fade gain, and a tail `memset`. No lock, no
allocation, no `std::function`, no logging. A feeder thread does the decoding.

The fade gain is the one thing that has been added to that list since, and only
because pause and stop cannot be faded anywhere else: the audio they fade is already
queued for the device (see M4 below). It is a bounded per-frame ramp toward an atomic
target, so the properties above still hold.

Both the volume and that ramp live in `TransportGain`, and that class exists because
they used to be written out twice — once in the device callback and once in
`OfflineOutput` — where the two copies disagreed. The device's skipped its multiply
whenever the ramp had *settled*, which is correct at unity and silent-turned-loud at
zero: a faded pause left level and target both at zero, so the next buffer went out
untouched, at full volume, and only started fading once `rampGain` made the two
differ again. The offline copy had the condition right, which is why no test could
reach the bug — the only implementation a test could see was the correct one.

Two lessons, both cheap to state and expensive to relearn. A real-time routine
duplicated for a test double is not a test double, it is a second implementation; and
an early-out on "nothing has changed" is not the same predicate as "nothing needs
doing". `TransportGain` is header-only for the inlining and has its own tests,
including one that pins the exact case that broke.

Cog's `BUFFER_SIZE = 1 MiB` and `CHUNK_SIZE = 16 KiB` are tuned values and are kept
— but M4 split where the buffering sits. `BUFFER_SIZE` is now the *pre*-DSP ring
inside the engine, which is where the depth belongs; the ring between the DSP chain
and the device is deliberately shallow (`1 << 14`, ~186 ms), because that number is
the latency of every DSP change. See the `AudioEngine` class comment.

### The macOS icon is a layered source, not a bitmap

`app/icons/xpcog.icon` is an Icon Composer package — `icon.json` and three SVGs,
16 KB in total — and it is the same file Cog ships as `Play.icon`. It is the
*source* the PNG masters in that directory are rendered from, so adopting it is
not a change of artwork; it is the difference between handing macOS the layers
and handing it a photograph of them.

What the layers buy is everything the system composes at draw time: the
rounded-rect container at the proportions Apple actually uses, the specular
highlight, and the dark and tinted appearances. A `.icns` cannot express any of
it — it is one light-mode bitmap per size, and the container has to be painted
into the artwork by hand. The committed `xpcog.icns` shows what that costs: its
gear overruns the tile and the tile fills the canvas edge to edge, where the
system's container insets it.

`actool` compiles the package at build time into `Assets.car`, a `.icns`
rendered from the same source, and two `Info.plist` keys. Three consequences
worth stating, because each one is a way to get this wrong:

- **Both keys are required, and they are not alternatives.** `CFBundleIconName`
  finds the catalog entry on macOS 26 and later; `CFBundleIconFile` is what
  everything older reads. A bundle carrying only the first is blank on macOS 13.
- **`actool` ships in Xcode, not the Command Line Tools**, and is not on `PATH`
  even when present — hence `xcrun -f actool` rather than `find_program`. It also
  has to be **Xcode 26 or newer**, since that is when Icon Composer arrived and
  an older `actool` does not know what a `.icon` is; its version is read and
  checked rather than assumed. Failing either test the build falls back to the
  committed `.icns`, which is a degraded path and is reported as one. CI runs on
  `macos-26` for this reason — an older image would still go green while shipping
  the fallback, which is the failure worth avoiding. That move cost a Qt bump on
  that job alone: Qt 6.8's `QtGui` carries `-framework AGL`, Apple removed AGL
  from the macOS 26 SDK, and the link fails outright. macOS builds against
  `6.11.*`; Linux and Windows stay on `6.8.*`, because they are what stands
  behind the "Qt 6.5+" claim in the README.
- **Qt has to be stopped from writing the `Info.plist`.** It picks its own
  template only when `MACOSX_BUNDLE_INFO_PLIST` is unset, so `app/Info.plist.in`
  is Qt's file plus the one key, and wants re-checking on a Qt upgrade. Two
  substitution passes run over it in order — Qt's `@FOO@` first, CMake's
  `${FOO}` second — which is what lets the icon-name entry be *absent* rather
  than empty on the fallback path.

`make-icons.py` keeps its job. The PNG set, the Windows `.ico` and the fallback
`.icns` all still come from it; the `.icon` displaces it only for the macOS
bundle.

---

## Progress

### Done

- **M0** — CMake + vcpkg + Ninja, compile-time codec registration, Qt-free core.
- **M1a** — Value types (`Url`, `AudioFormat`, `AudioChunk`, `MetadataMap`,
  `TrackProperties`), `FileSource`, `FlacDecoder`, miniaudio output behind
  `IAudioOutput` with a lock-free SPSC ring and feeder thread from day one. FLAC
  decode is byte-exact against `flac -d`.

  **miniaudio is a stopgap**, and this is the first place it is written down.
  Native backends — WASAPI and CoreAudio, as Cog uses `OutputCoreAudio.m`
  directly — replace it; `IAudioOutput` is the seam that makes that a swap
  rather than a rewrite. So a miniaudio limitation belongs behind that
  interface and never in the engine: `supportsSampleRate()` exists because
  miniaudio tops out at 384,000 Hz (miniaudio.h:126) and a native backend
  driving a DoP-capable DAC will not. DSD found this the hard way — see the DSD
  note under "Then".
- **M1b** — `AudioEngine` with gapless handoff, verified sample-exact against
  separately-decoded references. Decoders: FLAC, Vorbis, Opus, MP3 (minimp3), WavPack,
  FFmpeg (AAC/ALAC/WMA/AC3/…). Containers: M3U, PLS, cue sheets.
- **M1c** — ReplayGain, `Settings`, `AudioConverter` with soxr (a track at a
  different sample rate joins gaplessly), HDCD gated to Red Book format and verified
  bit-transparent on material carrying no codes.
- **M2** — `xpcog::Playlist` (canonical order, shuffle/repeat/queue, stable ids),
  SQLite `Library`, `Scanner`, `PluginCache`, TagLib tag reading, and playlist files:
  M3U, PLS, XSPF and Cog's own XML — which is an Apple property list, so core carries
  a small plist reader and writer.
- **M3** — The Qt application. `ActionRegistry` + declarative menu table,
  `MainWindow`, playlist model/proxy with drag-and-drop, `PlaybackController`
  bridging the engine's feeder thread to Qt signals, transport with a
  click-to-position seek bar, `PreferencesDialog`, `FileTree`, `QSettingsStore`,
  About dialogs, playlist export, undo for every playlist edit, folder scans on a
  worker thread, macOS media keys and Now Playing, and a `deploy`
  target producing a signed self-contained bundle.

### M4 — the DSP chain (complete)

**Done:** `DSPNode` and the equaliser, wired into the engine behind a two-stage
buffer.

Buffering deserves its own note, because getting it wrong was not obvious. The
chain first went in *behind* the ring, which is the arrangement that reads as
correct -- decode, convert, filter, hand to the device. But the ring is Cog's
BUFFER_SIZE, about three seconds, and its whole job is to absorb a feeder-thread
hiccup. Filtering ahead of three seconds of already-filtered audio means every
DSP change is inaudible for three seconds: moving an equaliser slider appeared to
do nothing for five, and it was reported as a bug rather than noticed here.

So the depth moved ahead of the chain and only a shallow ring follows it:

```
decoder -> converter -> preRing (deep, ~3 s) -> chain -> ring (~186 ms) -> device
```

Which is what Cog's per-node thread and `ChunkList` were for all along. The
threading dismissed above as following from Cog's engine shape is *also* what
keeps its DSP responsive, and replacing it with synchronous stages behind one deep
buffer quietly traded that away. The fix keeps synchronous stages -- one pump
thread for the whole chain rather than one per stage -- and measures 0.4 s from
slider to speaker, guarded by a test so re-deepening that ring cannot silently
undo it.

A side benefit: the chain now runs in exactly one place, so the four-call-sites
hazard below is gone -- no future path into the ring can forget to apply it.

`DSPNode` is deliberately not Cog's. Cog's is a threaded node — a thread, a
`ChunkList`, two semaphores and a recursive lock each, chained as
producer/consumer handoffs — which follows from an engine where every stage
between decoder and output is such a node. XPCog has one feeder thread writing
into a lock-free ring, so that shape would add a thread and a lock per stage to a
pipeline that already has the concurrency it needs. A node here is a synchronous
in-place transform and the chain is a sequence, which also makes each stage
testable by calling `process()` on a buffer.

The equaliser keeps Cog's filter exactly (31 AUGraphicEQ centres, Q 1.4, RBJ
peaking normalised by `a0`, Nyquist bands as identity sections so indices are
stable across sample rates) and Cog's settings keys, so a Cog plist carries a
user's curve across. It differs in two documented ways: double state where
`vDSP_biquadm` keeps single, and flat is *skipped* rather than run, which makes
0 dB bit-transparent by construction.

Cost, measured rather than assumed: all 31 bands on stereo 44.1 kHz is **0.31% of
one core**, 322× realtime, 35 ns/sample. The first stage with a real per-sample
cost on the feeder thread, and comfortably free.

**Presets** are `core/.../EqualizerPresets.hpp`, a port of the half of
`EqualizerWindowController.m` that is not the window. XPCog ships Cog's own
`Cog.q1.json` unchanged, so a library curated on either player reads on the
other. The thing to know before touching any of it: a preset stores **ten**
points, not 31, and the 31 bands are interpolated from them -- linearly between
the stored points, and by continuing the outermost segment for the four centres
(20, 25, 31.5 and 20000 Hz) that fall outside them.

Two divergences and one finding:

- The document's members are looked up by name. Cog requires exactly two, in
  order, and rejects the file otherwise; matching that could only reject files
  Cog's own format allows.
- `altGenres` actually works. Cog's alias loop indexes the value array with the
  preset's index rather than the entry's
  (`EqualizerWindowController.m:200`), so an alias list reads the wrong element
  or runs off the end. No preset in the shipped library declares aliases, which
  is why nobody has hit it.
- **Cog's 1.05 extrapolation step is inert.** The synthetic points are generated
  along the line through the two outermost stored points, so the scale cancels
  in the interpolation that follows: all four extrapolated centres land inside
  the first synthetic interval, and every one of them is the outermost segment
  continued straight. `1.05` could be any positive number. The code keeps Cog's
  form because the cancellation stops holding if a centre ever falls past the
  first synthetic point, and `test_eqpresets.cpp` checks the closed form rather
  than replaying the loop -- which is what makes that claim checkable.

Genre tracking (`GraphicEQtrackgenre`) is Cog's, from `-didBeginStream:`, and is
off by default there and here. Worth stating plainly because the name
undersells it: an untagged track matches nothing, Cog's fallback for matching
nothing is Flat, so turning it on rewrites the curve at **every** track
boundary rather than only when it has something to say.

XPCog does not re-apply the selected preset at startup the way
`equalizerLoadPreset()` does. The 32 band settings already hold what the preset
produced, so re-deriving them could only differ if the library file had changed
underneath -- and keeping the curve the listener has been hearing is the better
answer to that.

**Also done:** the fader, which is what finally implements `enableFading` -- the
setting existed in `settings.def` and was read by nothing. A linear 200 ms ramp,
Cog's `fadeTimeMS` and Cog's shape (`vDSP_vrampmuladd` is linear too).

It hangs off `reset()` rather than having a transport API of its own: reset()
already means "the signal does not flow across this point", which is exactly when
a fade in is wanted, so no engine plumbing can introduce a discontinuity without
the fade following it.

**Where each fade lives is the thing to understand**, because they are not all in
the same place and cannot be.

A *seek* fade belongs in the chain: the seek discards the queue, so a crossfade
produced upstream is heard at once. *Pause* and *stop* are the opposite — the audio
they fade is already queued for the device, so fading it upstream would only take
effect after that queue drained, by which time the transport has stopped. Those
two therefore ramp at the output, next to the volume multiply that was already
there (`IAudioOutput::rampGain`). Getting this wrong is not subtle in use: pause
and stop simply cut, which is how they shipped until it was reported.

Pause also has to stay responsive. The fade must be *played* to be heard, so
`pause()` marks its intent and returns — the status flips immediately, the feeder
stops the device once the ramp has run. `stop()` does wait, briefly and with a
deadline, since it already blocks to join two threads.

Fading out across a seek is the interesting half, because the audio to fade out
has already been discarded by the time the chain sees anything new.
Cog retains it in a `FadedBuffer`; the same idea works here because the fader is
last in the chain, so everything it emits goes straight to the shallow ring and a
rolling copy of its last 200 ms *is* the audio a flush is about to drop.

Which *part* of that copy to use turned out to matter more than the copy itself.
The history spans `[lastEmitted - 200 ms, lastEmitted]`, but only its newest frames
are still queued; starting the tail at the oldest frame replays the difference, and
a replayed ~14 ms is a stutter, not a fade. It was dismissed here as inaudible and
then reported as "doesn't sound clean". The feeder now passes the exact discarded
frame count (`noteDiscardedFrames`, read before the flush, which is the last moment
it exists), the tail is taken from the newest end, and the ramp spans the tail so
both sides finish together.

The curve also departs from Cog's linear ramp. A seek lands on unrelated audio, so
the two sides are uncorrelated and their *powers* add: linear complements of 0.5
leave half the power, a 3 dB dip through the middle of every seek. Sine and cosine
legs hold the sum of squares at one. The cost, recorded rather than hidden, is that
identical audio either side — a very short seek — now swells up to 3 dB instead of
holding flat.

The cost is one property the fader used to have: to keep its history fed it must
see every block, so `active()` stays true whenever fading is enabled instead of
going false once a ramp lands. `process()` still leaves the samples untouched when
there is nothing to apply, so the output is bit-identical — what it no longer does
is let the chain skip the stage.

**And the downmix matrix**, which is *not* a `DSPNode` — a departure worth
recording. Cog's nodes pass `AudioChunk`s carrying their own format, so one can
change the channel count; a `DSPNode` here transforms a buffer in place at a fixed
format, and downmix changes the frame size by definition. So it lives where
channel geometry already changes, in `AudioConverter`, replacing the `fitChannels`
placeholder whose own comment had expected a `DSPDownmixNode`. The ratios are
Cog's constant for constant, including the ones that are magic numbers there too.

One thing that came out of testing it: **Cog's matrix has no headroom guarantee.**
Six correlated channels at full scale sum to 1.968 per side, not something ≤ 1.
The test was written asserting the opposite and failed, which is the more useful
outcome — it is recorded rather than corrected, because quietly rescaling would
make XPCog disagree with Cog on every surround file. Anything downstream assuming
samples sit in [-1, 1] should know a 5.1 source can hand it nearly double.

**Upmixing** is routing rather than a matrix: each input channel goes to the
output slot carrying the same flag, silence where there is no source. Cog's
`upmix()` is a ladder of per-layout cases, but every non-mono branch reduces to
that routing plus one real rule — splitting a back centre into the back pair when
the target has no BC slot — so the port keeps the rules and drops the ladder. It
also replaces the positional copy `fitChannels` used to do, which sent a quad
file's back pair to a 5.1 device's centre and subwoofer.

Two Cog bugs fixed rather than reproduced along the way:

- Cog's 6.1 upmix reads the side pair at interleave indexes 4–5 and back centre
  at 6, but 6.1 in flag order is FL FR FC LFE **BC SL SR** — back centre is bit 8,
  the sides bits 9–10, in Cog's own `AudioChunk.h`. So upmixing 6.1 rotates three
  channels: back centre plays from a side speaker. Routing by flag cannot express
  the mistake.
- The root of that is `channelIndexFromConfig`, which in Cog returns the index a
  flag *would* occupy even when the config lacks the channel — asking a 7.1 layout
  for its back centre answers 6, not "absent". XPCog's now returns `~0` as its
  own comment always claimed, with a test pinning it, because the upmix branches
  on exactly that.

**The time-stretchers are ported after all — as a third stage shape, not a
widened `DSPNode`.** This paragraph used to record the opposite decision, and
the reasoning it gave still holds: a time-stretcher returns a different number
of frames than it was given, so it can never be a `DSPNode`, and widening that
contract was rightly refused. What changed is where the stage went instead.
`TimeStretch` sits between the deep ring and the chain — where Cog's two
stretch nodes sit, and for Cog's reason: behind the deep ring a tempo slider
acts three seconds late, and it cannot join FreeSurround in the converter for
the same reason. It is called only by `dspLoop()`, with the converter's
append-to-a-vector semantics, so the chain contract, the feeder's read/write
sizes and the in-place assumption are all untouched.

Three engines behind one seam: Rubber Band R2 and R3 with Cog's full option
vocabulary (`DSPRubberbandNode.m`, ported option for option including the
mustRestart mask and the count-in trim), Signalsmith Stretch
(`DSPSignalsmithStretchNode.mm`, including the output-seek priming), and a
varispeed engine Cog does not have — a soxr variable-rate resampler, pitch and
tempo one knob, for when the turntable behaviour is all that is wanted at a
fraction of the cost. Rubber Band arrives as a substitutable vcpkg default
feature (floor 3.3, for `rubberband_get_process_size_limit`); Signalsmith is
vendored from Cog's tree, header-only, in `vendor/signalsmith`.

The part Cog solves with chunk metadata is solved here with one structure:
every chunk in Cog carries a `streamTimestamp` and `streamTimeRatio`, and there
is no chunk downstream of this engine's converter. So `AudioEngine` keeps a
piecewise-linear **stretch map** from device output frames to source frames,
appended by the DSP thread as it stretches and read wherever played frames meet
recorded ones — seam publication, the position clock, a device switch's resume
point. Empty map means identity, which is the whole life of a player that never
touches the sliders. End of stream needs one more handshake
(`stretchDrainRequested_`): the last fraction of a second lives inside the
stretcher, which only the DSP thread may flush, and the feeder's played-out
wait counts it as a fourth holder of audio.

MPRIS still reports a fixed `Rate` of 1: the stretch is a DSP setting here, not
a transport rate, which is also how Cog treats it.

**FreeSurround is still outstanding, and both of its blocks are now cleared.** It
is not a time-stretcher — it is a matrix surround decoder, stereo to 5.1 — so the
paragraph above does not cover it. The golden capture from Cog is taken and
committed, which was the part that needed a Mac. The second block dissolved on
inspection rather than being solved: **it goes in `AudioConverter`, and `DSPNode`
is not widened.**

That reverses what this document used to say, so it is worth being explicit about
why. The rule already existed and was written down twice — in `Downmix.hpp` and
again at the call site in `AudioConverter.cpp` — that a stage changing the channel
count belongs "where channel geometry is already changing" rather than being
forced into a contract that cannot express it. FreeSurround is an upmixer; it is
precisely what that rule was written for. The note here predated the decision and
was never reconciled with it.

The converter turns out to absorb all three ways FreeSurround breaks the node
contract, because soxr forced it to first: `fitChannels()` already changes the
channel count, `process()` already appends to a vector so output frames need not
match input frames, and `drain()`/`reset()` already exist for a delay line — which
is exactly what a half-block latency needs. Widening `DSPNode` would instead have
meant changing the feeder loop, where the read size, the write size and the
in-place assumption are load-bearing and the memory-ordering commentary is
densest, for a feature that does not require it.

The cost of the decision, recorded so it is not a surprise later: the converter
grows an internal ordering. FreeSurround must see stereo at the device rate, so
it sits after resampling and before channel fitting, and if HRTF arrives in M6 it
must sit after the upmix. If that becomes unmanageable the answer is to split the
converter into an explicit pipeline — a refactor with tests already around it —
not to move channel changes into the chain.

**Still to do:** the reduction from one multichannel layout to a smaller one (7.1
into quad), which still uses the positional copy. Cog runs every reduction
through its stereo matrix, which would throw away a real quad device's back
speakers.

*Verify:* the equaliser showed that one test is not enough, because each
plausible test is blind to something. Three were needed, and the second and third
gaps only became visible once the previous test passed:

- Cascade magnitude measured off a sine against its transfer function evaluated
  in the complex plane. Catches a transposed-form slip — but takes its
  expectation from `coefficients()`, so it cannot see a wrong *formula*.
- Each band's peak against the definition of a peaking EQ. Checks the formula
  against the maths rather than a re-derivation of itself — but peak gain is
  independent of Q.
- Q recovered from the half-gain bandwidth, the only parameter the other two are
  blind to.

Plus one at engine level, because there are four places that fill the converted
buffer — the prebuffer, the normal path and two drains — and a chain wired into
three of them passes every kernel test while dropping audio past the filter at a
seam. Deleting the prebuffer call moves the measured gain by 6%, which that test
catches.

**The FreeSurround reference is captured.** `tests/golden/fsurround-5point1.f32`
is 8 blocks of 4096 frames of Cog's own decoder output, at Cog's shipping
parameters, in FreeSurround's own channel order; `tools/fsurround-golden/`
holds the generator and the note on what it does not cover. This was the half
that needed a Mac, and it is the only verification this kernel gets: drift from
removing vDSP is silent, and unlike the equaliser there is no closed-form
response to check against.

Two properties of the capture are load-bearing rather than incidental. The input
is generated from an LCG using only power-of-two coefficients, so it reproduces
bit-for-bit on the Windows and Linux machines that will compare against it — an
input that merely *nearly* reproduced would be indistinguishable from the port
being wrong. And each block carries one stereo relationship (mono, uncorrelated,
anti-phase, panned), so a failure names the steering regime that broke rather
than just a sample index. The manifest's RMS table is the human-readable version:
centre loud and rears exactly zero on the mono blocks, rears loud on the
anti-phase ones.

**The transform it needs is written.** `RealFft` is a double-precision
real-input FFT with an inverse, built on the existing `Fft` at half the length —
the standard pack-N-reals-as-N/2-complex arrangement, which is what vDSP's `zrop`
does too. `Fft` gained a double instantiation and an inverse to carry it; the
butterflies, the table and the bit-reversal are shared, and the only difference
between the two directions is the sign of the twiddle's imaginary part.

Two conventions are deliberate. Bins come back as 0..N/2 **unpacked**, with DC
and Nyquist as ordinary entries, rather than vDSP's packed layout that hides
Nyquist in DC's imaginary slot — the packed form saves one complex value and
costs a reader the one thing they are least likely to know. And both directions
are unnormalised, so `inverse(forward(x)) == N*x`, because FreeSurround's window
is `sqrt(hann(k)/N)` applied on both analysis and synthesis and that is where its
1/N already lives.

What is *not* reproduced is vDSP's factor-of-two scaling convention for real
transforms, which Cog's kernel silently depends on. Folding it in here would put
a mystery constant inside a transform that otherwise matches its own definition;
it belongs in the kernel, named, where the golden capture pins it.

Tested against a direct DFT at five sizes, plus DC and Nyquist against the
signal's sum and alternating sum, plus the round trip. The round trip is not
allowed to be the only check: a forward and an inverse wrong in mirror-image ways
round-trip perfectly, and the untangling twiddle's sign is shared between them.
Both failure modes were confirmed by sabotage — writing the mirror bin as
`conj(X[k])`, which is the natural guess and is wrong, fails the DFT comparison;
flipping only the inverse's twiddle fails only the round trip.

**The kernel is ported and matches.** `core/src/audio/FreeSurround.cpp` is the
decoder rewritten against `RealFft`; `vendor/fsurround/` carries the 21×21 gain
tables verbatim, which is the split between what was copied and what was
rewritten. Against the golden capture the worst sample differs by **4.8e-7**
across all eight blocks, against peaks near 2.6 — two ULP of float32, which is
as closely as single precision can express agreement.

Three things that had to be got right, none of which were guesses:

- **vDSP's forward real transform returns twice the mathematical DFT**, and Cog's
  kernel never divides it out. Measured against the fixture rather than read out
  of Apple's documentation — every block agreed on the same factor to nine
  significant figures. That constancy is itself the evidence that nothing else
  differed: a structural error does not come out as one number. It is applied to
  the two channel amplitudes rather than to their total, because the
  `ampL + ampR < epsilon` test compares against it too.
- **The float-returning helpers are reproduced, not corrected.** Upstream's
  `sqr`, `min`, `max`, `clamp` and `sign` all return `float` from `double`
  arguments, so `amplitude()` rounds each squared component to single precision
  *before* adding them, on every bin of every block. They are written here as an
  explicit narrow-and-widen, which keeps the rounding exact and keeps
  `-Wdouble-promotion` meaningful.
- **`pi` is a float upstream**, so the window function is evaluated in single
  precision all the way through `cosf`. Computing it in double gives a
  different window, and the window multiplies every sample twice.

**Wired in, and M4 is complete.** `EnableFSurround` is Cog's key and Cog's
default (off). Reading it is the engine's job and happens once, where the device
format is decided, because turning the upmix on is what makes the device six
channels wide and that cannot change mid-stream without a gap.

Inside the converter the upmixer sits at the end, after gain — Cog's order, and
it matters: the decoder's steering is not scale-invariant, since the test
deciding whether a bin has a decodable position at all compares an absolute
amplitude against an epsilon. Everything before it runs in stereo, so channel
fitting reduces to two and the resampler is created for two channels rather than
six.

Three details that are easy to get wrong and are each pinned by a test:

- **Channel order.** FreeSurround emits FL, FC, FR, BL, BR, LFE; XPCog
  interleaves by channel-flag order, which for 5.1 is FL, FR, FC, LFE, BL, BR.
  Assuming the two agree is a plausible mistake that produces a plausible
  result — perfectly correlated input comes out loud in the *right* speaker
  instead of the centre — so the test feeds exactly that and checks where the
  energy landed.
- **Frame count.** The decoder holds back half a block and the converter buffers
  up to a whole one. The leading half block of priming is discarded rather than
  reported as latency, so the stream stays aligned with the clock instead of
  starting 46 ms late, and `drain()` gives the tail back. In and out are equal.
- **Refusing to half-apply.** Asking for the upmix at any width other than six
  leaves it off rather than interleaving six channels into a narrower stream.

Two limitations, recorded rather than discovered later. A later track that is
already multichannel is fitted to stereo and upmixed again rather than passed
through, which is lossy — the price of not reconfiguring the device mid-album.
And the upmix is only offered when the *first* track is stereo, because widening
something that already has a surround field is not what the control means.

LPC extrapolation is already vendored but deliberately not built: the converter keeps
soxr's delay line continuous, so chunk edges already are. It earns its place at the
first block after a seek, which is M4's work.

### M5 — the platform's idea of a player (complete)

**Done:**

- **Windows SMTC** (C++/WinRT), and with it all three media integrations:
  MediaPlayer.framework on macOS, SMTC on Windows, MPRIS on Linux. The interface
  is the union of what they can do, and MPRIS is much the widest of the three —
  it is a general remote-control protocol, so it asks to raise the window, quit
  the application, set the volume and open a URL, none of which the other two can
  express. Those arrive as ordinary signals and the other two simply never emit
  them.
- **MPRIS** is the one integration written from a specification rather than
  translated from Objective-C, because Cog has nothing to port here. That removes
  the usual check — "does it do what Cog does" — so the reasoning is at the call
  site instead, particularly the four parts of the spec that are silent when got
  wrong: properties never announce themselves, times are microseconds, trackid is
  an object path, and `Position` must *not* be announced.
- **The presence outside the window**, which is deliberately two different objects.
  Windows and Linux get a `QSystemTrayIcon`; macOS gets the Dock menu, through
  `QMenu::setAsDockMenu()`. That is not a shortcut — Cog contains no `NSStatusItem`
  anywhere in its tree and hangs its transport off the Dock instead. The two do not
  carry the same items, because AppKit appends Quit and the window list to a Dock
  menu itself.
- **Single instance**, `QLocalServer`, off macOS only: LaunchServices already turns
  a second open into an event rather than a second process. The handover is framed
  by a length prefix, which a test forced — see the note below.
- **The application icon**, in two shapes, because the platforms disagree about
  what an icon is. Details in `app/icons/make-icons.py`.

- **The spectrum analyser**, which is Cog's configuration of deadbeef's
  `ddb_analyzer` plus the FFT stage from its `fft_pffft.c`: a 4096-sample Hamming
  window, 2048 bins scaled by 2/2048, semitone bands on a tempered scale from
  C0, 10 Hz–22 kHz, an 80 dB floor and a ten-frame peak hold. Every one of those
  numbers is taken from where Cog sets it rather than from the library's defaults,
  which differ.

  Two departures from the original plan, both deliberate. **No pffft**: the analyser
  needs one transform per displayed frame, so a dependency would buy a speed nobody
  can measure — the FFT is written out and checked against a naive DFT on random
  input, which is stronger evidence than trusting a library would have been. **No
  QML**: Cog itself ships a Core Graphics spectrum view beside its SceneKit one, so
  a 2D CPU path is Cog's own arrangement, and QPainter is very nearly a
  one-for-one substitution for Core Graphics. That also settles the deployment
  question — see the graphics runtime note under Known gaps.

  The audio is tapped in the *device callback*, which is where XPCog differs
  from Cog structurally rather than incidentally. Cog posts PCM from up in the
  chain and then has to read behind its own write cursor by the device latency
  to undo the lead that creates; tapping at the last point before the driver
  means there is no lead to undo. Before the callback's gain, though: the volume
  knob is not part of the music, and while the tap sat after it the display
  shrank with the volume. See `AudioTap`.

  Customisation follows Cog's own preference keys where they exist:
  `spectrumBarColor`, `spectrumDotColor` and `spectrumFreqMode`. Two of Cog's five
  are deliberately absent -- `spectrumSceneKit` and `spectrumProjectionMode` both
  configure the SceneKit renderer, and a checkbox for a renderer that does not
  exist is worse than no checkbox. Three are new (`spectrumFloorDb`,
  `spectrumShowPeaks`, `spectrumChannels`) and labelled as such in `settings.def`.

  Stereo is the third of those and is not Cog's: its spectrum is the mix and
  nothing else. It came after the oscilloscope, and cost almost nothing because
  of it -- the tap already kept a lane per side and `TapCursor::readAgain()`
  already read the second lane of the same window, so a second `SpectrumAnalyzer`
  over the right lane is the whole of the analysis. Every setting goes to both
  analysers, which is how their band tables stay identical. The modes are the
  oscilloscope's -- mono, left, right, stacked, overlaid -- plus **mirrored**,
  which a bar chart can do and a trace cannot: left rises from the centre line
  and right falls from it, so a difference between the sides is one bar taller
  one way than the other. Not *paired*, a slot split into a thin bar per side:
  NoteBands slots are a few pixels wide at any real pane width, and halving them
  reads as noise. The channels and the peak markers are on the pane's context
  menu, which had one item before and now has the shape the oscilloscope's has,
  writing the same keys through the same effect path.

  The colour keys match Cog's but their *values* do not: Cog archives NSColor
  through a value transformer, so an imported plist holds a keyed archive where a
  `#rrggbb` string is expected. That fails to parse and falls back to the same
  colour Cog defaults to, which makes the import correct for anyone who never
  changed it and a reset for anyone who did.

  One lesson learned twice, which is why it is here rather than only at the call
  site: **the band table says where the bars are, and the window's resolution is
  not its business.** Bands whose bins collide -- which happens below a few hundred
  hertz, where a semitone is under a fifth of a bin -- are kept and repeat the bin.
  Dropping them was the first attempt in *both* modes, with a different
  justification each time, and a test caught it each time: in NoteBands it breaks
  the note grid that motivates a tempered scale, and in Frequencies it turns an even
  log axis into steps that jump from a ratio of 1.13 to 2.08.

- **The oscilloscope**, which has no Cog counterpart -- Cog has a spectrum and
  nothing else -- and is written rather than ported, on the terms `docs/REST.md`
  set. View → Oscilloscope; the spectrum's sibling in structure: the same tap,
  its own `TapCursor` advanced by the clock, the same visible-and-playing gate
  on the timer.

  Two pieces of core came with it. `AudioTap` keeps **three lanes** now -- the
  mono mix the spectrum reads, and the first two channels as written -- so a
  side can be shown on its own, and `TapCursor::readAgain()` reads a second
  lane of the window `read()` just filled, so a stereo frame shows one instant
  in both. And `Oscilloscope.hpp` holds the two pure functions the panel
  draws from: `triggerOffset()`, a Schmitt trigger on a rising zero crossing
  searched over the window before the newest, which is what holds a steady
  tone still instead of letting it crawl at the beat between it and the frame
  rate; and `foldForDisplay()`, one low and high per pixel column, so a tone
  faster than the sweep is the band a scope's phosphor would show rather than
  an aliased zigzag. Both are tested without a window.

  Ten `scope*` settings, every one **No Cog counterpart**: colour, background,
  stroke width, frame rate, vertical gain, window length, fill, trigger, a
  logarithmic scale (levels in decibels over a -60 dB floor, sign kept, so
  quiet material is a shape rather than a line) and channels (mono, left,
  right, stereo stacked, stereo overlaid). All on Preferences → Visualizers,
  which is the Spectrum pane renamed and given two headings; the four that
  get flipped while looking -- channels, trigger, fill, the scale -- are on
  the pane's own context menu as well, writing the same keys through the
  same effect path, so the menu and the pane cannot disagree.

- **The taskbar button**, `ITaskbarList3`: a play/pause overlay badge and a
  progress bar. Port of Cog's `DockIconController`, with one correction to the
  obvious guess about what the bar means. It is **not** the position within the
  track. Cog observes an `NSProgress` published by `PlaylistLoader`, so the bar
  fills while files are being added and is gone the rest of the time; here it
  follows `ScanTask`. A bar tracking the seek position would be a different feature
  that happens to look the same, and it would sit at some arbitrary fraction for the
  whole of every track.

  Two deliberate differences from the Dock. Cog badges *every* state including
  stopped, because its badge replaces the whole 1024px tile and something has to be
  there; a Windows overlay is a 16px corner stamp on an icon that is already
  visible, and the convention is to show one only when there is something to say —
  so stopped clears it. And the glyphs are drawn with QPainter rather than shipped
  as assets, so they follow the display's scale factor instead of going soft at
  150%.

- **The mini player**, Cog's `miniWindow`. A *mode*, as in Cog: the main window
  hides and a compact one appears, because the point is to get the playlist off the
  screen rather than to add a second window beside it. `miniMode` and
  `floatingMiniWindow` are Cog's keys, including restoring the mode at launch.

  Not a visual copy, for a structural reason: Cog's mini window has **no content
  view at all**. It is an NSWindow whose entire body is a unified toolbar in the
  title bar, which is why `AppController` keeps setting its content height to zero.
  Qt has no equivalent — the title bar belongs to the window manager on every
  platform this targets — so the same controls sit in one compact row below a normal
  title bar. Cog's larger `miniPlusWindow` variant is deliberately not ported.

- **Close to tray**, off by default, and the one setting here with no Cog
  counterpart that could not have had one: Cog is macOS-only, where closing a window
  has never meant quitting. What the option really does is offer that behaviour on
  the platforms whose convention is the opposite. Honoured only when a tray icon
  actually exists — `hasTrayIcon()`, not `isVisible()`, since on macOS the presence
  is the Dock menu and hiding the window there would leave nothing to click.

  **So macOS draws no row for it at all.** The setting answered a question that
  does not arise there: closing the window already hides it, unconditionally,
  and there is nothing to hide *to*. A checkbox offering to choose something
  already chosen is the same fault as one that does nothing. It stays in
  `settings.def` and in `kCuratedKeys`, so a settings file that has travelled
  from Windows keeps its value and the generated Advanced pane does not offer a
  raw box for it in the pane's place.

  It also uncovered a bug older than itself. `File → Quit` called
  `QApplication::quit()`, which exits the event loop *without* closing any window —
  so `closeEvent` never ran and **the playlist and window geometry were saved only
  when the title bar's close button was used**. Quitting from the menu or the tray
  silently discarded both. Nobody noticed because most sessions end the other way.
  Close to tray would have made it the normal case, since it intercepts exactly the
  path that did work. Quit now closes the window properly first, and the saving is a
  `persistState()` both paths call.

The Dock half of this — `NSDockTile`, the surface Cog's `DockIconController` draws
on — is **deliberately not being written**; see "Deliberate differences from Cog".
The badge and progress bar stay a Windows feature and macOS keeps the do-nothing
`TaskbarIntegration`, which makes this milestone complete rather than partial.

### In progress: M6 — breadth

**Done:**

- **The HTTP source**, on libcurl rather than a Qt network stack, so sources keep
  the Qt-free rule and behave identically on all three platforms. Port of Cog
  `Plugins/HTTPSource/HTTPSource.m`, which is an NSURLSession transfer on a worker
  thread filling a ring that the decoder's thread drains. The shape survives the
  move; only the transport underneath it changes.

  It is split into three pieces rather than one, along the line of what can be
  tested without a socket. `StreamBuffer` is the ring and the seek arithmetic.
  `IcyDemux` is the SHOUTcast protocol — the headers that arrive in the body and
  the metadata interleaved into it. `HttpSource` is what is left: libcurl, a
  thread, and the waiting. The first two are where the bugs live and neither can
  fail visibly: a ring is wrong only at the wrap, and ICY framing is wrong only
  every `metaint` bytes. Both show up as a click or a seek landing in the wrong
  place, so playing a stream and hearing music is not evidence about either.

  **One libcurl option is the whole feature.** A SHOUTcast server answers
  `ICY 200 OK` instead of an HTTP status line, which is not HTTP, and libcurl
  rejects the response outright. With `CURLOPT_HTTP09_ALLOWED` it treats the
  reply as HTTP/0.9 — no headers, body from the first byte — so the ICY header
  block arrives as the opening bytes of the body. That is exactly the shape Cog's
  `handle_icy_headers()` was written for, which is why the port of it has a job
  to do rather than being dead code under a client that parses headers itself.
  Checked against a fake SHOUTcast server rather than reasoned about, because the
  alternative reading — that libcurl normalises the response into headers — would
  have produced a parser that silently never ran.

  **The stall timeout is checked on the reading side, not by libcurl.** The
  obvious option is `CURLOPT_LOW_SPEED_TIME`, and it is wrong here. When playback
  pauses the decoder stops draining, the ring fills, the write callback blocks on
  purpose, and libcurl counts that deliberate back-pressure as a stalled
  transfer — so a paused stream would reconnect every ten seconds. Cog puts the
  clock check inside `-read:amount:` and this does too: only a reader that is
  waiting can tell a dead connection from a decoder that simply is not asking.

  **Cancellation is a generation counter, not a handle poked across threads.**
  Only the worker touches its `CURL*`. A seek, a stall or a close bumps the
  counter, and both callbacks compare the generation they started with against
  the current one, so the transfer ends at the next callback with nothing racing
  on libcurl state.

  Verified end to end against a local server: a file decoded over HTTP is
  byte-identical to the same file decoded from disk, and so is one delivered as
  an ICY stream with metadata blocks interleaved every 8192 bytes — which is the
  check that the de-interleaving is exact, since a single misplaced byte would
  shift everything after it.

  The station that does the second half of that lives in `tools/fake-radio`,
  along with the client that checks it. The checker is there because the first
  version of the station was subtly wrong -- it sent the WAV header around its
  own metaint accounting, putting every metadata block 44 bytes late -- and the
  symptoms were glitching audio, unreliable titles and dropouts: three
  separate-looking faults that all read as bugs in the player. A fixture for a
  protocol needs its own conformance check, or debugging it is guesswork about
  which side is lying.

  Three things are deliberately absent.

  * **The streaming buffer size is fixed** at Cog's 256 KiB default. Cog exposes
    it as `httpStreamingBufferSize`; a codec here cannot reach `Settings`, which
    core takes by injection rather than from a global, and `SourceDescriptor::create()`
    takes no arguments. Making it configurable means threading settings through
    `PluginRegistry` into source construction — a registry change, not a source
    one, and not worth making for this alone.
  * **Cog's retry-overlap matcher.** When a live stream drops, Cog snapshots the
    tail of its ring, reconnects, and searches the new data for where it overlaps
    the snapshot so the reconnect does not repeat audio. That matters when a
    server resends recent bytes; a SHOUTcast reconnect normally just resumes
    live, and a stream with a length reconnects with a `Range` header from
    `resumeOffset()` and so cannot duplicate anything at all. The gap is a
    possible small discontinuity on a dropped live stream.
  * **`allowInsecureSSL`.** Cog offers it; certificates are verified here with no
    way to turn that off, for the same settings-reachability reason and because
    the option is one nobody should be reaching for.

  **Bugs fixed rather than reproduced**, all three recorded below as well:
  a metadata block with no `StreamTitle` no longer switches the framing off; a
  backward seek after a reconnect no longer reads whatever the previous request
  left in the ring; and the reconnect loop backs off and gives up instead of
  spinning against a server that is down.

- **Live stream titles reach the screen**, and the way they travel is the
  structural difference from Cog. Cog polls the source *inside each decoder* --
  five of them carry the same block, downcasting to `HTTPSource` with
  `NSClassFromString`, and the other thirty drop titles silently, so whether a
  station's now-playing works depends on which decoder claimed the stream. Here
  the engine polls `ISource::takeUpdatedMetadata()` once per feeder pass, after
  the decoder has read -- one virtual call that answers "nothing" for every
  file, and it works identically for every decoder including ones written
  before streams existed. The test drives a fake decoder that knows nothing
  about sources and asserts the tags arrive anyway.

  From the delegate the tags go through `Playlist::update()` -- so the row
  repaints through the model's ordinary change path -- and the now-playing
  surfaces (title bar, status line, mini player, SMTC/MPRIS/Now Playing card)
  refresh only when the renamed entry is the audible one.

- **Open URL**, the menu's way into all of this. A port of Cog's
  `OpenURLPanel`: an editable combo over the fifteen most recent URLs, stored
  under Cog's own `UserDefaultURLsKey` name (as one newline-separated string --
  a URL cannot contain a raw newline, so nothing needs escaping). The address is
  validated against `Url::parse()` rather than `QUrl`, which would accept a bare
  path as a relative URL and let a typo fail silently later. On Ctrl-L, not
  Cog's Cmd-Shift-O: Ctrl-Shift-O is already Open Folder, and Ctrl-L is the
  "open a location" convention browsers and VLC share. From the dialog the URL
  goes down exactly the path a chosen file does -- scan, expand, add -- with no
  special case anywhere.

- **Extensionless HTTP playlists are recognised by MIME type.** Station
  directories routinely redirect a friendly URL with no `.pls` or `.m3u`
  suffix to `audio/x-scpls` or `audio/mpegurl`. Container selection now follows
  the same extension-first, MIME-second rule as decoder selection: the cheap
  extension check avoids opening normal files, while an extensionless URL gets
  one source open so its response type can identify the container.

- **Mid-stream ID3v2 tags reach the screen.** A live stream that is not
  SHOUTcast renames the playing track by splicing an ID3v2 chunk between audio
  frames -- an HLS packed-audio rendition carries one at the head of every
  segment, and the ones after the first are the station saying what is on now.
  For a stream arriving through the HLS decoder that is the *only* path a
  now-playing title has, since there is no ICY framing to carry it.

  FFmpeg's ADTS demuxer has parsed these into `AVFormatContext::metadata` and
  raised `AVFMT_EVENT_FLAG_METADATA_UPDATED` for years (`libavformat/aacdec.c`,
  `handle_id3`). Nothing here read the flag, so every tag after the first was
  parsed and thrown away, and the failure was silent: the audio played, the
  title just never changed. `FFmpegDecoder` now consumes the flag after each
  `av_read_frame` and re-harvests, which costs one integer test per packet.

  **On the flag, not on every packet.** Re-reading the dictionary unconditionally
  would rebuild the tag map thousands of times a second and report a change each
  time, which downstream reads as a new track. The second test exists only to
  pin that down -- an unconditional harvest passes the first test too.

  **And only when the tags actually changed**, which took two guards and a real
  station to find. Audacy's KROQ repeats the current artist and title in every
  ten-second segment, so the demuxer raises the flag on each one; announcing that
  renamed the playing track six times per minute of an unchanging broadcast,
  repainting the playlist row and refiring every now-playing surface each time.
  Two separate things made an unchanged tag look new:

  * ID3 `PRIV` frames move faster than the programme does. Apple's
    `com.apple.streaming.transportStreamTimestamp` is in every segment and holds
    *that segment's* timestamp; the station's own blob carries an in-break flag
    and an ad/content marker, which flip during a commercial break while the song
    either side of it is the same. All of them are dropped in `readTags()` now --
    private data for the publisher's tooling, naming nothing a listener reads,
    and the same rule the timed-ID3 parser beside it already applied. (The one
    real loss is a station-specific album-art URL that nothing consumes yet.)
  * FFmpeg's `av_dict_set` replaces a value by swapping the dictionary's last
    element into the vacated slot, so re-reading an unchanged dictionary returns
    the same tags rotated by one. Hence `MetadataMap::sameContentAs()`, which
    compares keys and values without position -- `operator==` compares order too,
    which is right for a value type and wrong for "did this change".

  Removing either guard puts the spurious renames back, and there is a test that
  fails for each.

  `AVStream::event_flags` is checked as well as the container's, because a
  chained Ogg announces its new comment header on the stream rather than on the
  file (`libavformat/oggparsevorbis.c`). And the flag is cleared once at the end
  of `open()`: whatever the demuxer raised while probing is already in the tag
  map, and leaving it set would announce a change on the first read of every
  file that has none.

  **The title can lead the audio at startup, by design of FFmpeg's probe.**
  `avformat_open_input` reads ahead into what the HLS fetcher has already
  queued, so the tag on view when `open()` returns may be the second segment's.
  The lead is bounded by `probesize` and is what FFmpeg does for any stream; the
  fix would be to shrink the probe, which trades a cosmetic inaccuracy for
  codec misdetection. The HLS test asserts a *suffix* of the expected titles for
  this reason -- and still requires the rest in order, with none dropped or
  repeated, since either would look exactly like the feature working.

  **MPEG-TS carries the same tags a different way, and that half is ours.** A
  transport-stream rendition does not splice ID3 into the audio -- it declares a
  second elementary stream of `stream_type` 0x15, which libavformat surfaces as
  `AV_CODEC_ID_TIMED_ID3` and whose packets are each a complete ID3v2 tag. It
  parses none of them: `ff_id3v2_read_dict` is internal, and the only public
  alternative is a nested `AVFormatContext` per packet. So `codecs/common/Id3v2`
  is a parser that takes bytes, and `FFmpegDecoder` routes those packets into it.

  It reads text frames, comments and lyrics, under the same key names FFmpeg's
  own reader produces, so a tag parsed here merges with one the demuxer
  harvested rather than sitting beside it. **`PRIV` is dropped on purpose**, and
  that is the load-bearing decision: every HLS transport-stream segment carries
  `com.apple.streaming.transportStreamTimestamp` in one, and its value moves
  every segment -- keeping it would rename the playing track every few seconds
  for the entire broadcast. Announcement is also gated on the tag map actually
  changing, since a station repeats its current title in every segment. One test
  covers each of those two, and both pass without either guard if the check is
  only "a title arrived".

  The parser is small but the parts that are wrong quietly are all here: a frame
  size is 24-bit in ID3v2.2, plain 32-bit in .3 and syncsafe in .4 (with the
  fallback FFmpeg also carries, for taggers that write .4 sizes the .3 way), and
  a text frame's encoding may be Latin-1, UTF-16 either way round, or UTF-8.
  Read wrong, none of it stops a stream playing -- it yields a tag that is merely
  mis-decoded or one frame short. Hence a test per case.

  The MPEG-TS fixture is built with libavformat rather than the `ffmpeg` binary,
  because there is no way to ask the CLI for one: only the mpegts *demuxer* ever
  produces a timed-ID3 stream, so nothing exists to feed the muxer from.

  **One gap left, and it is FFmpeg's.** `libavformat/mp3dec.c` has no mid-stream
  ID3 handling at all, so an MP3 rendition surfaces only its first tag. Cog does
  not patch this either -- its `0006-hls-live-id3-metadata.patch` fixes FFmpeg's
  own `hls.c` demuxer, which XPCog never uses, since the HLS decoder here
  replaces it and hands FFmpeg raw concatenated segments instead.

- **Looping formats play for ever under repeat-one, as in Cog.** Sequenced,
  chiptune and emulated formats mostly do not end: a tracker module repeats, a
  chiptune's play routine is called until something stops it, and a game rip
  loops its music section because the game did. What ends them here is a length
  and a fade this player invents from the rip's tags or from a setting -- so
  "the track is over" was always a decision, and repeat-one is the listener
  overruling it. That is the only way to actually sit and listen to a piece of
  game music.

  `LoopPolicy` + `loopsForever()` read the same `repeat` setting key Cog's
  `IsRepeatOneSet()` reads. The policy is threaded through
  `PluginRegistry::open()` and `makeDecoder()`, set on the decoder by the
  registry, and stored on `IDecoder` itself rather than by each decoder -- a
  dozen copies of one bool is a dozen chances to forget one. `MultiDecoder`
  forwards it, without which every format with more than one claimant would
  silently revert to the default.

  **Answered live, not latched.** The listener can switch repeat-one on part-way
  through a piece and expects the fade to stop coming, so the decoders ask per
  read. Cog re-checks per read for the same reason. The exception is vgmstream,
  where play-forever is a property of the configuration a stream is created with
  and cannot change afterwards, so that one latches at open and takes effect the
  next time the track starts.

  **And a way to say no.** `LoopPolicy::Never` beats the setting outright, for
  callers that are not a listener: a converter or a disk writer asking for a
  track wants the track, and would otherwise produce an endless file because
  whoever ran it happened to leave repeat-one on.

  Eleven decoders act on it. The eight PSF variants and SID stop clamping the
  read to the invented length and stop fading; OpenMPT passes -1 to
  `set_repeat_count`, which loops inside libopenmpt; vgmstream sets
  `play_forever` (with `allow_play_forever`, which the library makes a client opt
  into). Game_Music_Emu is the odd one: Cog disables the fade with
  `gme_set_fade_msecs(emu, -1, 0)`, a call that does not exist in 0.6.3, and the
  one that does takes a *start* time -- which -1 turns into a fade that has
  already finished, ending the track instantly rather than never. The fade start
  is pushed ahead of the play position instead, and pushed again next read.

  **Coverage is honest about its limits.** The plumbing is tested directly, and
  a real looping game rip is checked end to end from the vgmstream corpus -- the
  test finds its own subject, since nothing in `TrackProperties` reports a loop
  flag, so a file whose endless decode outruns its finite one is by definition a
  looping one. The other ten decoders have no behavioural coverage of this,
  because PSF and SID decode tests are corpus-gated and GME and OpenMPT have no
  decode tests at all.

- **MP3 moves to minimp3, which is what Cog decodes with.** Port of Cog
  `Plugins/minimp3/MP3Decoder.m`, replacing libmpg123. The headers are Cog's own
  vendored copies, and that is the point: this is the decoder a Cog library has
  been listened to through, including on the malformed MP3s that exist in
  quantity. It is also CC0 and header-only, so it drops a vcpkg dependency
  rather than adding one.

  **Two decoders, chosen by whether the source can seek**, which is Cog's design
  rather than an accident. A file goes through minimp3-ex's stream parser --
  frames indexed, Xing/Info/LAME header read, length and gapless padding known
  before the first sample. A stream cannot be indexed at all, so it is decoded a
  frame at a time out of a sliding buffer with plain minimp3, which needs
  nothing but the bytes in hand. The conformance harness only ever reached the
  first, because it decodes files.

  **Gapless has two conventions and they do not count from the same place.**
  LAME writes its delay in the Xing header, measured from the first frame, and
  minimp3-ex applies it. iTunes writes its own as an `iTunSMPB` comment in the
  ID3v2 tag -- which minimp3 skips without reading -- measured from the start of
  the *decoded* signal. The two are offset by 528 + 1 samples: the inherent
  delay of a conforming MP3 decoder, which is not an iTunes number and not an
  encoder's -- any standard decoder for the format exhibits it, and it is barely
  documented anywhere, so implementations copy the literal from each other
  rather than derive it. Use one convention with the other's numbers and the
  track moves by twelve milliseconds: a click on a gapless album, and invisible
  to any test that counts frames or measures pitch, since neither changes.

  That last point took a second attempt to test. The first version of the bounds
  test passed with the bounds removed, because an out-of-range padding makes the
  decoder skip past the end of the file and fail to open -- at which point
  `MultiDecoder` quietly hands it to FFmpeg, which reports the same length from
  the same Xing header. Naming the expected codec is what turned that from a
  test of nothing into a test of something, and each bound now has its own
  fixture, since a tag breaking two at once passes with either check gone.

  **Reading `iTunSMPB` needed the ID3v2 parser to stop discarding names.** A
  `COMM` frame carries a description, and the parser was filing every comment
  under `comment` and throwing the description away. Named comments are now keyed
  by their name, as FFmpeg does -- so `iTunSMPB` is findable, and a line of hex
  stops appearing where a listener expects prose.

  Checked against real encodes from FFmpeg's FATE suite rather than only against
  fixtures this repository wrote, because a synthetic tag proves the parse and
  not the field layout. `gapless.mp3` decodes to 682880 frames, which is what
  ffmpeg decodes it to; `gapless-itunes.mp3` decodes to 418950, which is the
  number written in its own `iTunSMPB` field. ffmpeg gives 421632 for that one
  -- 2682 samples more -- because it applies the Xing delay and never reads
  `iTunSMPB`, which is the entire reason this parsing exists. A test that simply
  compared against ffmpeg would have called the bug correct.

  That difference is permanent, not a version to re-check. A patch teaching
  `libavformat/mp3dec.c` to read `iTunSMPB` went to ffmpeg-devel in January 2022
  and was never accepted; it survives as Cog's
  `ThirdParty/ffmpeg/patches/0005-*`. The patch also added this file's FATE
  reference, so the fixture landed upstream while the code did not -- which is
  why the suite carries a gapless MP3 that ffmpeg itself decodes wrongly.

  Nothing here needs that patch. FFmpeg is only the fallback claimant for `mp3`
  (priority 0.5 against minimp3's 2.0), so the file reaches a decoder that reads
  the tag natively; vendoring an FFmpeg overlay port to fix a decoder that never
  runs would be twenty files of maintenance for no behaviour change. The fixtures are
  not vendored: `-DXPCOG_FATE_SUITE=/path/to/fate-suite` points at a copy that
  already exists, and the cases skip when it is unset.

  **A deliberate divergence: chapters without FFmpeg.** Cog's MP3Decoder refuses
  URL fragments unconditionally -- FFmpeg plays its chapters. XPCog's minimp3
  accepts a numeric `#N` fragment when FFmpeg is *not* built
  (`XPCOG_WITH_FFMPEG=OFF`, the option's default): a sibling of the narrow ID3v2
  parser reads the CHAP/CTOC frames, the decoder plays the span in minimp3-ex's
  gapless-adjusted sample space, and a 0.4 container beside it lists the rows --
  below FFmpegContainer's 0.5, so a full build's expansion is unchanged. With
  FFmpeg built the refusal stands, exactly as Cog. The reason is the default: a
  minimal build has no FFmpeg, so chaptered MP3s would otherwise neither expand
  into rows nor play as chapters while the editor still writes them. Chapter 0
  starts at the first real sample, the encoder delay already removed -- the one
  place this is more accurate than FFmpeg's span. `docs/MINIMP3-CHAPTERS.md` is
  the plan and record; the agreement tests prove the two readers list the same
  chapters from both TagLib- and ffmpeg-written fixtures.

- **Chained Vorbis and Opus, the same two answers.** Both libraries already
  chained: `ov_read_float` and `op_read_float` decode straight across a link
  boundary, so unlike FLAC these never stopped. What they did instead was
  present a file of several tracks as one nameless run of everything -- the
  summed length, and the first link's title for all of it.

  So the split is by where the bytes come from, not by codec. **A file is a
  container**: `ov_streams()` / `op_link_count()` say how many links there are,
  and each becomes a track that decodes only its own range -- its own tags from
  its own comment header, its own length, its own seek bar. **A stream is not**:
  its links arrive one at a time and are played straight through, with the new
  link's tags announced when it starts. That falls out for free rather than
  needing a seekability test, because both functions answer 1 for a
  non-seekable source.

  **One container for all three.** Chaining is a property of Ogg, not of what is
  inside it: the page structure that says where a link begins is identical
  whether the packets are FLAC, Vorbis or Opus. So `codecs/oggchain` counts
  links with no codec knowledge at all, and the Ogg walker moved to
  `codecs/common`. The one thing it does look at is the first link's mapping
  header, to leave alone a chain of something this build cannot decode --
  expanding that would replace one entry that fails to open with several.

  **Opus said nothing when the track changed.** `op_read_float` reports the
  current link through an out-parameter that was being passed `nullptr`, so a
  chained Opus stream played on under the opening track's name for ever. Vorbis
  did notice the boundary and re-read its tags -- but never announced them, so
  they sat in the decoder and never reached the screen. Both now report the
  change the same way FLAC and FFmpeg do, and there is a test per codec that
  fails without it.

  Worth noting what this did *not* need: none of the byte-range windowing the
  FLAC path uses. libvorbisfile and opusfile both index links themselves and
  address samples across the whole chain, so a link is a sample range and the
  library does the rest. FLAC needed the window because libFLAC exposes link
  lengths only after indexing the file and per-link metadata not at all.

- **A chained Ogg FLAC file is a container: one track per link.** The same shape
  as the stream above, but on disk, where the whole chain is visible in advance.
  Each link is a complete stream with its own STREAMINFO, Vorbis comment and
  sample count, which is a container in exactly the sense the registry already
  means -- so `album.oga` expands to `album.oga#0`, `#1`, ... and every track
  gets its own name, length and seek bar rather than one nameless run of
  everything.

  **Each link is handed to libFLAC as the ordinary single stream it is.** The
  decoder confines its reads and seeks to that link's byte range, so the link's
  own headers, length and seeking all arrive through the paths that already
  work. Decoding the chain end to end could not give that: libFLAC reports link
  lengths only after indexing the whole file, and per-link *metadata* not at all,
  because seeking into a link does not re-deliver its headers.

  **The chain check is two reads, not a walk.** `looksChained()` compares the
  first page's serial number with the last page's; only when they differ does
  anything walk the page table. Otherwise every `.ogg` and `.oga` in a library
  would be read end to end at scan time to learn it has one link. This is sound
  because RFC 3533 requires distinct serial numbers per logical bitstream -- and
  that same rule is what libFLAC's demuxer uses to ignore another link's pages,
  so a file breaking it (`cat x.oga x.oga`, which repeats the serial instead of
  choosing a new one) has no correct reading available here at all. It reads as
  unchained and plays as its first link, which is pinned by a test so the
  behaviour is a decision rather than an accident.

  **Ogg FLAC files now play at all.** `.oga` was claimed only by Vorbis, so an
  Ogg FLAC file under that name found no decoder and failed to open -- worth
  knowing that the container work started by fixing the plain case.

  **A container that declines now falls through to the next claimant.** `.ogg`
  is claimed by the chain container and by FFmpeg's chapter container, and
  returning the URL unchanged is already how a container declines; without a
  fall-through the higher-priority one silently answered for both, so a
  chaptered Ogg Vorbis file would have lost its chapters to a chain check that
  had nothing to say about it.

  The container itself is `codecs/oggchain` and serves all three Ogg codecs --
  see the entry below.

  Honest note on the link window: of its three parts -- positioning at the link's
  start, clamping reads to its end, and offsetting seeks -- only the first is
  observable. Removing either of the others changes nothing on a well-formed
  file, because libFLAC stops at the link's end regardless and ignores pages
  carrying another serial. That was verified by mutation rather than assumed.
  They are kept because together they present libFLAC with a virtual file
  containing exactly one link, which makes containment structural instead of
  resting on a spec rule and one library's enforcement of it.

- **Chained Ogg FLAC, so a FLAC station survives its own track changes.** An
  Icecast station serving FLAC does not send one endless bitstream: at every
  track change the encoder ends the Ogg stream and begins another, with a fresh
  serial number, STREAMINFO and Vorbis comment. libFLAC calls those chain links
  and **stops at the end of the first one unless told otherwise**, so playback
  ended when the first song did.

  The failure gives nothing away. The decoder reports a clean end of stream and
  the engine believes it, so it looks like a station that simply stopped rather
  than like a bug -- and on a local file it never happens at all.

  `FLAC__stream_decoder_set_decode_chained_stream()` is the whole switch. Worth
  noting that the `END_OF_LINK` handling in the read loop was already written and
  had never once executed: that state is *only* reported when this flag is on, so
  the code that looked like chained-stream support was unreachable.

  **Streams only, on purpose.** The flag is set when the container is Ogg and the
  source is not seekable. A seekable chained *file* is expanded into one track
  per link instead -- see the entry below. That predicate works because
  `HttpSource` distinguishes the two questions properly: `seekable()` is false
  for a response with no length, while `seek()` still rewinds inside its ring --
  which the FLAC decoder depends on separately, since it peeks four bytes for the
  Ogg magic and rewinds before deciding anything.

  **A link boundary clears the previous track's tags.** Vorbis comments
  legitimately repeat -- a file may carry several ARTIST lines -- so `tags_`
  appends, and without clearing them a station's tag list grows by a whole track
  every few minutes with the first song's name still at the front. The new link's
  tags are announced from `readAudio()` rather than from the metadata callback,
  because a link's blocks arrive one at a time and only a following frame proves
  the set is complete.

  The fixture is two encodes concatenated, which is byte-for-byte what the
  station sends, read through a source that reports itself unseekable while
  allowing that same small rewind. Checked against a real FLAC station for five
  minutes across a 3:58 track: it plays through the boundary and renames at it,
  where before it stopped.

- **The engine listens to the decoder, not just the source.** Polling
  `ISource::takeUpdatedMetadata()` finds a SHOUTcast `StreamTitle`, which arrives
  *beside* the audio. It cannot find a title that arrives *inside* it, which is
  where an HLS rendition and a chained Ogg both put one -- the source underneath
  is moving bytes and knows nothing about any of it. `IDecoder`'s change callback
  existed for exactly this and nothing was connected to it, so a station whose
  titles come that way played perfectly and never renamed. Found by pointing the
  finished HLS decoder at a real one.

  The callback sets a flag rather than calling the delegate, because it fires
  from inside `readAudio()` and every other delegate call happens at a defined
  point in the pump. `pollStreamMetadata()` then reports both halves.

  **A live stream also publishes what the decoder knew at open().** Nothing has
  ever opened a stream before now, so the scanner has no tags for it and the row
  would stay named after its URL until the song changed -- minutes, on a radio
  station. Only when the length is unknown, though: a file's tags come from the
  metadata readers, which are better at it than a decoder is, and republishing
  the decoder's at every track start would overwrite the scanned ones with a
  second opinion.

  Nothing in the app needed changing -- the delegate, `Playlist::update()` and
  the now-playing surfaces were all already wired for the ICY path, which is the
  point of the two halves meeting at one delegate method. `xpcog-cli play` now
  prints the title as well, which is the only way to watch that path work against
  a real station without a GUI: pointed at Audacy's KROQ it names the song at
  once and again when it changes, and not in between.

- **HTTP Live Streaming.** Port of Cog `Plugins/HLS/`. HLS is not an audio
  format -- an `.m3u8` is a manifest naming a sequence of ordinary media files --
  so the decoder does no decoding: it parses the manifest, follows a master
  playlist to its highest-bandwidth rendition, keeps a fetch thread a few
  segments ahead, and feeds the concatenated bytes to whichever decoder claims
  the segment format. Four pieces, split along the same line as the HTTP source:
  `HlsPlaylist` is the manifest (pure text in, segment list out), `HlsMemorySource`
  is the blocking queue between the fetcher and the decoder, `HlsSegmentManager`
  is the thread, and `HlsDecoder` is the wiring.

  **The segment format is sniffed, not asked for.** Cog picks the inner decoder
  from the segment's `Content-Type`, falling back to `audio/mpeg` when there is
  none -- and origins overwhelmingly label segments `application/octet-stream`,
  so that fallback names the one thing an MPEG-TS segment is not. The first
  segment is already in memory before any decoder is chosen, so its bytes answer
  the question outright: two `0x47` sync bytes 188 apart is a transport stream,
  `ftyp`/`styp` is fragmented MP4, and the ADTS-versus-MPEG-frame ambiguity is
  settled by the layer field, which ADTS always reports as zero. Packed-audio
  segments carry an ID3 tag in front for their timestamp, so the tag is skipped
  before sniffing -- otherwise the renditions most likely to be raw AAC are
  exactly the ones that identify as nothing.

  **The registry chooses the inner decoder, not `NSClassFromString`.** Cog
  instantiates `FFMPEGDecoder` by name because its extension lookup routes
  nothing to MPEG-TS. Here the memory source is given the identity of what was
  actually fetched -- a filename and a MIME type -- and normal selection
  applies, so an MP3 rendition reaches minimp3 and a future dedicated decoder
  needs no change here. That does mean something has to claim MPEG-TS, so `ts`,
  `m2ts`, `mts` and `video/mp2t` were added to the FFmpeg decoder, which could
  always read one. When the bytes identify nothing the fake name is left
  *extensionless* on purpose: leaving the manifest's own `.m3u8` there would
  select this decoder again, recursively.

  **Declining a container has to return the URL, not nothing.** The M3U container
  already recognised an HLS manifest and stepped aside for the decoder layer --
  by returning an empty list, which `expandContainer()` reads as "expanded to
  zero tracks". The manifest therefore vanished from the playlist entirely
  instead of reaching any decoder, so the bug was invisible until something
  wanted to play one. Returning the URL unchanged is the contract the scanner
  already handles; `PluginRegistry::expandContainer()` had the same hole for a
  claimed extension whose source will not open, and its own test was failing on
  it.

  Departures from Cog, both small. Any scheme is accepted rather than http(s)
  only, since segments are fetched through the registry like every other URL --
  which is also what makes an offline end-to-end test possible. And a read that
  already has bytes returns them short instead of blocking for the caller's full
  request, which Cog's does; at the tail of the queue that stalls a decoder that
  already had most of what it asked for.

  Encrypted segments are refused, as in Cog. `EXT-X-KEY` is parsed rather than
  ignored so the refusal is specific and applies from the tag that declared it,
  which is the forward-application rule that decides whether a stream is turned
  away or handed ciphertext one segment later.

  Checked with an ffmpeg-built VOD stream decoded end to end -- four seconds of
  AAC in one-second MPEG-TS segments, verified per channel by frequency and
  level so a segment stitched in at the wrong offset shows up, plus a seek two
  seconds in compared against the same audio decoded straight through. Seeking
  cannot be sample-exact: the landing point comes from the durations the
  manifest declares, so the tolerance is scaled to one sample of shift, and the
  test also asserts that being half a second out fails it. The live path has its
  own test, because a live playlist repeats the segments still in its window on
  every reload and re-appending them does not fail -- it just plays the last few
  seconds over and over. Confirmed by breaking the sequence-number dedup and
  watching that test go red. Also run against a real public HLS master playlist
  over HTTPS.

- **A repeating playlist of undecodable tracks now stops instead of spinning.**
  Found by inspection while wiring the above, before any user hit it: the
  feeder's advance loop asks the delegate for the next track and retries on
  failure, and the delegate answers from the playlist's repeat rules -- so
  repeat-one over a single bad file handed back the same URL for ever, a hot
  loop flooding `trackFailed`. The engine now remembers the candidates that
  failed during one advance and stops when one comes round again, which handles
  repeat-one, repeat-all over an all-bad playlist, and every mixed case: a
  candidate that opens resets the situation by ending the advance.

- **An advance also gives up after three dead tracks in a row**, which the memory
  above does not cover. Reported from use: a track on a share that had gone away
  was double-clicked, and the player walked the whole playlist. Nothing repeated,
  so the "tried this one already" guard never matched -- and opens fail at decode
  speed, so several hundred entries went by in a second or two, each rewriting
  the status line, ending wherever the list ran out. One rotten file in the
  middle of an album is still stepped over; `kMaxFailedAdvances` is what tells
  that case from a share that is simply not there.

  The gesture that *starts* a track no longer advances at all -- see the
  deliberate differences below. Both halves are needed: the run the listener saw
  began with the double-click, which the engine's advance loop never sees.

  Either way the entry is marked unplayable: the same `error` flag the library
  scanner sets, so the row greys and takes the warning glyph it already has a
  column for. Playing it clears the mark, which is what a share coming back looks
  like. The stored sentence is English -- the library persists that field, and
  what a window says is the translated one published to the status line.

  **Next and Previous were given their search back, in two shapes**, once the
  stopping rule had been lived with: stopping is right for a track that was named
  and wrong for a button whose whole meaning is "the one after this" -- or the one
  before it. See the deliberate differences below for the two shapes, the setting
  that picks between them, and what cancelling one can and cannot interrupt.

- **Tracker modules**, through libopenmpt. Port of Cog's OpenMPT plugin, and the
  first decoder added since the architecture claimed that adding one is a single
  `xpcog_add_codec()` call. It was: one directory, one registrar, one option, one
  vcpkg line, and no change anywhere else. The extension count went from 35 to
  about 100 in that one call.

  It is the first codec whose extensions are not known at compile time --
  libopenmpt answers at runtime and the answer grows when the library is
  updated. The registry wants a span that outlives it, so the list is built once
  into a function-local static, which is exactly as long-lived as the registry.

  Cog's archive extensions (`mdz`, `s3z`, `itz` and friends) are claimed only
  when the archive codec is in the build, since it is what unpacks them --
  advertising a format that cannot then be opened is worse than not advertising
  it, and fills the open dialog with files that fail. The list comes from the
  archive codec rather than being restated here, so the wrapper and the decoder
  cannot disagree about which extensions are claimed. See *source wrappers*
  below.

  Three of Cog's settings are not reachable from a codec here, so each is fixed
  at what Cog falls back to: `synthSampleRate` (44100), `resampling` (sinc), and
  the repeat count. That last is a real behaviour difference: Cog passes -1 under
  repeat-one, which makes libopenmpt loop the module internally for ever. Repeat
  is the playlist's job here, and a track that reports no duration and never ends
  is a poor default.

- **Game music rips**, through Game_Music_Emu: SPC, NSF, NSFE, GBS, AY, HES,
  KSS, SAP, VGM, VGZ, GYM. Port of Cog's GME plugin. These are not audio files --
  an NSF is 6502 code and a sound-chip program -- so there is no bitrate, no
  source format, and no natural length, which is what most of the awkwardness is
  about.

  Three deliberate differences from Cog. It does not require a seekable source,
  where Cog refuses a stream outright, because reading the file whole costs
  nothing when the emulator needs all of it anyway -- so a rip plays over HTTP.
  The extension list and which formats are multi-track are both asked of the
  library rather than hardcoded; Cog's hardcoded lists include formats that only
  exist in its patched build (`sfm`, `sgc`) and omit ones the stock library
  plays. And length comes from `gme_info_t::play_length`, which already *is*
  Cog's fallback chain -- the rip's own length, else intro plus two loops, else
  150 seconds -- because those are exactly Cog's `synthDefaultLoopCount` and
  `synthDefaultSeconds` defaults.

  Two things the corpus taught that reading the source would not have:

  * `gme_type_extension()` answers in **upper case** and the registry matches the
    lowercase extension a URL ends in, so the decoder claimed `SPC`, was never
    offered `spc`, and was never offered anything at all. The same bug caught the
    SPC sample-rate special case, which compares the same string.
  * The type constants (`gme_spc_type` and friends) are exported *data*, and data
    symbols do not cross a DLL boundary on Windows without `__declspec(dllimport)`
    -- which the header deliberately does not emit for consumers, its
    `BLARGG_EXPORT` being left blank to stay "friendly with both static and shared
    linking". Functions survive that on import thunks; the constants link-error.
    Everything here identifies types by name instead.

  **Known limitation, measured rather than assumed:** GME's VGM support is
  Genesis-era. Of four Sega MegaCD rips tried, one played and three came out
  silent and were then truncated by GME's own silence detection -- those rips
  drive the RF5C164 PCM chip, which GME does not emulate. Cog routes VGM to
  libvgmPlayer for this reason. The extensions are claimed anyway because
  Genesis VGM does work and nothing else here plays them; when libvgmPlayer
  lands, registering it above this decoder's priority is enough, and
  MultiDecoder falls back to this one.

  A GME **m3u sidecar** is loaded for track names and lengths, which for most
  rips is the only place they exist. That collides with the M3U playlist
  container, which sees the same extension: read as a playlist, every line
  becomes a path that cannot exist, so a folder of rips filled up with dead
  entries. The container now recognises the sidecar shape and declines it. The
  test that matters is the negative one -- `::` also being how an IPv6 host is
  written, so matching on it alone would discard a real stream entry.

- **Codecs read Settings.** The gap that had been worked around three times --
  the HTTP ring size, OpenMPT's rate and interpolation, GME's length, loop count
  and fade -- each pinned to Cog's own default because a codec had no route to a
  preference. `PluginRegistry` now holds a borrowed `const Settings*` and hands
  it to every source and decoder it builds, through `setSettings()` on both
  interfaces.

  On the registry rather than on `create()`. A descriptor is a plain aggregate of
  function pointers, so widening `create()` would have touched every codec in the
  tree to give almost none of them anything they wanted; the seam that already
  existed for the same problem is `setRegistry()`, and this is its twin. The
  path that would have rotted silently is `MultiDecoder`, which builds its
  candidates lazily inside `open()` where the registry never sees them -- so
  that is the case the test pins down.

  Everything tolerates a null: tests and the headless tools set none, and a codec
  handed nothing falls back to exactly the constants it used before. The failure
  mode being guarded against is quiet rather than loud -- a codec that never
  receives settings plays perfectly well, just deaf to whatever was changed.

  One collision worth recording. Cog's `resampling` key names *algorithms* (zoh,
  blep, linear, blam, cubic, sinc) because that is what its own resampler
  offers, and XPCog had already taken the same key for soxr's quality tiers
  (quick..best) back in M1c. Rather than invent a second key and have someone set
  the same idea twice, libopenmpt's interpolation filter is chosen from the tier.
  It lands on the same filter Cog would for anyone who never touched the setting:
  Cog defaults to sinc, XPCog to high, and both mean eight taps.

- **No dock arrangement survived a restart**, and had not since close to tray
  landed in M5. Hiding a `QMainWindow` marks every one of its docks hidden, and
  `saveState()` faithfully records that -- so a save taken while the window is
  away stores "every dock closed". Close to tray makes that the normal path:
  closing saves a correct layout and hides, then quitting from the tray saves
  again over the top of it with nothing on screen. `persistState()` now writes
  geometry, state and splitter only while `isVisible()`, which is right rather
  than merely safe: whatever is already stored was written when the window *was*
  visible, so it is the last true layout.

  It hid behind two things. The spectrum was the only dock, and it is visible by
  default, so the wrong state restored to something that looked plausible; and
  `restoreState()` returns true throughout, because the state it is given is
  perfectly valid -- it just says the wrong thing. Adding a second dock and
  asking someone to check it is what made it visible.

  Found by measurement rather than by reading. The diagnosis went through one
  wrong answer first: an `isVisible()` probe in the constructor reports false for
  everything, because nothing is visible until the top-level window is shown, so
  the first reading blamed restore. `isHidden()` is the question that has an
  answer that early.

- **The equaliser is a dock, not a preferences pane.** It was written as one in
  M4 and that was the wrong home: everything else in preferences is set once and
  forgotten, whereas an equaliser is played *with* -- adjusted while listening,
  against audio you can hear change. Behind a dialog that meant opening
  preferences, finding the pane, dragging a slider, and having the thing you were
  judging half-covered by the window doing the judging.

  Cog agrees and always did: its equaliser is an `EqualizerWindowController` with
  a window of its own, not one of its ten preference panes. So this is a
  correction toward Cog rather than away from it. A dock is that window with the
  management already done -- `saveState()` remembers its place and size, and it
  can still be torn off into a real floating window -- and it is the shape the
  spectrum already uses for the same reason.

  Hidden until asked for, on Ctrl-E: 31 sliders is a lot of window to open on
  someone who wanted a music player. The 32 `eq*` keys stay excluded from the
  generated Advanced pane, as they were before, because 32 raw spin boxes would
  be a second and worse equaliser sitting two clicks from the real one. The
  handler that pushes a band change into the running engine is now shared between
  the dialog and the dock rather than living inside the dialog, since the dock is
  the one where forgetting it would mean a slider that does nothing.

- **Paths are UTF-8 across every seam**, which they were not, and it showed as
  `D:\LegacyMusic\Björk - Post` adding as eleven unreadable rows.

  `std::filesystem::path` stores the platform's native form -- bytes on POSIX,
  UTF-16 on Windows -- and its conversions to and from `std::string` go through
  the *narrow* encoding, which on Windows is the active code page. Everything
  above core speaks UTF-8: `QString::toStdString()` produces it, playlist files
  and the library store it. So `Url::fromLocalPath(qurl.toLocalFile().toStdString())`
  handed a UTF-8 string to a `path` that read it as CP-1252, "Björk" became
  "BjÃ¶rk", and the scanner walked a folder nobody has.

  It was invisible because the implicit conversion is silent and the round trip
  usually survives: the same wrong decode happened on the way back out, so the
  URL *looked* right in the playlist and only failed when something tried to open
  it. Reproduced first as a failing test -- a real file with an awkward name, in
  through the call the app actually makes -- rather than reasoned about.

  `xpcog/core/FilePath.hpp` now holds `pathToUtf8` / `pathFromUtf8` and every
  crossing says which it means. `Url::fromLocalPath(const std::string&)` and its
  `string_view` sibling are **deleted**, so the trap is a compile error rather
  than a silent mangle; a `const char*` overload treats literals as UTF-8, which
  they are, since the sources are compiled as UTF-8 on every platform.

  The same class of bug was in eight other places, all fixed with it: playlist
  relative-path resolution, the scanner's sort key, the SQLite filename (sqlite3
  takes UTF-8 on Windows too), archive member paths, and the two spots that
  handed `path.string()` to `QString::fromStdString`, which is code-page bytes
  read as UTF-8 -- wrong twice over. libarchive now gets the wide entry point on
  Windows, since an album folder is exactly where a name the code page cannot
  spell turns up.

  **Older libraries keep working.** Builds up to this one stored the narrow form,
  so a library scanned on Windows holds `Hasta Ma%F1ana` where this one writes
  `Hasta Ma%C3%B1ana` -- four such rows in the author's own database. `localPath()`
  falls back to reading invalid-UTF-8 escapes the old way, which is unambiguous
  because valid UTF-8 is self-identifying: the fallback cannot be reached by
  anything this build wrote, and a row corrects itself when rescanned.

- **The transport has icons**, from Lucide (https://lucide.dev, ISC), vendored
  under `app/icons/lucide/`. Previous, Play/Pause, Stop and Next drew as text
  labels until now, which is legible and looks like a settings dialog rather than
  a player. The same set covers the View menu (spectrum, equaliser, info, file
  browser), the browser's root button and the scan-cancel button, so the chrome
  reads as one hand rather than as Qt's stock icons plus nothing.

  They are kept as **SVG source rather than baked to PNGs**, which is the whole
  reason `LucideIcon.cpp` exists. Lucide strokes with `stroke="currentColor"` --
  a CSS keyword meaning "whatever colour the surrounding text is". A QIcon has no
  surrounding text, so a renderer left to itself paints them black and a dark
  theme gets black on near-black. The colour is substituted into the SVG text
  before it is parsed, which also means the icons follow a run-time style change
  rather than being fixed at build time; the cache is keyed on the colour for
  exactly that reason.

  **Icons are re-rendered whenever the style changes**, which they were not at
  first, and the omission was invisible until someone switched style. Setting an
  icon on a QAction stores the pixmaps it had at that moment;
  `QApplication::setStyle()` re-polishes every widget and resets the palette, but
  nothing re-asks for the icons. Switching from a dark style to `windowsvista` --
  whose chrome is light whatever the system says -- therefore left near-white
  glyphs on `#f0f0f0`, a contrast ratio of 1.1:1. The palette itself was never
  wrong: measured, `windowsvista` reports black on `#f0f0f0` at 18.4:1 and every
  other style at least 11:1.

  The refresh hangs off `QWidget::changeEvent`, and two measurements shaped it.
  A style switch delivers `QEvent::StyleChange` but **no** palette event, so
  listening only for `PaletteChange` would have caught nothing. And within that
  event the *application* palette already holds the incoming style's colours
  while the *widget's* palette has not been re-resolved -- `app=#000000` against
  `widget=#ffffff` on a switch into `windowsvista`. `lucideIcon()` reads the
  application palette for exactly that reason; reading the widget's would rebuild
  every icon in the colour being replaced.

  The bindings moved into one table for the same reason. A refresh that walks a
  list cannot forget an icon; a refresh that repeats eleven scattered `setIcon()`
  calls eventually will.

  Two things that were wrong on the first pass and are worth remembering. The
  disabled variant first encoded its alpha in the colour, via
  `QColor::name(QColor::HexArgb)` -- which spells it `#AARRGGBB`, where SVG's
  eight-digit form is `#RRGGBBAA`. The same eight characters in a different
  order, parsed without complaint as the wrong colour. It is the painter's
  opacity now. And the check that verified all this was itself wrong first:
  it looked for pixels of the exact stroke RGB, which a low-alpha pixel never
  has, because `QImage::pixel()` unpremultiplies and rounding moves the value.
  Measuring hue and mean alpha instead is what actually answers the question.

- **The info panel is a dock too**, and for the same reason the equaliser is
  one. Port of Cog's `InfoInspector` (`InfoWindowController` plus its XIB), all
  twenty fields in Cog's order and under Cog's labels, grouped where Cog's own
  order already breaks: who made it, what it is, and what the library knows about
  it. Cog's is a floating HUD panel it positions to the right of the main window
  by hand; a right-hand dock is where that lands anyway, minus the arithmetic.

  Which track it shows is Cog's rule, taken from `InfoWindowController`'s
  observer: the playlist selection when there is one, the playing track
  otherwise. Worth keeping rather than simplifying -- following the selection
  alone blanks the panel on every click into empty space, and following playback
  alone makes it useless for looking anything up.

  Two departures. It shows the **whole path** where Cog shows the last component,
  and every value is selectable: Cog's HUD is a fixed size, this is a dock you
  can widen, and a path you can copy is a large part of why an info panel gets
  opened. And it **redraws nothing while hidden** -- `dataChanged` fires once per
  file during a scan, and twenty labels per file for a panel nobody has open is
  pure waste; opening the dock refreshes it, so it is never stale.

  **It is a `wxHtmlWindow`, and the page is rebuilt from the strings it kept.**
  What that replaced was twenty read-only `wxTextCtrl`s in a `wxFlexGridSizer`
  inside a `wxScrolled`, each given a minimum height computed from its own line
  count, plus a custom control that drew the cover and a relayout that pinned the
  virtual width to the client width so nothing could be laid out where no
  scrollbar could reach it. That is a lot of arithmetic in service of a document,
  and wxHTML lays out documents.

  Three consequences, and the second is a real loss rather than a tidying.
  Selection survives -- wxHTML selects across cells and copies with Ctrl+C, which
  is Cmd+C on macOS since that is what `wxMOD_CONTROL` means there, and a
  right-click menu offers Copy and Select All because nothing on screen otherwise
  says a page can be selected -- but there is no caret, and a selection dragged
  across rows carries the labels with it. **Wrapping is done here, at the
  separators**: wxHTML breaks lines at whitespace and nowhere else (`winpars.cpp`
  splits on space, tab, CR and LF, and that is the whole list), so a path, which
  has none, would make the page wider than the pane. The value is measured
  against the width its column will have and broken after the separators a line
  runs past -- the platform's separator and no other, since a backslash is a legal
  character in a POSIX filename and breaking at one there would show a directory
  that is not in the path. A copied path can carry a newline where it wrapped,
  which is the price of it fitting. And the cover reaches the page
  through the **memory filesystem**, scaled here rather than by a `WIDTH`
  attribute, with a second copy registered under `@2x` -- the name wxHTML's `IMG`
  handler looks for first on a Retina screen (`m_image.cpp`).

  The formatting Cog does in `PlaylistEntry`'s derived accessors (`trackText`,
  `lengthInfo`, `gainInfo`, `playCountInfo`) is free functions here, because the
  app test binary has no `QApplication` and cannot build a widget but can check a
  function. That is also the only reason those four are testable at all, and they
  hold the non-obvious rules: a disc number changes how a track number is
  written, `+0.00 dB` has to stay distinguishable from no gain tag at all, and a
  volume scale of exactly 1.0 is not a gain. `escapeHtml` joined them with the
  move to wxHTML, and for the same reason: a title of `<3` is markup a parser
  drops, so the track reads as having no title rather than an odd one, and the
  character can only ever arrive from a tag -- never from a fixture.
  `breakPieces` joined them for the wrapping, and is pure for the same reason:
  the measuring needs a display, the question of where a path *may* break does
  not.

  **A field the file says nothing about takes no row.** Cog's HUD is a fixed form
  and shows all twenty labels whatever is behind them, which is what a window
  sized once at design time can afford. A dock is not fixed, and on an ordinary
  MP3 twelve of those rows are empty -- twelve rows of nothing between the reader
  and the two they opened the panel to read.

- **The file browser's root can be chosen.** It was always persisted
  (`fileTree/root`) and never settable, so it sat wherever `QStandardPaths` first
  put it. Cog puts a bare `Choose` button above its outline view; here the button
  *is* the current folder's name. That is not decoration: `setRootIndex()` shows a
  folder's *contents*, so without it the tree never says what it is showing.
  Also on the context menu and in View, since a button at the top of a pane that
  can itself be hidden is not a reliable place to keep the only copy.

  wxWidgets has no `setRootIndex()`, and the first wx version of this quietly
  lost the feature: `wxGenericDirCtrl::SetPath()` expands and highlights a folder
  inside the whole-filesystem tree rather than rerooting at it, so choosing a
  root only moved the selection. The tree hangs off a hidden root item populated
  by `SetupSections()`, which the base class fills with the home directory, the
  desktop and every mounted volume; `RootedDirCtrl` in `app/src/FileTree.hpp`
  overrides that one virtual to add a single section. `PopulateNode()` calls it
  whenever the hidden root is expanded, so `ReCreateTree()` rebuilds from the
  override. The one order that matters: the control is constructed unrooted and
  rerooted afterwards, because `SetupSections()` is reached from the base class's
  own constructor, where a virtual call still dispatches to the base.

- **Archive source**, on libarchive: zip, rar, 7z, tar, gz, and Cog's renamed
  variants `rsn` (a RAR of SPC rips) and `vgm7z`. Port of Cog's ArchiveSource and
  ArchiveContainer. The third and last `ISource` -- the seam now has a local
  file, a network stream and a compressed member behind it, which between them
  cover every shape it was written for, and it needed no change to take the
  third.

  Cog's URL format is reproduced exactly:

      unpack://fex|<length>|<archive path>|<member path>

  The length prefix is not decoration. Both halves are arbitrary filesystem paths
  and either may contain the separator, so no character could delimit them and
  counting is the only thing that can. Two reasons to keep the format rather than
  invent one: a Cog playlist can contain these URLs and reading one should not
  produce dead rows, and putting the member in the *path* leaves the fragment
  free -- XPCog already spends `#n` on the subsong of a cue track, a module or a
  rip, and an archived NSF has both a member and a track number. The `fex` token
  names Cog's extractor rather than libarchive, and stays, because it is part of
  a wire format shared with Cog where changing it would break reading both ways.

  The member is decompressed whole at open(), as Cog does. Not laziness: a member
  of a solid archive cannot be seeked without decompressing everything before it,
  so streaming would mean re-reading from the start on every backward seek, and
  decoders seek constantly.

  **Source wrappers**, for the archives that are not meant to look like archives.
  A `.itz` is an IT module inside a zip; `.mdz`, `.mdr`, `.s3z`, `.xmz` and
  `.mptmz` are the same trick for the other tracker formats. The scene has used
  them since the 1990s and treats them as module files -- you double-click one
  and it plays.

  So they are not containers. Expanding one would put a row in the playlist named
  after whatever the packer happened to call the file inside, replacing a name
  the user can see with one they cannot. Instead the registry gained a
  `SourceWrapperDescriptor`: a source chosen by *extension*, layered over the one
  the scheme chose. The URL stays `file:///.../song.itz`, and the source hands the
  decoder the module rather than the zip.

  Selection is by extension because that is the only thing known before anything
  is opened, and the wrapper has to be in place before the first read. That also
  draws the boundary against containers: this works because the outer extension
  already names what is underneath -- a `.itz` is an IT and can be nothing else.
  A `.gz` names nothing (`song.mod.gz` and `rip.spc.gz` are the same extension),
  which is why gzip stays with ArchiveContainer, where the member's own name is
  what picks the decoder.

  Layering rather than replacing means it works over any scheme: a `.itz` unwraps
  the same on disk, inside another archive (`unpack://` underneath), or over
  HTTP. Cog instead claims these extensions on its OpenMPT decoder and unpacks
  through File_Extractor inside it; keeping the unpacking in the archive codec
  leaves libarchive out of the module decoder, and any later format with the same
  one-file-in-a-wrapper convention gets it for nothing.

  One thing is lost against the plain file: static tags. Metadata readers take a
  URL, because the tag libraries want to open the container themselves -- TagLib
  picks its parser from the extension, and it knows `.it` but not `.itz`, so it
  declines. Verified on a real module: everything libopenmpt reports survives,
  and the only field that disappears is TagLib's `trackername`
  ("Impulse Tracker"), which libopenmpt's own `tracker` already carries in a more
  specific form ("Impulse Tracker 2.14p4-5"). Archive members have always had
  this; a reader that works from an `ISource` would fix both at once.

  **`ContainerExpandFn` grew a registry parameter**, which archives are the first
  container to need. An archive holds readme files and cover art beside the
  music, and offering those as tracks fills a playlist with rows that cannot
  open; the question "is this extension playable" has no answer without the
  registry. Cog asks a global (`[AudioPlayer fileTypes]`). Passing it keeps the
  dependency visible, and means an archive stops offering formats whose codec is
  switched off and starts offering new ones the moment a decoder claims them.

  Playable-extension filtering is not quite enough on its own: a zip made on
  macOS stores each file's resource fork as `__MACOSX/._Track.spc`, which ends in
  a playable extension and would otherwise appear as a second, unopenable copy of
  every track. Those, `.DS_Store` and `Thumbs.db` are filtered by name.

  Verified end to end: a zip of two SPC rips and a readme expands to exactly the
  two rips, and the audio decoded out of the archive is byte-identical to the
  same file decoded from disk.

- **vgmstream**, the first overlay port and the largest single format gain of the
  milestone: several hundred video-game streaming containers -- BRSTM, BCSTM,
  BFSTM, BWAV, BFWAV, HPS, AST, ADX, AAX, DSP, SSM, AFC, BNS and a long tail.
  Most are a header wrapped around ADPCM or PCM, which is why the base build
  covers them with no optional codec library at all.

  **Priority is below default**, which is the design decision here. vgmstream
  claims `wav`, `ogg` and `mp3` among its hundreds of extensions, because a game
  archive may hold any of them. Left at kDefaultPriority it would win ties
  against FLAC, FFmpeg and minimp3 for ordinary music, and a library would still
  play -- through the wrong decoder, with different metadata. Registered lower,
  it is what catches the file a dedicated decoder declined, which is the
  MultiDecoder fallback doing exactly what it was written for.

  **Companion files go through the registry.** vgmstream reads more than the file
  it is handed: an `.aw` bank needs its `.bms`, dual-mono `.dsp` rips come in
  pairs, a `.txtp` names the streams it wants. Its streamfile interface has an
  `open` callback, and routing that back through `PluginRegistry::makeSource()`
  means a companion resolves the same way inside an archive or over HTTP as on
  disk. Cog reaches for its own file layer here.

  Four things fought back, and three are worth recording because none was
  guessable from the documentation:

  * On MSVC the static target and the shared target's *import* library are both
    `src/libvgmstream.lib`. Two ninja rules for one file is a hard error, so a
    shared build cannot configure at all. One patch in the port renames the
    static one.
  * The public headers carry **no `extern "C"` guard**, in a C library exporting C
    symbols. A C++ consumer compiles cleanly and fails at link with five
    undefined symbols that look exactly like a missing library.
  * The export macro is **MSVC-only without saying so**: `LIBVGMSTREAM_EXPORT`
    selects `__declspec(dllexport)` with no `_WIN32` guard, and the shared target
    defines it unconditionally. On GCC and Clang every API function therefore
    begins with a `__declspec` they do not accept, which they parse as a K&R
    definition -- so the headers that follow are read as *parameter declarations*
    and the file ends with "expected '{' at end of input". The visible result is
    hundreds of errors inside `/usr/include/stdio.h`, none of them the cause, and
    a truncated CI log that does not contain the one line that is. A shared build
    cannot compile off Windows without this patch, which is why Windows went
    green while the other three went red.
  * `libvgmstream_fill()` **returns 0 samples forever** and never sets its done
    flag, while `libvgmstream_render()` on the same handle and the same file
    returns 1024 samples on the first call. The first version of this decoder
    used fill() and decoded every rip to zero frames. Diagnosed by driving the
    library through its *own* stdio reader, which failed identically -- that is
    what separated a broken library path from a broken bridge, and without it
    the obvious next move would have been rewriting the streamfile code that was
    never at fault.
  * MPEG and Vorbis are off despite vcpkg carrying both: on MSVC vgmstream links
    import libraries generated from `.def` files it ships and expects its own DLL
    names at run time, so forcing that path only moves the failure to a missing
    DLL on first play. ATRAC9, CELT, Speex, G.719 and G.722.1 are off because
    they are *downloaded* at configure time, which no reproducible build should do.

  Verified against a 5,318-file corpus: thirteen formats decode, each to a frame
  count matching the duration reported, with real audio rather than silence.

  **The decode tests run against a corpus that is not in this repository.** Every
  fixture these formats need is a rip of copyrighted game audio, so none can be
  committed -- which is how the decoder reached a commit with no decode coverage
  at all, and its worst bug was the kind a decode test catches on the first run.
  Configuring with `-DXPCOG_VGM_CORPUS=<path>` points the suite at a collection
  that already exists on the machine; unset, the cases skip, so CI and every
  other clone are unaffected and nothing copyrighted is committed, downloaded or
  named. The pattern generalises to any format whose fixtures cannot be shipped.

  Two cases: the opening seconds of a couple of files per format must produce
  frames *and* a non-zero peak -- silence is what a decoder wired to the wrong
  sample format hands back, and it would pass a frames-only check -- and the
  shortest file in the corpus is decoded whole, its frame count compared exactly
  against the duration reported up front, since that number drives the seek bar
  and a decoder can produce good audio while lying about its length.

- **The PSF container**, which is stage one of HighlyComplete rather than the
  whole of it. Cog's HighlyComplete is one decoder driving *eight* emulator
  cores -- mGBA for GSF, lazyusf2 for USF, vio2sf for 2SF, SSEQPlayer for NCSF,
  HighlyExperimental, HighlyTheoretical, HighlyQuixotic and snes9x for the rest
  -- around 1,600 source files, of which mGBA alone is 989. That did not land in
  one go, and pretending otherwise would have meant a long-lived branch: the
  container went in first and the eight cores followed it one at a time, each
  through to audible playback before the next was started. All eight are in.

  What *does* land in one go is the part all eight share. A PSF is a header, a
  deflated program image and a tag block, and the interesting piece is the `_lib`
  tag: a `.minigsf` is a few hundred bytes of override naming a `.gsflib` that
  holds the game's whole program. In the corpus this was written against, 783
  `.minigsf` resolve to 12 `.gsflib`. psflib walks that chain and hands the
  images back in *load* order -- `_lib` and its own chain, then the file itself,
  then `_lib2` onwards -- and a core applies them in that order, letting each
  write over the last. So the main file overrides its library by arriving later,
  not earlier. (This paragraph said "highest-priority-first" until stage 8,
  which was backwards; every core had the code right and only the prose wrong.)

  Cog's `psflib` is vendored -- four files, and its `psf_file_callbacks` is
  stdio-shaped, so an `ISource` drops in the same way it did for vgmstream. The
  `fopen` callback goes back through the registry, so a PSF inside an archive
  resolves its libraries from that same archive. psflib's callbacks take no user
  pointer, so the registry reaches them through a thread-local scoped to the one
  `psf_load()` call.

  **The container registered nothing.** A decoder that cannot decode is worse
  than a format the player does not claim -- the same reasoning that keeps the
  module decoder's extension list honest -- so it is a plain library a core
  links, not an `xpcog_add_codec()`.

  One thing measured rather than assumed: **which section holds the program
  depends on the console.** GSF puts the GBA image in `exe`; USF leaves `exe`
  empty entirely and keeps the N64 data in `reserved`, which is where lazyusf
  looks. The chain test asserted on `exe` alone and failed on every `.miniusf`
  in the corpus while the chain itself was resolving perfectly -- a good
  reminder that a test failing does not mean the thing under test is broken.

- **The first of the eight cores: lazyusf2, so `usf` and `miniusf` play.** A USF
  is not a music program but a Project 64 *save state* captured while the game's
  sound driver was running, plus the ROM words that driver reads; playing one
  means booting an N64 into that state and recording what the Audio Interface
  sends out.

  lazyusf2 is vendored (`vendor/lazyusf2`, 52 of its 211 sources built) because
  upstream ships only an Xcode project. The thing that made it look like the
  riskier first core -- a MIPS recompiler that emits x86 -- turned out not to be
  built at all: Cog defines `DYNAREC` for `arch=i386` only, so every architecture
  it ships has been running the interpreter for years. This build compiles no
  source from `r4300/x86*/` and uses upstream's `empty_dynarec.c` stubs instead.
  ~28x realtime in a Debug build on arm64.

  Three things the core has to get right that the container cannot: the program
  is in `reserved` and not `exe`; `length` is the only thing that ends the track,
  so the decoder owns the fade as well; and a USF opens with dead air of a
  length that varies by rip, which has to be trimmed or `length` measures from
  the wrong instant. All three are asserted in `tests/codecs/test_usf.cpp`
  against decoded samples -- the seek case in particular, comparing seek output
  byte-for-byte against a straight decode, caught a skip loop that counted the
  frames it asked for rather than the ones it got and so landed every seek
  several hundred frames early.

  Verified across the whole corpus: all 694 `.miniusf` files open and report a
  duration, none fails.

- **The second core: mGBA, so `gsf` and `minigsf` play.** A GSF
  is closer to an ordinary program than a USF: `exe` holds a fragment of
  cartridge ROM behind a twelve-byte header saying where it belongs, a set's
  `.gsflib` carries the whole game, and each `.minigsf` overlays the handful of
  bytes the game reads as its song index. Build the ROM, hand it to mGBA as a
  cartridge, record the output.

  mGBA arrives as a **vcpkg overlay port** rather than the submodule Cog uses.
  That is what [`ports/README.md`](../ports/README.md) already prescribed, and
  it answers the objection that made mGBA look expensive: CI binary-caches
  ports, so 989 sources compile once per platform and are restored thereafter
  instead of rebuilt on every push, with none of it in the tree.

  Three things cost time, all recorded in
  [`HIGHLYCOMPLETE.md`](HIGHLYCOMPLETE.md). The one worth repeating here is that
  **a library's public headers need not describe the library that was built**:
  mGBA declares `struct mCore`'s members inside `#ifdef ENABLE_VFS` and friends,
  passes those defines as `-D` on its own targets, and does not set them in any
  header a consumer sees. Compiling against a different set produces a struct
  with different offsets — no compile error, no link error, and a jump to
  address zero on the first call through it. The generated `mgba/flags.h` looks
  like the fix and misreports three of the macros. This is a trap for every
  remaining core with a real upstream, not a quirk of this one.

  Also: a GBA has no fixed sample rate. It is `0x200 >> SOUNDBIAS.resolution`
  cycles per sample, and the game writes that register during startup, so the
  rate is read from the core after the ROM has run rather than declared. The
  catch is that the GBA emits audio from the first frame at the 32768 Hz reset
  default, so a probe that waits only for the first samples reports 32768 for
  every rip and every track plays at half speed -- which shipped, and was caught
  by ear rather than by any test, since duration, peak, fade and chain
  resolution were all correct meanwhile. The probe now waits for the rate to
  hold, then resets the machine so the track still starts at its beginning.

- **The third core: melonDS, so `2sf` and `mini2sf` play.** With it every one of
  the 1,656 PSF-family files in the corpus plays; the five cores left add
  formats rather than coverage.

  It is called vio2sf in Cog and it is not vio2sf. kode54 replaced the contents
  of that framework with melonDS and kept the name, rewriting every source
  file's includes to `<vio2sf/...>` -- so `vendor/vio2sf` keeps a directory of
  that name while containing melonDS.

  Two things generalise from it. **Read what the build builds, not what
  upstream's CMakeLists says**: melonDS's own file lists 59 sources plus teakra,
  and following it does not compile, because Cog's Xcode project excludes 64
  files through folder-synchronisation exceptions -- all the DSi sources, the
  DSP, teakra, both JIT backends, the GL renderers. `DSi.cpp` references a field
  that is commented out in this copy's `Args.h`, so it *cannot* build here, and
  that is how the exclusion list was found. And **the header layout on disk is
  not what the compiler sees**: the framework flattens headers from two trees
  into one directory, and the sources say `#include <vio2sf/ff.h>` for a file
  that lives in `fatfs/`.

  melonDS carries an ARM recompiler and Cog builds it (`JIT_ENABLED=1`,
  unconditional). This build does not: a JIT needs writable-and-executable
  memory, which means MAP_JIT and the `allow-jit` entitlement on Apple Silicon
  and the `onecore` dance on Windows, and the interpreter runs about 9x realtime
  in a Debug build. That is packaging surface not worth taking on to render a
  few minutes of audio.

- **The fourth core: snes9x, so `snsf` and `minisnsf` play.** Eighteen sources:
  the 65816, the memory map, DMA, the S-DD1 decompressor, enough PPU to keep the
  CPU honest, and bsnes's SPC700 and S-DSP. No video, no frontend.

  It is the clearest illustration of why this format family rips whole machines.
  The SPC700 has 64 KB of audio RAM -- about 3.6 seconds of sample data in its
  own BRR encoding -- and Tales of Phantasia's vocal theme does not fit at any
  compression. Wolf Team's driver streams sample chunks from cartridge ROM
  through the CPU-APU I/O ports while the music plays, computing sixteen virtual
  voices and sounding the loudest eight. An `.spc` is a snapshot of those 64 KB
  and cannot contain the track; an SNSF is the cartridge, so it can. Which makes
  the CPU-APU handshake the thing the core has to keep honest, and
  `Settings.SoundSync` -- emulation tied to sound output rather than to a frame
  rate -- the setting that does it.

  That track was also the acceptance test, supplied for the purpose, and it
  passed by ear. Worth stating plainly after the GSF episode: the automated
  checks here establish that a core runs, not that it sounds right.

- **The fifth core: HighlyTheoretical, so `ssf` and `dsf` play.** One core and
  one decoder for two consoles: the Saturn's SCSP and the Dreamcast's AICA are
  the same Yamaha sound chip, so the library shares `yam.c` and differs only in
  the processor driving it -- a 68000 on Saturn, an ARM7 on Dreamcast. The
  version byte selects which, through `sega_get_state_size(version - 0x10)`, so
  it is the switch rather than a validity check.

  Seven sources built, from a tree that also ships two further 68000
  implementations nobody compiles. Its sections are a fourth layout again: a
  four-byte load address then data, merging into an image that grows at *either*
  end and re-bases itself when a section starts earlier than everything before
  it.

  It produced the deepest `_lib` chain of any set here -- NiGHTS names six
  libraries from one track, 177 `.ssflib` behind 30 `.minissf`. psflib handles
  the numbered form and hands the images back in load order; merging them in any
  other order assembles the wrong track and plays it happily. (This said
  "highest priority first" until stage 8 found it backwards, in the same words
  the container section used and for the same reason.)

- **The sixth core: SSEQPlayer, so `ncsf` and `minincsf` play.** The only one of
  the eight that is not an emulator. An NCSF holds an SDAT, the DS's sound
  archive, and SSEQPlayer performs it -- parsing the sequence, resolving the
  instrument bank and samples, mixing sixteen channels in software. No ARM code
  runs, so there is no save state, no ROM to place at addresses, and none of the
  section-layout care the other five need.

  Worth recording that `IDecoder` needed no adjustment for it. The contract is
  about audio -- open, properties, read, seek -- and a sequence player fits it as
  readily as an emulator, which is a small piece of evidence that the six-protocol
  shape inherited from Cog's `Audio/Plugin.h` was the right thing to preserve.

  Two things are peculiar to it. Every track in a set shares one `.ncsflib`, so
  the four bytes of `reserved` naming the sequence are the *only* thing telling
  the tracks apart: ignore them and all 45 files decode, report their own titles
  and lengths, and play the same music. And it reports a malformed archive by
  throwing rather than returning a status, so the decoder catches.

- **The seventh core: HighlyExperimental, so `psf` and `psf2` play** -- the
  format the whole family is named after. One core for two consoles again:
  `psx_get_state_size(1)` builds a PlayStation at 44.1 kHz and `(2)` a
  PlayStation 2 at 48 kHz.

  The two formats load by different mechanisms, and PSF2's is unlike anything
  else here. A PSF carries a PS-EXE that is uploaded into IOP RAM, with the
  first image in the chain supplying the entry point and stack pointer. A PSF2
  carries no executable at all: its sections are a *filesystem*, and the running
  machine reads files out of it through a callback. That is what `psf2fs.c` has
  been waiting in `vendor/psflib` for since the container landed.

  It also needs Sony's BIOS -- 512 KB of PS2 BIOS stripped to the sound modules,
  required for both formats, and vendored here because Cog vendors it. Upstream
  calls it "the unfortunate dirty secret" and lists HLE replacement as a to-do.
  The decision is recorded in `vendor/highlyexperimental/CMakeLists.txt` rather
  than defended.

  One process lesson came out of it: **`xpcog-cli info` does not prove a core
  works**. The cores open lazily, so `info` parses the tag block and stops --
  the program is never loaded and nothing is rendered. Corpus sweeps have to
  `decode` to mean anything, which applies retroactively to the sweeps recorded
  for the earlier cores.

  The staging plan for all eight -- what each needs, which section holds its
  program, where Cog keeps it, and what a core must implement -- is
  [`HIGHLYCOMPLETE.md`](HIGHLYCOMPLETE.md), written so the work could be picked
  up on another machine. It is now a record rather than a plan.

  Tests run against the same opt-in corpus mechanism vgmstream introduced
  (`-DXPCOG_PSF_CORPUS=<path>`): chains resolve, tags parse, the tags-only path
  does not inflate a multi-megabyte library, and a mini-PSF copied away from its
  library fails rather than loading half a program. PSF time parsing needs no
  fixture and always runs -- the `length` tag is the only thing making a PSF
  track finite, and its fraction is decimal rather than the frame count anyone
  arriving from cue sheets would assume.

- **The eighth core: HighlyQuixotic, so `qsf` plays** -- Capcom's CPS-2 sound
  board, and the last of the eight. A Z80 running a program out of ROM beside
  the QSound DSP, which reads PCM from a sample ROM. Four sources, the smallest
  of them, and the only one that boots nothing at all: no BIOS, no firmware, no
  cartridge header. A QSF carries both ROMs outright, so the file is the whole
  machine.

  Its sections are a fifth layout and the simplest: `[3-byte tag][LE32
  offset][LE32 length][data]`, the tag naming one of three ROMs. `Z80` is the
  sound program, `SMP` the samples, `KEY` eleven bytes of Kabuki key. Kabuki is
  the custom part Capcom shipped in place of a plain Z80 -- it decrypts opcodes
  as they are fetched, so the ROM as dumped is ciphertext. Rips of games whose
  ROMs were already decrypted omit the section, Street Fighter Alpha 2 among
  them, and a zero key is upstream's signal to run the ROM as it stands. So the
  path the available set exercises is the absent one.

  This is the core that caught the `_lib` ordering erratum recorded above, and
  it could only have been this one: a `.miniqsf`'s entire contribution is a
  single byte written over the library's Z80 image, and that byte is the track
  number. With the merge reversed the file still opens, still reports its own
  tags and duration, and still plays -- the same track, fifty-nine times over.
  Four of the five QSF tests passed like that. Only "two QSFs from one library
  play different tracks" did not.

- **Commodore 64 tunes, through libsidplayfp.** Not a PSF format and not an
  emulator core in that sense, but the same shape of problem: a `.sid` is 6510
  machine code with an init routine and a play routine, and playing it means
  running a Commodore 64 -- the CPU, both CIAs, enough VIC-II to raise the
  raster interrupt the play routine is usually driven by, and the SID itself.
  libsidplayfp is that machine and reSIDfp is its SID.

  Three consequences. A tune has no length, so duration comes from settings the
  way it does for the PSF family; HVSC's Songlengths database is where real
  per-track times live and is not something a player may assume exists. A tune
  usually has several subsongs -- title music, in-game music, jingles -- so this
  registers a container as well as a decoder, addressed by URL fragment and
  numbered from one, where GME numbers from zero. And a tune is mono unless it
  asks for a second or third SID chip, so the channel count is a property of the
  file rather than of the format.

  The C64 KERNAL, BASIC and character ROMs are vendored in `codecs/sid`, from
  Cog's `Plugins/sidplay/roms.cpp` -- the same decision and the same shape as
  the PlayStation BIOS in `vendor/highlyexperimental`. Without them a tune whose
  play routine calls into KERNAL does not run, which presents as a minority of
  files failing rather than as nothing working.

  An overlay port rather than vendored sources, which `ports/README.md` had
  already called for by name, and the first port here to carry its own
  `CMakeLists`: upstream is autotools and nothing else.

  **Playback is reproducible here and is not in Cog.**
  `DEFAULT_POWER_ON_DELAY` is deliberately one past `MAX_POWER_ON_DELAY`, and
  libsidplayfp reads anything above the maximum as "pick one at random", from a
  generator seeded with `time(0)` -- modelling a real machine not coming up the
  same way twice. That is the wrong default for a player: the same file decodes
  to different samples on every run. Pinning it needs the calls in the opposite
  order to Cog's, because `Player::config()` runs `initialise()` and only then
  assigns `m_cfg`, so a `config()` made while a tune is loaded initialises from
  the *previous* settings.

- **Musepack, and what looking for its neighbour turned up.** `libmpcdec` was
  named in [`ports/README.md`](../ports/README.md) as an M1b leftover from the
  start, and it is the straightforward half: Cog has
  `Plugins/Musepack/MusepackDecoder.m` on `Frameworks/MPCDec`, the reader
  callbacks map onto `ISource` the way psflib's and vgmstream's did, and the
  decoder hands back float32 already.

  Cog's copy is the r475 reference tree with the public headers renamed from
  `mpc/` to `mpcdec/` for its framework layout, a scattering of casts, and one
  real fix -- four masks written `-1 << 2`, which is undefined behaviour for a
  negative left operand and is exactly what a UBSan build reports. The port
  takes the fix and not the rename. Two further patches are new here and both
  are MSVC-only: the library defines a static table called `log2` and a function
  called `asinh`, each of which C99 later claimed, and each of which MSVC now
  declares -- so a 2005 codebase that compiles on Apple's headers stops on
  Microsoft's, with `error C2365: 'log2': redefinition`.

  **The encoder comes from the same port.** Musepack has no packaged encoder
  anywhere -- not winget, not apt, not Homebrew -- so the alternative was
  another pinned download from a third-party host, of which
  [Known gaps](#known-gaps) already records one failing a build. The reference
  tree ships `mpcenc` beside the decoder, so a `tools` feature builds it for
  twenty more C files, and the fixture is then encoded by exactly the revision
  the decoder was built from.

  One decoder bug came out of the test rather than the review, which is the
  point of having one. `mpc_demux_seek_sample()` does not land on the sample
  asked for: it seeks to the start of the containing block and leaves the
  decoder to discard the remainder, reporting `samples = 0` for each frame it
  throws away. A first version treated more than sixteen of those as end of
  stream, which is fine for a three-second fixture and wrong for a one-second
  one, since the count follows the block size and not the file. The bound is now
  the library's own arithmetic.

- **Monkey's Audio Link files**, which is what the APE half of that work turned
  into. Cog has no native Monkey's Audio decoder -- `.ape` is claimed by its
  FFmpeg plugin, which is what XPCog already did -- so there was no parity to
  reach for there. What Cog does have and this did not is `Plugins/APL`: a
  `.apl` is a few lines of text naming one big `.ape` and a range of samples in
  it, so a set of them turns a single-file CD rip into an album.

  That is a cue sheet track by another name, and the implementation says so --
  it is `codecs/cuesheet`'s span decoder with the range read from one file
  instead of from a sheet. Nothing in it is Monkey's Audio specific: the image is
  opened through the registry, so the tests use FLAC, and run everywhere rather
  than waiting on an encoder no platform packages.

  Cog parses the two offsets with `-[NSString intValue]` under a comment reading
  "bugs with files over 2GB". These are 64-bit here.

- **AHX and Hively**, the first of the decoders Cog has and this did not.

  The replayer is [`vendor/hively`](../vendor/hively) rather than an overlay
  port, and the rule in [`ports/README.md`](../ports/README.md) is what decides
  it: upstream is HivelyTracker, a GUI application rather than a released
  library, and Cog's copy has grown a blip_buf resampler with every symbol
  renamed `hvl_blip_*`. That addition is not cosmetic — it is what lets the
  replayer run at a device's rate rather than the Amiga's, so taking it away
  takes the sample-rate handling with it. `sinc_generator.c` comes along and is
  deliberately not built: it is a standalone program with its own `main()` whose
  output is the `bl_step` table already baked into `blip_buf.c`.

  **`.ahx` is what this settles**, and `docs/MIDI.md` had been carrying it as an
  open question — vgmstream claims the same extension for CRI's entirely
  unrelated format. It needed no decision in the end, because content already
  makes it: both sit at the default priority, vgmstream is offered the file
  first, sniffs it, declines, and the registry moves on. Exactly how `.mus` was
  settled between MIDI and SID. Giving either one a priority would be the
  fragile answer to a question nothing was actually asking.

  **The container reads the subsong table rather than counting it, and the
  corpus is what showed why.** A subsong is a starting index into the position
  list; `ht_SubsongNr` is how many the header claims; and the replayer clamps
  any entry pointing past the end of that list to zero, which starts the tune
  where the main song starts. Cog expands on the count, so every such entry
  becomes a playlist row that plays the main song again. Over 826 modules: 94
  declare subsongs, only 34 hold one that begins anywhere else, and Cog's rule
  turns those 826 files into 1,164 rows of which 925 are distinct. Reading the
  entries and taking each start position once gives the 925 directly. The test
  for it renders two rows and compares them, because counting rows passes either
  way — which is how the defect was found in the first place.

  Two smaller differences. The frame count per replayer tick is derived from
  `hvl_DecodeFrame`'s own expression, `(freq / 50 / mult) * mult`, rather than
  Cog's `ceil(freq / 50)` — those agree at speed multipliers 1, 2 and 3 and
  disagree by two frames at 4, where Cog re-reads the tail of the previous tick.
  And seeking renders into a discard buffer instead of stepping the sequencer
  alone, so the filters and envelopes arrive at the seek point with the history
  they would actually have.

  **Some modules are simply louder than full scale**, and that is the format
  rather than the port. The mix gain is a per-file field, the nominal divisor is
  1 << 24, and over a forty-module sample the median peak is 0.52 with three past
  1.0 and the loudest at 1.82. Cog divides by the same number and produces the
  same floats. Clamping in the decoder would throw away headroom the float format
  exists to carry, so it does not — but a listener meeting one of those modules is
  meeting a clipped one, and a preference along the lines of `HalveDsdVolume` is
  where that would be answered.

- **AdPlug**, the largest of the decoders Cog has and this did not: around
  forty DOS-era AdLib and OPL2 formats on an emulated chip.

  Two overlay ports rather than a `vendor/` directory, because both have a real
  upstream to pin — `kode54/adplug` at the commit Cog's `.gitmodules` names, and
  `adplug/libbinio` beneath it. Each carries its own `CMakeLists.txt` for the
  reason libsidplayfp's does, and it was a smaller job than that one: nothing
  under AdPlug's `src/` includes a `config.h` at all, so the replacement is a
  source list, one generated header and two definitions. libbinio's own
  CMakeLists exists and cannot be used — it installs nothing, and its
  `configure_file()` writes a generated header back into the *source* tree.

  **The song database is compiled in.** Most of these formats carry no title,
  no author and no length; AdPlug's answer is a CRC-keyed database shipped as a
  separate repository, which Cog loads from its plugin bundle. There is no
  bundle here and there are three platforms, so `adplug.db` is turned into a
  byte array by CMake and read through libbinio's memory stream. 7.8 KB, no
  install step, no search path, and no failure mode where the database is
  missing and the symptom is a playlist of filenames.

  **`.raw` is why the priority matters.** Cog runs AdPlug at 0.5 against a
  default of 1.0 and a vgmstream of 0.0 — above the catch-alls, below everything
  dedicated. That ordering is load-bearing: an AdLib Rdos capture and a
  headerless PCM dump share the extension, vgmstream accepts anything under it,
  and before this landed `LAME intro tune for Xerox of INC.raw` played as noise
  with nothing to say it had gone wrong. This tree's catch-alls sit at 0.5
  rather than 0.0, so the same *relative* order is 0.75 here. `.s3m` is the same
  argument the other way — OpenMPT keeps it, one notch above — and both are
  pinned by tests, because a wrong number here produces audio rather than an
  error.

  **The file provider is the half of the port with the work in it.** AdPlug has
  no open-this-buffer entry point: `CAdPlug::factory()` takes a filename and a
  `CFileProvider`, and walks its whole player list asking each in turn. Five of
  those players reach for a *second* file beside the first — KSM's `insts.dat`,
  ROL's instrument bank, and the ones in adtrack, mid and mus — by rewriting the
  last component of the name they were given. So the name handed in has to
  survive that rewrite and come back as something openable, which is why it is a
  percent-decoded URL rather than a path, exactly as in Cog.

  That is also where the one real bug was, and the corpus is what found it.
  Re-encoding with `percentEncodePath()` escapes the colon in `file:`, which
  parses as nothing — so every Sierra SCI file in the corpus failed to open with
  its instrument bank sitting next to it, 120 of them, while all thirteen other
  format families worked. The fix holds the scheme back and encodes only what
  follows.

  **Empty subsongs are left out of the playlist**, on the same reasoning as
  Hively's duplicates. Westwood's ADL is a bank of slots rather than a list of
  songs: Dune II's `DUNE20.adl` declares seventy-four and exactly half are zero
  seconds long. Cog offers all seventy-four. Asking `songlength()` per subsong
  costs a few milliseconds for the whole file and turns 74 rows into 37.

  Of 1,044 corpus files, 1,027 open and expand to 1,988 playlist rows. The
  seventeen that do not are extensions AdPlug does not claim — the `.003` SCI
  patch banks, which are companion files rather than tracks, and ten Westwood
  `.ad_` variants of a format it claims only as `.adl`.

  **One trap that is not AdPlug's and cost the most to find.** Its player table
  is a `std::list` of objects holding strings, filled by a dynamic initialiser
  in its own translation unit — so asking the library which extensions it plays
  is unsafe before `main`. Six test files initialised a namespace-scope
  `const bool` by calling `registerAllCodecs()`, which had been harmless until a
  codec's registrar read another unit's globals; the suite then segfaulted at
  startup with no output at all. They are functions now. There is no working
  around it in the codec: an unconstructed `std::list` has no state that can be
  checked.

- **`.dsf` and `.dff`, the containers DSD ships in.** The decoding had been
  here since the DSD work landed — `vendor/dsd2pcm` decimating, one filter per
  channel ahead of everything else — and only a `.wv` could reach it.

  **The plan for this was wrong, and finding out took one command.** It said to
  do this inside `codecs/ffmpeg`, matching `AV_CODEC_ID_DSD_LSBF` and handing
  the packets on untouched, which is what Cog does. **FFmpeg has no DSDIFF
  demuxer.** It has `dsf` and nothing for `.dff`; Cog's FFmpeg plugin claims
  `dff`, `dsdiff` and `wsd` anyway, which is a claim its demuxer cannot honour.
  So half of this needed a reader written here whatever was decided — and with
  that true, `XPCOG_WITH_FFMPEG` being **off by default** settled the rest:
  putting `.dsf` behind it would have made one container depend on a large
  optional dependency while its sibling did not.

  So `codecs/dsd` reads both. They are a header and a run of bytes each, the
  one convention that matters lives in one file, and the codec has no external
  dependency at all.

  **The two things that had to be right are invisible when they are wrong.**
  DSDIFF stores its bytes interleaved and most-significant-bit first, which is
  what `dsd2pcm` wants, so it feeds straight through. DSF stores them
  least-significant-bit first in per-channel blocks of 4096, so both have to be
  undone in the same pass. Get either wrong and nothing errors: a one-bit stream
  read backwards is still a legal one-bit stream, and it plays — as a rasp.
  Reading blocks as interleaved does the same. Neither is something a test
  asserting "audio came out" can fail on, and the level after decimation turns
  out not to separate them either, which was checked rather than assumed.

  **What separates them is a coincidence in the fixtures.** A DSF and a WavPack
  of the *same* recording were sitting beside each other, and WavPack's DSD path
  is already verified — so it stands as a reference for the bytes a DSD decoder
  should produce, and bit order becomes an equality instead of a listening
  judgement. The two decode identically from the first byte and identically
  again after a seek to a deliberately non-block-aligned position. Removing the
  bit reversal, or reading the blocks as interleaved, trips exactly those two
  assertions and nothing else.

  DSDIFF has no such reference here, and its correctness rests on a simpler
  layout and on its header having been read against a hand-parse of the
  container. If a `.dff` and a `.wv` of one recording ever land in the same
  folder the comparison picks them up with no change.

  **Three smaller things.** DST-compressed DSDIFF is declined rather than played
  — it is losslessly compressed DSD and needs a decoder of its own, and the
  `CMPR` chunk says which it is. DSF's final block is zero-padded past the stated
  sample count, and a DSD zero byte is not silence but full-scale negative, so
  the padding is clamped away rather than played as a click. And `wsd` is not
  claimed even though Cog claims it: it is a third container again, and claiming
  an extension whose layout has never been read against a real file is how a
  decoder comes to play noise confidently.

  **`.dsf` means two unrelated things**, and both are now in this tree: Sony's
  DSD Stream File and Sega's Dreamcast Sound Format, which `codecs/sdsf` has
  claimed since M6. Neither carries a priority. Each recognises its own magic
  and declines the rest, so the registry moves on — the rule that settled
  `.ahx` between Hively and vgmstream, and `.mus` between MIDI and SID before
  it. Checked against a real file of each rather than reasoned about.

  One pre-existing test was wrong and had never run: it pinned the DSD byte rate
  to 352,800 or 705,600, which is DSD64 and DSD128, and the fixture is DSD256.
  It asks for the family now.

- **Organya**, Cave Story's music format, and the first decoder here that is not
  a library at all.

  There is nothing to vendor and nothing to package: the whole player is four
  hundred lines, and Cog carries those four hundred lines inline in
  `Plugins/Organya/OrganyaDecoder.mm`. It is Joel Yliluoma's, written against
  NX-Engine, and it defines the format as much as any specification does — the
  note-to-frequency constant, the 4e-6 master volume and the Lanczos-2 window on
  the wavetable lookup are all choices that player made and every Organya
  listener has since heard. So [`codecs/organya`](../codecs/organya) keeps the
  arithmetic exactly and changes everything around it.

  **The data is compiled in.** A hundred melodic waveforms (`wavetable.dat`) and
  six PixTone parameter sets the percussion is synthesised from (`fx9*.pxt`) are
  Pixel's, and Cog looks them up through `NSBundle` at startup. 34 KB turned into
  byte arrays by CMake removes an install step, a search path, and the failure
  mode where the data is missing on somebody's machine and the symptom is a song
  with no drums — the same arrangement, for the same reasons, as the AdPlug
  database. The files stay in `data/` as the upstream artefacts, and the drum
  table looks each one up by the number in its name, so adding a drum is
  dropping a file in.

  **Seeking is exact, and that is the entry's one real idea.** A sequencer has no
  random access, so the usual answers are to replay the gap (slow) or to jump and
  lose every note still sounding (which is what Cog does — `cur_beat` is assigned
  and the first seconds after a seek are a different arrangement). But a track's
  state after a beat is only *phase advanced by the sample count* and *remaining
  note length reduced by the same*, and neither depends on the samples that came
  out: the mixer reads the waveform and never writes back to it. So `renderBeat`
  takes a null pointer and does the same arithmetic with the audio thrown away
  before it is computed rather than after. The test asserts audio after a seek is
  **bit-identical** to the same audio decoded straight through, which is only
  sayable because the two paths share one line.

  **The length agrees with the audio, which Cog's does not.** The format counts
  beats in whole milliseconds and the mixer renders them in whole samples, and
  that conversion truncates. Cog derives the track length from the milliseconds
  while rendering from the samples, so the two drift by half a sample per beat on
  any song whose beat is not a whole number of frames — 36 frames on the
  synthetic fixture, and it grows with the song. Here the length is beats times
  samples-per-beat.

  Verified against Cog's player rather than against itself: its `namespace
  Organya` was lifted out of the `.mm` with only the file I/O replaced, and over
  forty of the corpus's 247 songs the largest sample difference is 4.8e-7 —
  float rounding from computing the phase rather than accumulating it, which is
  the more accurate of the two. Peaks over unity are common (median 0.95, sixteen
  of forty past 1.0, loudest 1.62) and are the master volume rather than the
  port, exactly as with Hively.

- **Syntrax**, through libjaytrax — Reinier van Vliet's tracker for DOS and
  Windows, descended from the Amiga's Mugician.

  The replayer is [`vendor/syntrax`](../vendor/syntrax) rather than an overlay
  port, on the same rule as Hively: upstream is an untagged Mercurial repository
  on Bitbucket with no build system to package, and Cog's copy has grown
  `jxsfile_readSongMem` (upstream reads a path with `fopen`, which is no use to a
  decoder handed an archive member), `jaytrax_getLength`, `absPosition`, and a
  sinc interpolator. Take those away and there is no decoder.

  **A URL fragment could read past the end of an array.**
  `jaytrax_changeSubsong` bounds-checks with `subsongnr > nrofsongs`, which lets
  a number *equal* to the count through — and `subsongs[]` holds exactly that
  many pointers. Cog takes the fragment straight off the URL with no check of its
  own, so `something.jxs#3` on a three-subsong module is an out-of-bounds read.
  Clamped in the decoder rather than patched upstream, so the vendored replayer
  stays comparable to Cog's copy; the test for it reproduces the crash when the
  clamp is removed.

  Seeking renders and discards for the same reason Hively's does:
  `jaytrax_renderChunk` accepts a null buffer and advances the sequencer without
  mixing, and the mixer is where voice sample positions, synth phase, the echo
  delay lines and the declick overlap buffer all live. The bit-identical
  assertion holds here too, and it says a second thing by accident — the seek
  leaves the decoder mid-chunk relative to a straight decode, so the replayer's
  output does not depend on how the request is divided up.

  Two smaller ones. `jaytrax_getLength` gives up after thirty minutes and answers
  -1, which Cog adds the fade to and reports as a track of negative length; here
  that falls back on `SynthDefaultSeconds`. And a one-subsong module stays one
  playlist row rather than becoming `something.jxs#0` — a fragment carrying no
  information on a row that no longer matches the file the listener dragged in.

- **Shorten**, which turned out to be a question about a number rather than
  about a decoder.

  Cog carries `Frameworks/Shorten` for this: xmms-shn, about six thousand lines,
  whose reader spawns a decoding thread, feeds a ring buffer, and takes a
  *filesystem path* — so Cog's own plugin refuses any URL that is not `file://`,
  and a `.shn` inside an archive does not play. FFmpeg has demuxed and decoded
  shorten for years, through an `AVIOContext`, and this build already links it.
  So `.shn` is one line on `codecs/ffmpeg`'s extension list, and the decoded
  audio is bit-identical to what the FFmpeg CLI produces.

  **What FFmpeg does not give is the length.** Shorten states it only in the WAV
  header it wraps — the first command in the stream is `FN_VERBATIM` carrying the
  original RIFF bytes — and FFmpeg's demuxer does not read that header, so a
  `.shn` opened with no duration at all: 0:00 in the playlist and no scrub range.
  [`codecs/common/ShortenHeader`](../codecs/common/ShortenHeader.hpp) recovers it
  from the first kilobyte, which means implementing enough of the bitstream to
  reach the first command — a Rice/Golomb reader and six header fields — and then
  a plain RIFF walk. About a hundred lines that decode nothing.

  The tests write their own `.shn` headers, because the encoder is the same
  twenty lines as the decoder, so every case including the rejections runs without
  a fixture. Two things were found by doing it that way: the file type field names
  the *sample* format (`TYPE_S16LH`) and not the container, so gating on
  `TYPE_RIFF_WAVE` rejected every real file — xmms-shn does not test it either,
  it parses whatever the verbatim chunk turns out to hold. And running off the end
  of the one-kilobyte window is ordinary rather than an error, since what follows
  the header is audio; the first draft treated it as failure and lost the length
  on any file whose header ended near the boundary. The recovered length matches
  the `.ape` and `.tta` copies of the same recording to the frame.

- **libvgm**, the last of the decoders Cog has and this did not, and the largest
  in reach: around fifty emulated sound chips behind four formats.

  A `.vgm`, `.s98`, `.dro` or `.gym` is not a music file in the ordinary sense
  and not a tracker module either. Each is a timestamped log of everything that
  was written to a sound chip's registers, so playing one means emulating the
  chip and feeding it the writes at the right moments. That is why one library
  covers a shelf of consoles: the YM2612 in a Mega Drive, the SN76489 in a
  Master System, the OPL family, the SCC, the C140, the Namco WSG.

  [`ports/libvgm`](../ports/libvgm) pins ValleyBell's library at the same commit
  Cog ships prebuilt in its `ThirdParty/libvgm` (867223e, recorded in that
  directory's README). Upstream has no tags at all, so a commit is the only thing
  to pin, and taking Cog's means the emulator revision is the one Cog's listeners
  have been hearing. It exports a proper CMake config package, so unlike most of
  the overlay-ported libraries here there is no target to assemble by hand --
  four of its six build options are off because they build *programs* rather than
  libraries, plus `BUILD_LIBAUDIO`, which is an output backend this already has.

  **The priority is the interesting part, and testing it taught me what it does
  not do.** Every extension is already claimed: `.vgm` and `.vgz` by both
  Game_Music_Emu and vgmstream, `.gym` by Game_Music_Emu, `.dro` by AdPlug and
  vgmstream. Unlike `.ahx` or `.mus`, content cannot settle it, because all of
  them genuinely read these files -- they just read fewer chips. So 1.25, which
  is Cog's number. What sabotaging it showed is that at the *default* priority
  libvgm still wins, because ties break by registration order and
  `codecs/CMakeLists.txt` happens to enter this directory before gme's. Below the
  catch-alls, a Mega CD VGM opens as Game_Music_Emu's "Sega MegaCD / SegaCD"
  instead. The number is insurance against an ordering nobody chose, and the
  comment in the codec says so rather than claiming more.

  Cog gets the same effect a different way: its container appends `#0` to every
  URL, with the comment "these are included so they can override AdPlug and
  VGMStream" -- a fragment carrying no information, on a format with no subsongs,
  doing a priority's job. There is no container here at all.

  **The length is Cog's other bug in this plugin.** Cog reports
  `Tick2Second(GetTotalTicks())`, which is one pass through the file and nothing
  else, while `PlayerA` goes on to play `loopCount` passes, fade over the
  configured seconds, and add half a second of silence. On a looping VGM -- which
  is most of them -- its playlist shows roughly half the time the track takes.
  `GetTotalTime()` with the loop, fade and silence flags is the number PlayerA is
  actually working to, and the test asserts the frames delivered equal the frames
  reported.

  **Verified against libvgm's own renderer.** `vgm2wav` is one of the programs
  the port turns off; built separately from the same source and run at matching
  settings, its output is **byte-identical** to this decoder's across all 63 VGM
  files in the corpus -- 47 MB apiece on the longest -- with exactly the extra
  half second of trailing silence this configuration adds and vgm2wav's does not.
  That covers the render loop, the chunking, the loop count, the fade and the
  24-bit packing in one comparison. It is recorded here rather than as a test,
  because a test that shells out to a tool nobody has is a test that always skips.

  **The OPL4 sample ROM ships, as a binary rather than as source.**
  `yrw801.rom` is the 2 MB Yamaha wavetable the YMF278B plays its sample-based
  instruments from. Cog carries it as a 14 MB header of one byte per line; here
  it is `codecs/libvgm/data/yrw801.rom` and CMake turns it into an array at build
  time, the same arrangement as Organya's wavetable and AdPlug's song database —
  2 MB in the repository instead of 14, and the same 2 MB in the binary.
  Its licence is Yamaha's and has never been established by anyone shipping it;
  that question is open and is listed with Organya's and AdPlug's under
  "The decoder list, and what it left behind".

  The lookup has a second step Cog has not: a ROM found beside the file being
  played is used when none was compiled in, so a build with `data/` emptied still
  works for somebody who keeps one next to their music. Finding neither is not a
  failure — libvgm warns and renders the chip's FM half, which is most of an OPL4
  track. Nothing in the corpus uses the chip, so what the tests can check is that
  the blob is 2 MB rather than that it sounds right; a truncated or wrong file
  dropped into `data/` is the realistic fault and is what that case catches.

- **A `silence://` track**, which is the smallest thing in this milestone and the
  one whose purpose is least visible from its code.

  Nothing in Cog's interface offers to insert a gap. The two places that build
  one of these URLs are both failure paths: `PlaylistEntry.m`'s `urlForPath()`
  when an entry has no path at all, and `BufferChain.m` when a source will not
  open. Ten seconds of silence instead of a stall -- the playlist keeps moving
  and the listener hears that the track is broken rather than watching the player
  stop.

  Neither of those is wired here, deliberately: `PlaybackController` answers a
  failed open by moving on and remembering the failure (`failedStarts_`), which
  is a different and mostly better answer than playing a gap. What this adds is
  the piece that makes the other one *possible*, and the thing that lets a Cog
  playlist holding `silence://10` -- which `cogimport` will eventually read --
  play the same thing here.

  It is also the only place in the registry where the MIME lookup is the primary
  path rather than a fallback: there is no extension on `silence://10`, so the
  source's `audio/x-silence` is what finds the decoder. Two differences from Cog:
  fractional seconds work (`-intValue` makes `silence://2.5` two seconds there,
  and nothing Cog writes has a fraction in it), and the track *ends* -- Cog
  clamps the frame count to what is left and then hands back zero-frame chunks
  for ever, which its engine happens to treat as an ending.

- **Writing tags back to files**, on 2026-11-13 as 4.1.0 — the one entry in this
  list that is not port work at all, because Cog never had it. `PluginController
  -putMetadataInURL:` is a stubbed `return 0` and `TagEditorController` is
  commented out whole; what Cog left half-drawn is why the design here starts
  from the file rather than from a format list, because the commented-out
  controller hard-codes its fields and the first question it never had to answer
  is what to do with a name that is not on the list. `docs/TAGEDITOR.md` is the
  plan, with the phase-by-phase detail; three decisions shaped the tree.

  **The probe answers the format question, in the core, once.** A tag editor
  that switches on extension is a switchboard that has to be edited every time a
  codec lands, and gets it wrong anyway: save-ability is a property of the
  concrete container TagLib opens, not of the extension. The same `.wma` family
  differs within itself, and a Shorten file opens in TagLib for reading and
  refuses to save. So the registry gained a write-side descriptor with an
  optional probe — `MetadataCapabilities` says whether the file saves at all,
  then whether arbitrary names survive on their own, whether repeated values do,
  whether cover art does, and whether the result is a lossy representation of
  what was typed. The tag editor asks it per file and puts its answers
  on the individual rows, which is where a promise like "this format keeps only
  the first value" belongs. It is a policy decision that nothing here blocks:
  `writable` gates whether editing is offered, the rest only annotates. The
  probe does I/O, so the frontends cache it per playlist row.

  **Reading merges across claimants; writing picks one.** Deliberate asymmetry
  with `readMetadata`. Several readers describing one file is additive; several
  writers rewriting one file's tags in sequence is a fight where the last one
  silently wins after the others did work nobody asked for, so `writeMetadata`
  walks claimants in descending priority and the first that probes writable and
  reports success ends it. URLs with a fragment are rejected there, before any
  writer runs: one that reached for `localPath()` on `album.cue#3` would get the
  `.cue` text file and replace its track listing with ID3 frames. Rules with that
  shape live in the registry so no codec has to remember them.

  **The editor's model is in `uicore`, the write policy is in the session.**
  `TagEditorModel` is toolkit-free — promoted fields, alias chains, rows for the
  names a file carries, rows for names it does not, and the per-row notes — and
  both frontends are thin renderers over it. `Session::editTags` turns playlist
  ids into files, deduplicated by URL, because the same file twice in a playlist
  is one write; fills `MetadataWriteOptions` from settings (`stripExisting` *is*
  the replace/merge choice, `id3v2Version` comes from a new `--- tags ---` group
  in `settings.def`); and reloads what it wrote, so the columns show the file's
  new contents rather than the dialog's intentions. `PlaylistEntry::fullTagMap()`
  is what lets a save carry along every name the file has that the dialog never
  showed.

  **A save normalizes the standard fields' spelling, and that is the one thing
  it does not carry along.** TagLib folds the frame IDs it owns and hands every
  other name back verbatim, so a merge that only named `albumartist` would leave
  the file's own `ALBUM ARTIST` beside it; and for a field the listener cleared
  the stale alias is worse than a duplicate, because `applyMetadata` reads its
  alias chains canonical-first — the retired spelling is what reads back next
  time, and the clear never sticks. `buildChanges()` therefore names each touched
  field's losing spellings as empty value lists, which the writer reads as
  deletes: editing a field retires `album artist`, `recording_date`, `tracknum`
  and the rest of its chain, while names nobody touched keep the spelling their
  file had. A single file's write replaces the whole block, so it normalizes
  whatever the listener did — including `unsyncedlyrics`, the name the lyrics row
  writes, which the lyrics pane then puts ahead of a sidecar `.lrc` as soon as
  what was typed parses as `.lrc`.

  **What the writer knows, it knows from probing.** The semantics in
  `codecs/taglib/TagLibWriter.cpp` were settled by running TagLib 2.3.2 against
  real fixtures of every container it opens, not by reading its documentation,
  and two of the findings are not guessable:

  - `File::setProperties()` replaces the whole tag, so a merge write reads
    `file.properties()` first and lays new values over it. That read is also
    where the case-insensitivity bite is: TagLib hands names back **uppercased**,
    so a merge that erases by exact key writes `GENRE` a second time beside
    `genre` instead of replacing it. The idempotence of two merge passes is a
    test case, not an assumption.
  - MPEG, WAVE, DSDIFF and friends fuse the tag types they hold on read —
    `properties()` returns ID3v2 merged with APE and ID3v1. A rewrite that
    replaced only the ID3v2 block would read back the stale ID3v1 or APE as
    though it were the new tag, so those families save with `StripOthers`;
    MPEG's plain `save()` also mints an ID3v1 copy of the ID3v2 it just wrote,
    which `DoNotDuplicate` stops. Cover art needs the same explicitness from the
    other direction: `setProperties` alone leaves an existing picture block
    untouched in either direction, so clearing it takes an empty `PICTURE` list
    through `setComplexProperties()` — which is why an empty value list in the
    map means "delete this" throughout the write path.

  The tail — ReplayGain writing, `.lrc` sidecar saving, `xpcog-cli tag` — is
  item 6 under "Where to pick up next". Writing to a cue sheet's span or an
  archive member stays out for the reason the probe already gives: there is no
  file to write.

**Then:**

- The rest of M6, itemised under "Where to pick up next" below — that is the
  hand-off list, and it is the one to read first.

  **DSD plays; DoP does not.** The decimation filter is
  [`vendor/dsd2pcm`](../vendor/dsd2pcm) — Sebastian Gesemann's, lifted out of
  `ChunkList.m` where Cog keeps it inline — and `AudioConverter` runs one
  instance per channel ahead of everything else, for the same reason HDCD lives
  there: it is stateful across chunks, so it cannot go in the stateless sample
  conversion. WavPack reports the format (`OPEN_DSD_NATIVE`), and a `.wv` of
  DSD128 arrives at 705,600 Hz with one byte per channel per frame, which the
  filter turns into one float each and the resampler takes to the device.

  Keeping the *byte* rate rather than the 5.6 MHz bit rate is the decision that
  makes the rest ordinary: duration, seeking and the frame arithmetic
  everywhere else stay true, and only the sample format says DSD. Cog instead
  reports the native rate and multiplies its frame counts by eight.

  **The device cannot run at that rate, and that took a second pass to find.**
  The engine opens the device at the first track's rate, which is right for
  every PCM file and impossible for DSD: miniaudio refuses anything above
  384,000 Hz, so `play()` returned false and the track was silent with nothing
  said. The answer was in Cog all along — its output keeps the *device's* format
  and resamples everything into it (`OutputCoreAudio.m`,
  `-outputFormatForInputFormat:`), raising the rate only for a DoP carrier the
  device has confirmed. So the engine now asks the output what it can run
  (`IAudioOutput::supportsSampleRate`) and falls back to the device's own rate.
  Asking rather than assuming is what keeps miniaudio's ceiling out of the
  engine, which matters because miniaudio is temporary.

  DoP — packing DSD back into 24-bit PCM frames with 0x05/0xFA markers so a
  capable DAC can play the bits untouched — is written in `ChunkList.m` and is
  **not** ported, because there is no device here to verify it against. A DoP
  path that has never locked a real DAC is a guess with a test around it.

  Still to come on the decoder side: `.dsf` and `.dff`, which Cog reads through
  FFmpeg's raw DSD packets rather than its DSD decoders (`FFMPEGDecoder.m:259`)
  — the same one-bit stream, arriving from a different container.

- **Choosing the output device, and taking it exclusively.** Half of it existed
  already — `IAudioOutput::devices()` enumerated and `Config::deviceId`
  selected, and nothing ever set it — so what this added is a preference, a
  picker, and the rule that turns a stored choice back into a device.

  That rule is Cog's (`Preferences/OutputsArrayController.m`): match on id, then
  on name. Not redundancy — a USB interface that has been unplugged and put
  back, or a machine that has rebooted, can present the same hardware under a
  new id, and matching on id alone drops the listener onto the laptop speakers
  without a word. A choice that matches nothing plays on the default device and
  is deliberately *not* rewritten, so plugging the device back in restores it.
  `resolveOutputDevice()` is that rule with nothing else in it, so it is tested
  without a sound card.

  Exclusive mode has **no Cog counterpart** — Cog is CoreAudio only and offers
  no hog mode. It is asked for rather than demanded: WASAPI grants it only when
  nothing else holds the device, a backend without the concept returns
  `MA_SHARE_MODE_NOT_SUPPORTED`, and falling back to sharing is a better answer
  than refusing to play. `exclusiveHeld()` reports what was actually granted.

  Both are read when the device is opened, which is when a track starts. That
  used to mean changing either restarted the track; it now moves under the
  running stream instead — see the next entry.

- **Switching the output device without restarting the track.** Cog
  reconfigures its AUHAL under the running stream. This stops one device and
  starts the next, which is a gap of however long the driver takes to open
  rather than however long the file takes to re-open, decode and seek.

  What makes the cheap case cheap is that **nothing is thrown away**. Both rings
  hold float32 already converted for the format the device is running, so a
  device that will run that same format simply takes them over and resumes at
  the next sample. Whether it will is checked rather than assumed:
  `startDeviceForSwitch()` compares `negotiatedFormat()` against the running one
  and reports which of the two happened, because queued audio at another rate is
  queued audio at the wrong pitch.

  **A device that answers differently is followed anyway**, at the cost of that
  queue. `adoptDeviceFormat()` re-points the converter and the DSP chain at the
  negotiated format, every recorded frame count is rescaled to it, and the
  decoder is rewound to the frame the listener last heard — so the queued audio
  is *played again* rather than skipped, and the gap becomes a driver open plus
  a seek instead of a driver open. The track is still never re-opened. What that
  needs is somewhere to rewind to, so `canFollowFormatChange()` says no to a
  stream that cannot seek and to a gapless seam already queued, whose audio
  belongs to a track the decoder has moved past; both fall back to
  `Delegate::outputSwitchFailed()`, which is what used to happen for every
  format change.

  Two things had to move for that. The DSP chain is prepared for a format and
  the pump reads its width once per pass, so the pump is **parked** at the top of
  its loop while the chain is re-prepared (`parkDsp()`) — and parked *before* the
  old device stops, because a pump blocked writing into a ring nothing drains
  never reaches the top of its loop to stop at. And the feeder can now come round
  a second time (`pumpTrack()`): decoding outruns playback so far that the feeder
  spends most of a track in the drain wait with the decoder already at end of
  stream, and a rewind there puts material back in front of a decoder nothing was
  reading. Without the way back, a switch during the last seconds of a song cut
  the song short — silently, and only visible as a capture that stopped early.

  **The clock is the whole difficulty, and it was not where it looked.**
  `framesPlayed()` counts from zero at every device start, and every position
  the engine records — seam positions, the seek base, `framesWritten_` — is an
  absolute count measured against it. The obvious fix is to re-base all of them
  at the switch. The one actually taken is a single number, `deviceFramesBase_`:
  what earlier devices delivered, added to what the current one reports. Nothing
  else in the engine ever learns that the device changed.

  It has to move *with* `framesPlayed()`, though, and that is the second half.
  Both are read under `seamMutex_`, and the switch holds that lock across the
  stop and the start — so a reader sees the pair before or after and never half
  way. Read outside it, a position poll landing mid-switch pairs the old base
  with the new zero and reports the track as having jumped back to its
  beginning. The cost is that a position poll blocks for as long as the driver
  takes to open, which is a UI tick waiting on a device the user just asked for.

  **No fade, and that is not a compromise.** `pause()` and `stop()` fade because
  they end in silence. This does not: the waveform stops and continues from the
  very next sample, so there is no step in amplitude to cover. Fading out and
  then starting the new device would *add* one — `IAudioOutput::start()` resets
  the transport gain to unity, so the audio would resume at full volume
  immediately after having been faded to nothing. A fade on both sides needs a
  way to start a device silent, which the interface does not have and does not
  need for anything else.

  Two failures, and neither may be silent. A device that will not open, or one
  that negotiates a format the stream cannot be moved into, puts the stream back
  on the device that was playing and reports
  `Delegate::outputSwitchFailed()`; `PlaybackController`
  answers that by re-opening the track and seeking back, which is what used to
  happen every time. And if the old device will not come back either — the
  hardware gone mid-switch — the transport ends, because the feeder's three
  "wait for the buffers to empty" loops are each a wait for something that
  cannot happen once nothing is draining them. That one deadlocked before it had
  a test.

  **Two defects came out of writing the tests rather than the code**, and both
  were inaudible. A device change requested during an ordinary song was never
  serviced at all: decoding runs hundreds of times faster than playback, so a
  track shorter than the deep ring is fully decoded within moments of starting
  and the feeder spends nearly its whole life in the drain-out loop, which did
  not look at the request. And `OfflineOutput`'s exit drain read until the ring
  ran dry, which is only the same thing as "take what the feeder left behind"
  when the feeder has already been joined — true at the end of playback, false
  for a device stopped mid-track, where it is a race against a thread still
  writing. One run of it swallowed nearly a second of the next device's audio.

  **The fallback was already broken, which is why it is now tested.**
  `reopenOutput()` read the position, called `playTrack()` and then `seek()` —
  but `requestStart()` is asynchronous and `seek()` declines while a start is in
  flight, so the seek was a call that quietly did nothing and every device change
  sent the track back to its beginning. The position is carried through the start
  now and applied in `finishStart()`.

Milestone 1's narrow format scope was a fastest-path-to-execution choice, not the
destination. The architecture is sized for full Cog parity throughout: if adding a
decoder ever requires a refactor, the design has failed.

### Where to pick up next

Written to be picked up cold, on another machine, by someone who has not read the
rest of this file. Ordered by what each one is worth, not by size. Everything
here is reachable from a clean checkout — `cmake --preset <platform>-debug` and
the asset variables in `docs/BUILDING.md` are the whole setup.

**Re-ranked since the last revision.** The decoders were item 5 and are now done,
which promotes `cogimport` to the top: with every format Cog plays now playing
here, the thing standing between this and a player a Cog user can actually move
to is their library, not their files.

**Re-ranked again on 2026-08-23.** Items 8 and 9 are both closed -- 9 turned out
to be a confirmed bug in the shipping default configuration rather than the open
question it was filed as, and is fixed. HRTF is deferred, which moves scrobbling
to the top of item 6. What is left on this page is `cogimport`, scrobbling, and
work that is blocked on hardware or fixtures rather than on effort.

**Two of these are blocked on hardware rather than on effort**, and it is worth
knowing which before picking one up cold. Item 1's remainder needed a Mac and
is closed by 2.0.0 (below); item 5 needs a DoP-capable DAC, because a DoP path that has never
locked a real device is a guess with a test around it. Everything else on this
list — items 3, 6, 8 and 9 — is reachable from a clean checkout on either
platform. If you have no DAC, start at item 6.

**1. `cogimport` — done, apart from the macOS convenience.**

**Updated 2026-08-24 (again).** The reader landed, and so did everything that
turns what it reads into a playlist: `cogLibraryToPlaylist()`,
`mergeCogStoreData()`, `applyCogPlayCounts()`, and a **File > Import from Cog...**
item that drives them. 34 tests, on every platform, against the fixture store.

Three things are worth carrying forward from doing it.

**The picker is the primary path, not the fallback.** The entry below argued
that finding a Cog installation automatically was the real feature and a file
picker was what you did without a Mac. That is backwards, and the entry's own
platform note says why without noticing: an import is only worth having on the
machine somebody is moving *to*, which is a PC as often as not, and there the
store arrived by being copied. Auto-discovery is a convenience for the one
platform Cog runs on, and it belongs on top of the picker rather than instead of
it.

**The merge direction is the part that needed tests.** A scan and a store
disagree, and which wins is per-field: the scan wins on everything it
established, because it read the file, while the store supplies what a file
cannot say about itself -- the queue, the shuffle order, where the session had
got to -- and fills the gaps where a scan found nothing. Getting it backwards
replaces a correct duration with a stale one, or a file's own ReplayGain with
Cog's copy of it. Neither is visible: the wrong number is still a plausible
number. That is why `mergeCogStoreData()` is in core with six tests on it rather
than inline in `MainFrame`, where it started.

**Matching is by URL, never by index.** A scan does not answer one-for-one --
it drops what it cannot open and expands what turns out to be a container -- so
the two sequences are different lengths and an index pairs a row with somebody
else's ReplayGain.

**The macOS half that remained** -- finding
`~/Library/Application Support/Cog/DataModel.sqlite` without being pointed at it,
and resolving `file:///.file/id=` URLs through Foundation -- will not be done:
2.0.0 has no macOS build. `file:///.file/id=` entries are imported and marked as
errors rather than dropped, so a playlist imported off a Mac is never quietly
shorter than the one it came from.

**Original entry, kept for the archaeology it records:**

**Updated 2026-08-24.** The gathering half, which was the part blocked on
hardware, is finished and written up in `COGIMPORT.md` (removed in 2.0.0, with the import): the
schema, the column semantics, the two prunes Cog applies on load, the
NSKeyedArchiver layer over the metadata blob, the sparse-plist shape of the
settings, and synthetic fixtures in `tests/fixtures/cog/`. What is left is
ordinary cross-platform code that can be written anywhere.

Three corrections to what this entry used to say, all of them the same lesson as
item 9:

- **The library is `DataModel.sqlite`, not `Default.storedata`.** Cog has two
  persistence layers in its tree -- the hand-written `SQLiteStore` on
  `Default.sqlite`, and Core Data on `DataModel.sqlite` -- and only the second
  exists on a current installation.
- **The schema is flat.** The warning about relationships reaching SQLite as
  integer foreign keys into tables named after nothing is generic Core Data
  lore, and none of it applies: there are no relationships at all. Every join is
  a soft one on a string.
- **The defaults mapping is a filter, not a translation.** `NSUserDefaults`
  persists only what differs from what was registered, so a real plist holds a
  handful of keys, and the ones XPCog shares are already identical by name and
  range because `settings.def` kept Cog's spellings for this.

The macOS-only claim survives, for better reasons than "that is where Cog runs":
`ZSANDBOXTOKEN` holds security-scoped bookmarks, and entries can hold file
reference URLs that resolve by inode. Both are about reaching the *files*.
Reading the store is portable SQLite, so the reader belongs in `core/` and can
be tested on every platform.

**Original entry, kept for the part still true:** Reading an existing Cog
installation — its playlists, its SQLite library, its defaults — is the
difference between a port and something a Cog user can switch to. Core already
has the plist reader and writer that Cog's XML playlists need, and
`codecs/playlists` already parses that format, so the missing pieces are the
SQLite schema and the defaults mapping. Cog's library lives in
`~/Library/Application Support/Cog/Default.storedata` (Core Data, so the schema
is not one a person would have designed) and its preferences in
`~/Library/Preferences/org.cogx.cog.plist`. Note that `silence://10` can appear
in a Cog playlist and now plays here, which was the point of porting it.

**Why the platform note is part of the item rather than an aside.** The
deliverable runs everywhere — an import is only worth having on the machine
someone is *moving to*, which is a PC as often as not — but the *work* is
archaeology against a real Cog installation, and both artefacts only exist where
Cog runs. A Core Data store is not a schema anyone wrote down: entity and
attribute names reach SQLite mangled (`ZPLAYLISTENTRY`, `ZURL`), relationships
are integer foreign keys into tables named after nothing, and the only reliable
way to learn which column is which is to change something in Cog and diff the
file. Copying a `.storedata` to another machine gives you the bytes without the
program that can still write them, which is the half that answers questions. The
defaults mapping is the same story in miniature: `org.cogx.cog.plist` holds the
values, and what a given key *means* is decided by the pane that writes it.

So: gather on macOS — schema notes, a fixture store, a fixture plist, all three
committed — and the reader itself is ordinary cross-platform code written
anywhere afterwards. Until that happens this item is blocked on hardware rather
than on effort, which makes **item 2 the practical next one on a PC**; the
ranking here is still by what each is worth, not by what is reachable today.

**2. ~~Native output backends, replacing miniaudio~~ — mostly done, and the
entry that stood here was wrong.** It claimed a native WASAPI backend would buy
three things: rates above miniaudio's 384,000 Hz ceiling, event-driven exclusive
mode, and the integer output DoP needs. Checked against the vendored source on
2026-08-23, two of the three were already in hand and the third was one line.

- **Event-driven exclusive mode** — both already there. `MiniaudioOutput::start()`
  has asked for exclusive since the device picker landed, falling back to shared
  and reporting the outcome through `exclusiveHeld()`; and `miniaudio.h:23655`
  sets `AUDCLNT_STREAMFLAGS_EVENTCALLBACK` unconditionally, so its WASAPI path has
  always been event-driven.
- **The integer format** — the one real gap, and now closed.
  `IAudioOutput::Config::format` requests a device format, `negotiatedFormat()`
  reports what was actually granted, and `convertFromFloat32()` does the exact
  inverse of the conversion core has had since M1a. Verified against real
  hardware, which granted S24 at 44,100 Hz.
- **The 384,000 Hz ceiling** — not a device limit but a clamp on what
  *enumeration reports* (`miniaudio.h:25552`), in our own vendored copy. It is
  only in the way of DSD256 DoP at 705,600 Hz; DoP64 and DoP128 are 176,400 and
  352,800, both inside it. Two enum lines when something needs them, and a patch
  against vendored source to carry from then on, so not yet.

What survives of the item: `IAudioOutput` is still the seam, and the three
questions a backend answers for itself — `supportsSampleRate()`,
`preferredSampleRate()`, `exclusiveHeld()`, now joined by the negotiated format —
still belong there rather than in the engine. The DSD failure recorded above is
what happens when a backend's limit leaks upward.

A *second* backend behind the same seam is still worth having for something
miniaudio genuinely lacks, and the honest examples are ASIO and WDM-KS rather
than anything on the old list. PortAudio would supply both; the catch is that
Steinberg's ASIO SDK is not redistributable under this project's licence, which
is why vcpkg gates it behind a feature.

**The lesson is the reason this entry is kept rather than deleted.** A roadmap
item is a claim with a date on it, and this one aged out quietly while the code
underneath it improved. Read the source before acting on one.

**3. What is left of switching the output device live.** The switch itself is
done — `AudioEngine::switchOutputDevice()` moves the running stream and keeps
both rings where it can, and the entry under "Then" above says how. What is
left:

- ~~**A device at another format cannot take the stream**~~ — **done.** It is
  followed: the converter and the chain are re-pointed, every frame count is
  rescaled to the new rate, and the decoder is rewound to the audible frame so
  the queue is replayed rather than skipped. The hard part named here — a
  gapless handoff having already moved the decoder on to the *next* track, so
  "back to the audible position" would mean re-opening the previous one — is not
  solved, it is *declined*: `canFollowFormatChange()` refuses while a seam is
  queued, and the caller's re-open covers that window. It is a window of a few
  seconds once per track rather than the whole of every format change.

  The unseekable stream is refused for the same reason and stays refused, and
  that one is not a window: live radio has no rewind, and there is no version of
  this that gives it one.

  **Since then the re-open exists after all**, built for a different reason: a
  *seek* arriving in that same window was applied to the next track's decoder,
  so dragging the slider back from the last seconds of a song started playing
  the middle of the one after it. `AudioEngine::reopenAudibleTrack()` is the way
  back — close what the handoff opened, open the audible URL again, discard the
  queued seam, and tell the delegate its read-ahead has to be measured from the
  audible track again (`Delegate::nextTrackAbandoned`). Cog reaches the same
  answer from the other end and says so out loud: `-seekToTime:` calls it "a
  dirty hack in case the playback has finished with the track that the user
  thinks they're seeking into".

  So the format-changing switch *could* now follow the stream across a queued
  seam rather than declining. It still declines, and the reason is no longer
  that there is nowhere to rewind to: a re-open costs a file open and a decode
  from the seek point, which is exactly what a seek already is and is not what a
  device change is supposed to be. Whoever picks that up should measure the gap
  before assuming it is an improvement.
- ~~**`preferredSampleRate()` answers for the default device**~~ — **fixed.** It
  takes the device id now, and `AudioEngine::play()` passes `chosenDeviceId()`,
  which it already had. The parameter is defaulted, so `OfflineOutput` and the
  test doubles that never overrode it did not have to change.

  A parameter rather than remembered state, because the question is asked
  *before* `start()` — there is nothing to remember yet. An id that no longer
  resolves falls through to the default device, deliberately: that is also what
  `start()` does with one, and having the two disagree would mean negotiating a
  rate for a device that was never going to be opened.

  Both halves are covered in `tests/core/test_output_device.cpp`, and the second
  is the one that matters — an empty selection must stay empty, or an
  implementation that always passes *something* would satisfy the first. What is
  still not covered is `MiniaudioOutput` asking the right device, since that
  needs a machine with two of them and a listener; what the tests pin is the
  wiring, which is where the bug was.
- **The gap has never been listened to.** The tests establish which samples came
  out and what the clock said; how long the driver takes to hand over, and
  whether that reads as a seam or as a stumble, needs two real devices.

**4. What is left of the DSD containers.** `codecs/dsd` reads DSF and
uncompressed DSDIFF; see the entry above. Two things it does not do, both
blocked on a fixture rather than on a decision:

- **DST-compressed DSDIFF is declined.** It is losslessly compressed DSD, the
  `CMPR` chunk announces it, and it needs a real decoder rather than a stub. No
  fixture here holds one.
- **`wsd` is not claimed**, though Cog claims it beside the other two. Wideband
  Single-bit Data is a third container and there is no file to read one against.

**5. DoP output.** `ChunkList.m` has all of it: `convert_dsd_to_dop_f32`, the
alternating 0x05/0xFA markers, `reverse_bits8` for putting the payload's bit
order back on the wire. It is not ported because there is no DoP-capable DAC
here to verify against, and a DoP path that has never locked a real device is a
guess with a test around it. Two things to know before starting. The carrier
rates are the DSD rate over sixteen — 176,400 for DSD64 and 352,800 for DSD128 —
so they are *inside* miniaudio's range and the backend is not the blocker. And
the device has to be switched to 24-bit integer output
(`DoPIntegerRenderFormatForDeviceFormat`), because the marker bytes must survive
bit-exactly and a float path that scales or dithers destroys them.

**The integer half is done** (see item 2). Ask for it with
`IAudioOutput::Config::format = SampleFormat::S24` and *check
`negotiatedFormat()` before emitting a single marker* — a device that refused the
request is running in float, and DoP into a float device is not a degraded
result, it is full-scale white noise into whatever is plugged in.
`convertFromFloat32()` is exact by construction and tested at every 24-bit
boundary code, so what remains is genuinely only the encoder and a DAC.

On the DAC: it wants one that does **DoP specifically**, not native DSD, or a
failure cannot be attributed. A device that supports both may quietly take the
native path and tell you nothing. The FiiO JA11 was researched on 2026-08-23 and
fits unusually well for a dongle — "supports DSD up to 128 in DOP mode. Does not
support DSD Native mode", 384 kHz/32-bit PCM, driver-free on Windows 10 and
above, so WASAPI reaches it. Aim at DoP64 first: FiiO's own note that ASIO is
needed "for further DSD DOP128" suggests 352,800 may not be reachable through
WASAPI. Nothing has been bought or tested; this is a starting point, not a
recommendation.

`tests/core/test_audio.cpp` carries a hidden `[.integerdevice]` case that opens a
real device in an integer format. It is the obvious place to grow a rate and
format probe — "does this DAC actually expose 176,400 Hz at 24-bit in exclusive
mode" is the question a datasheet answers unreliably, and plenty of dongles
advertise 384 kHz while enumerating only the 48 kHz family at the top.

**6. The feature tail.** Ranked, because what is left is not equally worth
having. Three of the four are now struck off — scrobbling is done, Rubber Band
is done, global hotkeys are not coming — which leaves HRTF as the one deferral
still standing:

- ~~**Last.fm scrobbling**~~ — **done**, on 2026-08-24, and the entry that stood
  here got one thing wrong. It called the work "self-contained, no toolkit
  involvement". The protocol half is; the credential half is not, and that is
  where the design decision was. See "Scrobbling" below.
- ~~**HRTF**~~ — **deferred**, by decision rather than omission, on
  2026-08-23. Cog's is an impulse-response convolver in the DSP chain, and the
  DSP section above notes where it would sit; the chain already has the shape
  for it and Cog ships the impulse data, so this stays a node and a setting
  rather than an architecture whenever it is picked up.

  Not struck the way global hotkeys is. That one is *not coming* — the OS
  already delivers what it would. This is a "not now": nothing about it has
  been decided against, and nothing has been built that would have to be undone
  to add it. The DSP chain, the settings table and the preferences pane all
  take a new node without being reshaped for one.

  What it costs to defer is one item on the M6 feature list, which is why
  scrobbling moves up to the top of the tail rather than sitting behind it.
- ~~**Rubber Band**~~ — **done**, on 2026-08-24, and then some: the pane it
  had nothing to hold exists as "Pitch & Tempo" with the engine picker, Cog's
  option rows shown per engine, and the two speed sliders that Cog keeps in
  its main window — the transport bar here is full, and a slider that does
  nothing until an engine is chosen belongs beside that choice. Beyond Cog:
  the varispeed engine. See the DSP section above for how the stage fits an
  engine whose chain cannot hold it.
- ~~**Global hotkeys**~~ — **not coming**, by decision rather than omission.
  Cog's Hot Keys pane binds seven shortcuts and all seven are media keys, which
  SMTC, MPRIS and MediaPlayer.framework already deliver through `platform/`. A
  pane of key bindings would be a second way to ask for something the OS is
  already sending.
- **The tag editor's tail** — three things left standing after 4.1.0 shipped the
  write path, all recorded in `docs/TAGEDITOR.md`, none of them architecture.

  **ReplayGain writing.** Reading was item 1 of the survey's "not worth
  porting" list, and it is the natural next thing here: the values a listener
  wants written are the ones `ReplayGainCalculator` already computes, and the
  reader already parses the tags, so this is a store-side feature with both
  ends in the tree. It needs the same honesty the read side has about
  `replayGainSource` — writing to the file and writing to the library are two
  different claims about where the number came from, and only one of them is
  true of a computed value.

  **`.lrc` sidecar saving.** The lyrics pane reads three sources, and the sidecar
  is the only one it can read that XPCog cannot write, which makes it the one
  place where a listener can see a thing the player will not save. Saving it is
  not a tag write: it is a file next to the file, with its own precedence rules —
  see the Lyrics section of `docs/FEATURES.md` for which source wins when, and
  why `lyricsSynced` changes that order.

  **`xpcog-cli tag`.** `info` shows the tags, `codecs` shows the formats, and
  there is no way to write one from the command line. That is worth having for
  its own sake — a batch of files needs a loop, not a dialog — and it is worth
  having as the writer's second caller, since a second caller with no toolkit in
  sight is what keeps `tagwriter` honest about where the policy lives. When it
  lands, chapters ride the same `writeMetadata` overload the editor uses — the
  contract is already there (`docs/CHAPTERS.md`).

  Both of the first two were ruled out of the first version's scope rather than
  deferred by accident, and the reasons are in the plan. So was writing tags to
  a cue sheet's span or an archive member: there is no file to write to, and the
  probe says so rather than half-doing it. REST tag writes stay out for the
  reason `docs/REST.md` already gives — a network peer does not get to write to
  the filesystem.

  **Chapters shipped in 4.3.0**, and they are the one part of the tag editor
  that *is* port work: Cog's editor reads and writes chapters on the same
  TagLib 2.3.2, and XPCog's follow its behaviour — CHAP/CTOC for the ID3v2
  containers, one default edition for Matroska, both the QuickTime track and
  the Nero list for MP4, identities kept across renames, ends derived, the
  title→album retitling of a chaptered file, and the ask/rebuild/keep question
  after a save changes a file's expansion. `docs/CHAPTERS.md` is the plan and
  the record. The deliberate differences:

  - Chapters are a typed side channel (`ChapterList` through optional
    reader/writer functions), never `MetadataMap` values. Cog passes them
    inside the tag dictionary because `NSDictionary` is untyped; XPCog's map
    is the editor's document and persists into the library, and file
    structure does not belong there.
  - The cue-track gate is by extension (`.cue`, `.flac`) rather than Cog's
    `isCueSheetTrack` probe of the base file for a `cuesheet` tag. Equivalent
    in this tree: those are the only containers that fragment those files.
  - Matroska and TrueAudio stay `conservative` for tag promises; chapter
    support is its own capability predicate, not a family promotion.
  - MPEG saves `AllTags` where Cog saves ID3v2-only — a pre-existing
    difference of the write path, which chapters ride either way.
  - A chapter reader in minimp3 itself was considered and deferred: it would
    serve FFmpeg-less builds (MP3 only), and the seek-accuracy investigation
    that should lead it is written up in the plan.

**7. The MIDI leftovers**, all recorded in `docs/MIDI.md`. Two of the three are
now closed and the third is the only one left:

- **An RMID's embedded soundbank is read.** The entry here said
  `midi_processing` does not extract one; it does, and always did — see
  `docs/MIDI.md`. What was missing was the wiring, since XPCog drives the
  synthesisers from the flat event stream rather than through the SpessaSynth
  sequencer that would have loaded it invisibly.
- **`midi.flavor` is not being ported**, by decision rather than omission. The
  reasoning is in `docs/MIDI.md`, along with the correction that it is not the
  dead SCCore-only setting it looks like.
- **A bank ships**, so `midiPlugin` now defaults to `Spessa` as Cog's does.
  The same three files Cog bundles, in `assets/soundfonts`: the 11.2 MB
  `GeneralUserXG-SFeTest.sf3`, the 1.5 MB `GeneralUserGS-Drums.sf3`, and the
  51 KB `tg300b.sflist.json` that names both and remaps XG onto GS. Which one
  plays is asked of the sequence, as Cog asks it — see "Shipping a bank" below.

**8. ~~The one failing test: Loudness `.lds` parses 0 of 25~~ — fixed.**
Diagnosed by kode54 and fixed on 2026-08-23. It was never a parser bug and never
about `.lds` files: `MidiFile::parse()` took an *extension* and handed it to
`ss_midi_load()`, whose second parameter is a **file name**. The library does its
own extension separation.

For every format but one that made no difference, because they are all detected
by sniffing content. Loudness is the exception — an LDS file's first byte is a
version number `<= 2` and nothing else about it is distinctive — so
`ss_midi_is_lds()` gates on the name first:

```c
size_t n = strlen(name);
if(n < 4) return false;             /* "lds" is 3, so: always */
const char *ext = name + n - 4;     /* needs the dot */
```

A bare `"lds"` is three characters and can never match, so the format never
dispatched and every file fell through to `ss_midi_parse_smf()`, which rejected
it. 0 of 25 was not "the parser is bad at these files", it was "the parser was
never called".

Three things worth keeping from it:

- **The parameter is now `fileName`, and `Url::fileName()` exists to supply it.**
  Renaming the parameter is most of the fix: `extension` was a name that made the
  wrong call site read correctly.
- **The test made the same mistake as the caller.** It passed `format.extension`
  where it had the real path in hand. A test that abbreviates its input the way
  the caller does cannot catch the caller doing it — which is why this sat red
  and unexplained rather than pointing at itself.
- **It was mistaken for a parser-quality problem for as long as it stood**, and
  the entry here said to "start at `midi_processing`'s Loudness reader" — a tree
  that had been deleted by the time anyone read it. The suite is green at
  632/632 with `-DXPCOG_MIDI_CORPUS` pointed at a real collection.

**9. ~~An unverified question: is miniaudio resampling behind our back?~~ —
answered and fixed on 2026-08-23. It was.**

Settled the way the entry said to settle it: read the source, then confirm on a
real device. `tools/ma-rate-probe` is the confirmation, committed so the next
person does not have to rebuild the argument.

**The source.** `ma_device_init()` overwrites `pDevice->sampleRate` with the
hardware's rate *only when the caller left it 0* (`miniaudio.h:42543`). XPCog
always sets it, so it survives as the requested rate, and miniaudio builds a
data converter between it and `playback.internalSampleRate`
(`miniaudio.h:42583`). That converter's resampler is
`ma_resample_algorithm_linear` — `ma_device_config_init()`'s default, never
overridden here.

`MiniaudioOutput` then reports `device_.sampleRate` through
`negotiatedFormat()`, which is exactly the field that cannot see the problem.
`AudioConverter` is told the rate matches, correctly declines to resample, and
miniaudio resamples anyway. soxr sits unused one layer up.

**The device.** On macOS with the output at 44,100 Hz:

```
shared     48000 Hz : device=48000  internal=44100   linear resample
shared    192000 Hz : device=192000 internal=44100   linear resample
exclusive  48000 Hz : device=48000  internal=48000   no conversion
exclusive 192000 Hz : device=192000 internal=192000  no conversion
```

**Read that the right way round.** The entry guessed the failure was "44.1 kHz
track on a 48 kHz device"; it is the inverse, and the axis that matters is not
the rates but the *share mode*. Exclusive mode is the one that behaves —
CoreAudio switches the hardware to whatever is asked for, and every rate comes
back native. Shared mode never switches the device, so everything that is not
its current rate goes through the linear resampler. `exclusiveOutput` defaults
to false, which makes the resampling path the shipping default.

It also explains why `supportsSampleRate()` never caught it: `MiniaudioOutput`
does not override the base answer of "anything from 8,000 to 384,000"
(`IAudioOutput.hpp:101`), which is true of the *format* and says nothing about
what the device will run without conversion.

**A second, smaller thing falls out of the same confusion.**
`latencySeconds()` divides `internalPeriodSizeInFrames` — an internal-rate
quantity — by `format_.sampleRate`, the requested one. Whenever the two rates
differ, the reported latency is wrong by their ratio.

**Fixed.** `IAudioOutput::effectiveSampleRate(wanted, deviceId, exclusive)` is
the question that was missing, and it is deliberately not the same one as
`supportsSampleRate()`: that asks whether a rate can be *requested*, this asks
what the hardware will be doing afterwards. `AudioEngine::play()` asks it
immediately after the existing refused-rate fallback and before it builds
anything that has to agree about the rate -- the converter, the chain's
`prepare()`, and both rings, all of which are filled before the device opens.
`switchOutputDevice()` asks the same question for the same reason.

`MiniaudioOutput` answers it in two lines of policy and a paragraph of why:
exclusive returns `wanted`, because an exclusive stream owns the device and
switches it; shared returns `preferredSampleRate(deviceId)`, the rate it is
already running, because a shared stream never moves it. A backend that will not
say keeps the caller's rate, since guessing for a device that could not be
described is worse than the resampling this exists to avoid.

Getting "the rate it is already running" turned out to be the hard half.
`preferredSampleRate()` originally read `ma_device_info::nativeDataFormats[0]`,
which is right on WASAPI — there the list is built from the mix format, so its
first entry really is what the device is doing — and wrong everywhere else. On
CoreAudio that list is every miniaudio-standard rate falling inside the ranges
the device reports, ordered as CoreAudio happened to report the ranges. A
Bluetooth headset advertises its hands-free rate alongside its music one
whichever profile it is actually in, so a MOMENTUM 4 sitting in A2DP at 44,100
listed 16,000 first: the engine resampled the album to 16 kHz and opened the
device there, and since CoreAudio's 16 kHz description for that device is
*mono*, miniaudio set the audio unit to one channel and folded the mix down
behind `negotiatedFormat()`'s back. Mono, band-limited to 8 kHz, on a headset
that never left A2DP — and nothing in the engine could see it, because every
number it can reach is the one it asked for.

The honest form of the question is a native open: initialise a device with rate
0 and channels 0, read `internalSampleRate`, and uninit it without ever starting
it. That works on every backend rather than one, costs a couple of milliseconds
once per `play()` and per device switch, and never touches the audio thread.
`tests/core/test_audio.cpp` pins it under `[.ratedevice]`, and the pinning is
the point: the older case there compares `effectiveSampleRate()` against
`preferredSampleRate()` and so passed throughout, because it was comparing the
wrong answer with itself. The new one opens the device at the named rate and
asserts miniaudio has nothing left to convert — same rate, no narrower than the
device natively runs.

So the conversion did not disappear -- it moved to `AudioConverter`, which is
where soxr is. Which is also Cog's arrangement, reached from the other
direction: its device keeps its own format and everything is resampled into it
(`OutputCoreAudio.m`, `-outputFormatForInputFormat:`). The difference is that
Cog always knew which resampler was doing the work.

Keeping the share mode in the signature is what preserves bit-perfect exclusive
playback, and it is what keeps DoP reachable at all: that carrier has to be
running at exactly 176,400 or 352,800, and an output path that helpfully
resampled it to the mix rate would emit the markers as noise.

`latencySeconds()` was fixed alongside, since it was the same confusion: it
divided `internalPeriodSizeInFrames` -- a hardware-rate quantity -- by the
requested rate. It now takes both numbers from the same place.

**What is still not covered.** Exclusive mode that is *asked for and refused*.
`start()` falls back to shared on its own, by which point the converter has been
built against the track's rate, so that stream is resampled by the backend
exactly as before. It is a narrower case than the one closed -- it needs
exclusive to be enabled and the device to be busy -- but it is the same bug, and
closing it means splitting `start()` into an open that negotiates and a start
that begins pulling, so the truth is known before anything is built against it.
Worth doing when something else needs that split; not worth the churn on its
own.

Three tests, in `test_output_device.cpp`: a shared device is opened at the rate
it really runs, an exclusive one at the track's, and an output that overrides
nothing keeps what it was given. Plus a hidden `[.ratedevice]` case in
`test_audio.cpp` that asks the *real* backend the same questions, because a
double can only prove what the engine does with an answer, never that the
answer is true.

#### Scrobbling

Done on 2026-08-24. Cog's `Scrobbler/` is about 380 lines across three files and
this is a faithful port of the protocol, with two deliberate departures and one
addition. All three are worth naming because each is a place where copying Cog
exactly would have been the easier choice.

**The authentication flow is the desktop one, not Cog's.** Cog calls
`auth.getMobileSession`, which takes the listener's Last.fm username and password
and posts them (`LastFMAPI.swift:47`, and a `SecureField` on its preferences
pane). It works, and Last.fm documents it — for *mobile* clients that cannot open
a browser. XPCog can, so it uses the flow Last.fm documents for desktop
applications: `auth.getToken`, the listener grants access on a last.fm page, then
`auth.getSession` exchanges the granted token for a session key.

What that buys is not theoretical. No password reaches this process at any point;
there is no password field anywhere in the program. The grant happens on a page
whose address bar says last.fm, so a listener can see what they are authorising,
and they revoke it from their own account page rather than by trusting us to
forget. The session key that comes back is not a password: it authorises
scrobbling and nothing else.

What it costs is that step two is not ours to complete, which is a real
interface problem rather than a detail. `session()` answers error 14, "this token
has not been authorized", until the listener finishes in the browser — so that
error is its own `LastFmError::Kind` rather than a failure, and the pane polls
through it every three seconds for three minutes with a Cancel button. A flow
that cannot distinguish "not yet" from "no" would either give up immediately or
hang forever.

**The session key is in the platform's secret store, through `wxSecretStore`.**
Credential Manager on Windows, the Keychain on macOS, the Secret Service on
Linux. Cog writes its own `KeychainHelper` for the one platform it runs on; wx
already wraps all three, so the alternative here was writing that helper three
times and taking a libsecret dependency by hand.

Two things fall out of it that are better than the obvious arrangement. The
username and the key are stored **together**, because wxSecretStore's unit is a
(service, username, secret) triple — which is exactly the shape of what Last.fm
returns, and which Cog splits across the Keychain and NSUserDefaults where the
two can disagree. And the key never touches `settings.def`, which is a registry
key or a plist: readable text, backed up and synced. The settings hold the on/off
switch and nothing else.

One thing to know before building: vcpkg's wxwidgets port has `wxUSE_SECRETSTORE`
**off** by default. It is a port feature, requested by name in `vcpkg.json`, and
on Windows and macOS it costs nothing — the libsecret dependency it carries is
declared for neither. On Linux wx comes from the distribution, which already
builds with it. `LastFmAccount::storeAvailable()` reports the case where it is
missing anyway, since a Linux session with no Secret Service running is a real
thing and the pane should grey itself rather than lose a session silently.

**The offline queue is the addition, and it is the half Cog does not have.**
`AudioScrobbler.scrobbleTrack` fires a request and discards the result, under a
comment that says a cache queue is still to be written. So a listener on a train
loses the journey and is never told. Here submissions go on a durable queue
written to disk as they are added and drained by a worker: a failure that could
succeed later keeps the entry, one that could not drops it, and the queue
survives a restart — which is the case that motivates it, because the laptop was
closed rather than briefly offline.

The retryable/permanent split is what makes that safe rather than merely
persistent. Retrying a rejected scrobble forever would leave one poisoned entry
blocking every later one, so a bad signature or a suspended key drops its batch,
while a timeout or a rate limit backs off and tries again. Entries older than
fourteen days are dropped before they are sent at all, since Last.fm refuses
timestamps that far back and one at the head of the queue would wedge it.

**What the accumulator turned out to be.** Cog fires the play count and the
scrobble from one place — `-incrementAmountPlayed:` in `OutputNode.m` — and
`PlayMonitor` is that, ported. The interesting part is that the port is *simpler*
than the original. Cog accumulates deltas of the playhead and discards any that
is negative or over five seconds, on the theory that anything else is a seek;
XPCog feeds it `AudioEngine::playedSeconds()`, which counts frames delivered to
the device, so it is monotonic by construction, does not move while paused, and
is not moved by a seek at all. There is nothing for the heuristic to clean up and
the five-second window has no counterpart here.

That also closed something that had been sitting open: `Library::recordPlay()`
was written and tested when the library landed and **nothing had ever called
it**, so play counts were displayed in the info panel and never incremented. They
are the same plumbing as scrobbling, they are Cog's own sixty-second threshold,
and wiring one without the other would have meant building the accumulator and
deliberately leaving half its output dangling.

**And it closed only the write.** The count lives in two places, deliberately and
following Cog: `play_count.count` in the database is the tally, and
`PlaylistEntry::playCount` is the copy the playlist carries -- the one the Info
pane reads, the one a Cog import fills in, the one `resetPlayCountSelected()` was
already careful to write alongside the database. The threshold wrote the table
and not the entry, so the number on screen stayed at whatever the playlist was
loaded with, and the next whole-playlist save wrote that stale number back over
the row it had just incremented. The play-count callback now mirrors the new
tally onto the entry and saves it, which is the pairing the reset command had
always made.

The other half of that was `first_seen`, which was written by nothing but the
INSERT inside `recordPlay()`. A date meaning "when this track entered the
library" was therefore stamped sixty seconds into the first listen, and a track
added and never played had no date at all. `Library::noteFirstSeen()` creates the
row where the track actually enters -- `addScannedEntries()`, the single path
every add takes -- with the entry's own count as the seed, so a Cog import's
tally reaches the table rather than being forgotten the first time XPCog counts a
play. Re-adding a track keeps the date and the tally and returns them, which is
how a track removed and added again comes back with its history instead of at
zero. `recordPlay()` still sets the date on insert, now only as the fallback for
a track that reached playback without passing through an add.

**The Cog settings import refuses `enableAudioScrobbler`.** This is the one key
that exists on both sides under the same name and is still not copied, and it is
the only exception to the import having no translation table — see
`neverImported()` in `core/src/library/CogImport.cpp`. The credential cannot
follow the switch, so importing "on" would show scrobbling as enabled with
nothing behind it. And Cog registers the key as `@YES` and gates every call on
`isAuthenticated` besides, so "on" in a real plist mostly means nobody turned it
off — there is no decision there to carry across.

**One dependency was added: nlohmann/json**, header-only, private to core's own
translation units. The tree hand-writes a plist reader and two hash functions, so
this needed a reason not to be a third: those parse files this program wrote and
buffers whose length it knows, while this parses whatever a remote server sends.
That is a fuzzing target and not the place to save a download.

**No API key ships**, exactly as Cog ships none — `Secrets.template.xcconfig` is
blank there and `XPCOG_LASTFM_API_KEY` is blank here. A build without one
compiles every line of this and says so — with one departure from Cog: the pane takes a key and
shared secret of the listener's own, kept as a second `wxSecretStore` record
beside the session (the key in the username slot, so the two halves are one
record and cannot disagree) and handed to `LastFmClient::setCredentials()`,
which reads the pair under a lock at the moment it signs so the scrobbler's
worker never sends one key signed with the other's secret. Changing the key
discards the session, because a session belongs to the key that opened it. In
Cog the key is `Secrets.xcconfig` or nothing; here a build without one scrobbles
once the listener has applied for a key. Everything below the network is covered
by tests against a fake transport, and the signing path is additionally
confirmed against the real service by the hidden `[.lastfmlive]` case. What
remains unexercised is everything behind the browser grant. See the entry under
"Known gaps".

#### The decoder list, and what it left behind

Item 5 of the old list is **done**. Hively, AdPlug, Organya, Syntrax, Shorten,
libvgm and the `silence://` track are all in; each has its own entry above.
Cog's BASSMODS, Dumb, modplay and playptmod are deliberately absent — all four
are tracker players OpenMPT already covers — so nothing on Cog's decoder list is
unaccounted for.

The architecture's claim about itself mostly held: each was one
`xpcog_add_codec()` call plus one overlay port, or one `vendor/` directory where
there was no upstream to pin, or nothing at all where the player was small
enough to *be* the codec. Two needed a change outside their own directory.
AdPlug's dynamic initialiser made six test files stop registering codecs before
`main`. And Shorten did not become a codec at all — FFmpeg has decoded it for
years, so it is one extension on `codecs/ffmpeg` plus a length parser in
`codecs/common`.

Six things left behind, none of them blocking:

- **AdPlug does not claim `.ad_`**, which ten Westwood files in the corpus use
  for a format it reads as `.adl`. Upstream's list is upstream's, and hardcoding
  around it would break the property that a player added upstream appears here
  without an edit.
- **Three third-party data blobs are compiled into the binary** and nobody has
  asked the licensing question about any of them: Organya's wavetable and PixTone
  parameters (Pixel's, 34 KB), AdPlug's song database (7.8 KB), and libvgm's
  OPL4 sample ROM (Yamaha's, 2 MB). Cog ships all three under the same GPL and
  the same silence. The ROM is the one worth looking at first, on size and on
  provenance both.
- **`.shn` reports the length its wrapped header claims**, which for a truncated
  file is more than it can deliver. That is the file describing itself and is the
  right answer, but it means a damaged `.shn` ends early rather than at its
  stated end.
- **libjaytrax is GPL-3.0-only**, melonDS behind 2SF is GPL-3.0-or-later, and SpessaSynth
  is Apache-2.0, as the Swagger UI bundled until 6.0.0 was, which GPL-2 cannot take. The
  project was GPL-2.0-or-later until 1.13.0 and the "or later" is what made
  every one of those combinations legal -- but it meant a shipped build was
  GPL-3 while every licence statement said 2. The project is
  **GPL-3.0-or-later** now, which is the upgrade Cog's own "or later" permits
  and says what the binary is. Cog ships the same sources under GPL-2-or-later
  and inherits the same effective result without saying so.
- **Nothing creates a `silence://` URL yet.** The decoder plays one; wiring it
  into the failed-open path would change `PlaybackController`'s existing, tested
  behaviour and is a product decision rather than a porting one.
- **The 95 `C4127` warnings on MSVC do not reproduce, and the entry that claimed
  them was wrong.** It said there was one per corpus test's
  `if (!kHaveCorpus || …)` guard, because `kHaveCorpus` is a `constexpr bool`,
  across 22 test files. A clean rebuild of `xpcog-tests` — which does link
  `XPCog::warnings` and so really is at `/W4` — emits **zero** of them on VS 18
  BuildTools. Current MSVC does not warn on a `constexpr` condition, which is the
  whole point of writing the guard that way.

  Left here rather than deleted, because the useful part is the reminder: a
  warning count is a property of one toolchain at one version, and this one was
  written down as if it were a property of the code. The tree's actual warning
  state on this host is **one** `C4267` in `tests/core/test_realfft.cpp:80`,
  which predates all of this.

  The PSF guards are gone regardless — `psfCorpusPresent()` is a function, so
  there is no constant to fold — but that was a consequence of sharing the
  finders, not a fix for anything.

#### The skips, and the one that was worth clearing

Most skips want assets no package manager can supply, and the breakdown is worth
knowing before assuming a green run means everything ran. This was the state
before the PSF corpus was pointed at a real collection:

| Skips | Wants |
|---|---|
| 44 | `XPCOG_PSF_CORPUS` |
| 8 | `XPCOG_SC55_ROMS` |
| 3 | `XPCOG_SID_CORPUS` |
| 3 | `XPCOG_SOUNDFONT` |
| 2 | `XPCOG_MIDI_CORPUS` |

**The 44 are done.** Pointing `XPCOG_PSF_CORPUS` at a real collection now runs
48 of the 53 PSF-family cases and passes all of them; the other five say what
the corpus does not hold rather than what the machine does not have. The
prediction above was right about the shape and close on the number — ten cases
failed, not twelve — and getting there turned up two things the prediction did
not contain, both recorded under "What running the PSF corpus turned up" below.

The finders live in [`tests/codecs/PsfCorpus.hpp`](../tests/codecs/PsfCorpus.hpp)
now, one implementation instead of nine, and the fix is `psfChainLength()`: a
file is a candidate only when `loadPsf()` resolves its chain. Asking through
`loadPsf()` rather than a cheaper hand-rolled walk of the `_lib` tags is
deliberate — "playable" in a test must not be able to come to mean something
different from what the decoder does.

#### What running the PSF corpus turned up

Nine of the ten failures were the orphans, as predicted. The other two findings
were not, and both are the same mistake in different clothes: **a test that
inferred a property from a file name instead of asking the file.**

- **The orphan cases were copying a file that needed no library.** Five tests
  build their own orphan — copy a rip into a temp directory, away from the
  `.psflib` it names, and check that it opens on tags alone and then plays
  nothing. Each took the first file its format's finder returned, on the
  assumption that a `mini` spelling means a chained file. It does not: a corpus
  holding both `psf/2sf/` and `psf/mini2sf/` walks the self-contained one first,
  so the 2SF case copied a complete rip away from a library it never needed and
  then failed to find the silence it was looking for. `PsfSearch::chainedOnly`
  asks instead — more than one program image back from `loadPsf()` is the only
  dependable way to say "this file needs a library".

  Worth noting *why* this survived: the assumption was correct for every other
  format in the corpus, because none of the others ship a directory of
  self-contained rips beside the minis. One corpus layout was hiding it.

- **The GSF sample-rate check is a statement about a corpus, and needs one.**
  It fires when every sampled game reports 32,768 Hz, which is the reset default
  and therefore the signature of a probe that stops before the game writes
  SOUNDBIAS. With one `.minigsf` in the corpus, "every sampled game" is one
  game, and a single genuine 32 kHz rip trips it on its own. It now needs two
  games before it will speak.

  The decoder was cleared by measuring rather than by reasoning, which is the
  only reason this is a test fix and not a decoder fix: widening the probe from
  five seconds of emulation to a hundred, and the stability window from half a
  second to ten, leaves Golden Sun (AGB-BGOE) reporting 32,768. The game never
  writes SOUNDBIAS. Had the number moved, the same experiment would have proved
  the opposite and `kRateStableFrames` would have been the bug.

#### What the two Windows failures taught, which will recur

Both Windows CI failures on the libvgm port had the same shape, and it is the
shape to expect from the rest of Cog's ~25 vendored libraries as they land:
**a library written to be built the way its own project files build it does not
survive a vcpkg dynamic triplet.**

- libvgm hardcodes `Iconv_LIBRARY` for MSVC to a **32-bit** libiconv bundled in
  its own tree, so an x64 build links `machine type 'x86' conflicts with target
  machine type 'x64'` and dies on three unresolved symbols. The port selects the
  WinAPI charset backend instead, which is what libvgm picks for itself whenever
  iconv is absent.
- libvgm marks **nothing** for export. On MSVC a DLL with no exports produces no
  import library, so a shared build writes `vgm-emu_Win64d.dll` and then cannot
  link the next target against a `.lib` that was never created. The port declares
  `vcpkg_check_linkage(ONLY_STATIC_LIBRARY)`, which is what upstream's own
  `libEmu.vcxproj` has been saying all along.

Neither is visible from macOS or Linux, whose default triplets are static and
whose iconv is in libc. When adding a port, the question to ask early is: does
upstream ship MSVC project files, and what do *they* build? If they build static
libraries, say so in the portfile rather than letting the triplet ask for
something the code cannot deliver.

Two things that were *not* problems, recorded so nobody re-litigates them: MSVC
compiled the 2 MB OPL4 ROM's two-million-element initialiser in about a third of
a second, and vcpkg's zlib won over libvgm's bundled copy without help.

**The habit that matters more than any of these.** Read the implementation
first — not only the algorithm, but the code around it that decides how the
algorithm is *fed*. DSD cost two rounds for exactly that reason: the filter, the
decoder and the tests were all correct, and it still would not play, because the
question of what rate the device runs at was answered in `OutputCoreAudio.m` and
nobody had read it. libvgm cost two rounds for the same reason on the build side:
the answer was in a `.vcxproj` nobody opened.

### Waiting on a Mac

Gathered here because the port has been written on Windows and this is the list that
does not move until someone opens it on macOS. Every item is also recorded where it
belongs; this is the index, not the detail.

**Blocked — cannot be done anywhere else**

- Nothing, now. **FreeSurround** was the entry here and its Mac-only half is done:
  the golden reference is captured and committed, so the rest of that work — widening
  `DSPNode`, porting the kernel off vDSP — can be finished on any platform. See
  "The FreeSurround reference is captured" below.

**Looked at, and settled**

- **The Dock menu** and **macOS Now Playing**, both checked on macOS 27 and both
  correct as written. The Dock menu's items sit below the ones AppKit appends, and
  Now Playing still behaves after the media integration grew its Windows and Linux
  siblings around it. Neither needed a change; they needed someone to look.
- **The application icon**, on macOS 27. The `.icns` was the open question and the
  answer moved the target: `app/icons/xpcog.icon` is an Icon Composer package —
  `icon.json` and three SVGs, the source Cog ships as `Play.icon` — and it is now
  what the bundle carries, compiled by `actool` into `Assets.car` at build time.
  See "The macOS icon" below for why that beats a container of flattened PNGs and
  what it costs. Two things were learned by looking, neither of which CI could
  have said:

  1. `QApplication::setWindowIcon()` **replaces the Dock tile** on macOS. Qt
     implements it as `NSApplication.applicationIconImage`, so the bundle icon
     showed during launch and was then overwritten by the flat PNG set. The call
     is now skipped there. The comment above it had asserted the opposite.
  2. A per-window `setWindowIcon()` — `MiniWindow`'s — does *not* reach the tile.
     Checked by launching straight into mini mode rather than reasoned about,
     because the first item is what reasoning would have predicted for both.

**Decided against**

- **`NSDockTile`** is not being written. It was the Dock half of the taskbar badge
  and progress bar, and the surface Cog's `DockIconController` draws on. macOS keeps
  the do-nothing `TaskbarIntegration` base class, which is now the finished state
  rather than a placeholder — see "Deliberate differences from Cog" below. Nothing
  else changes: the interface and both call sites stay, and Windows keeps its badge.

**Settled by measuring**

- **Closing the main window on macOS no longer quits.** It hides the window and
  leaves the application running, which is the platform's convention — so it is
  unconditional there and `CloseToTray` is not consulted. Hiding rather than
  closing is what keeps the process alive: `quitOnLastWindowClosed` acts on
  `lastWindowClosed()`, and that fires only when the last *visible* window is
  genuinely closed. Nothing had to be switched off, and switching that property
  off globally would have left Windows and Linux running headless after their
  last window really did close.

  Getting back in is the part with a trap in it. AppKit sends
  `applicationShouldHandleReopen:` when the Dock icon is clicked, and Qt does not
  surface it under that name: `QCocoaApplicationDelegate` answers it by calling
  `handleApplicationStateChanged(Qt::ApplicationActive)` with `forcePropagate`
  set. So the gesture arrives as an ordinary application state change, and that
  flag is the whole reason it works at all — clicking the icon activates the
  application first, so without it the event would be suppressed as a no-change.

  Two consequences, both accepted deliberately. A plain activation — Cmd-Tab — is
  indistinguishable from a reopen and also restores the window; being slightly
  eager is a much smaller fault than a hidden window with no route back. And the
  restore is guarded on nothing of ours being on screen, because mini mode hides
  the main window too, and without the guard activating in mini mode would put
  both windows up at once.

---

## Deliberate differences from Cog

- **The Signal Inspector says "Unchanged", not "Bit perfect".** Cog holds the
  device in integer mode and can vouch for what reaches it. XPCog hands the system
  float, and the system's mixer may do anything after that, so the verdict
  (`uicore/src/SignalChain.hpp`) claims only that XPCog left the samples alone.
- **The meters read the tap, not the output callback.** Cog meters in its
  renderer, per channel. `LevelMeter` reads `AudioTap` on the interface thread,
  so the real-time path gains nothing, and the cost is that surround is metered as
  its front pair: the tap keeps two channels.
- **The Waveform pane is the envelope alone.** Cog's has an oscilloscope mode as
  well; here that would be the Oscilloscope pane a second time.
- **A manual track change crossfades only into a track that fits.** `switchTrack()`
  declines a track of another rate or width, on a device held exclusively, after a
  change to a setting only `play()` reads, and for a file that will not open, and
  the player then stops and plays as it always did. Otherwise a 5.1 file chosen over
  a stereo one would be fitted to the two channels already open.
- **The remote control addresses the playlist on screen.** Its reads and edits go
  through the window's view and commands, so they follow the tab; the transport
  follows what is playing. `GET /v1/playlists` lists them and
  `POST /v1/playlists/{id}/show` chooses one, as in Cog.
- **The remote control is Cog's API, with three routes answering 501.** Since
  6.0.0 its routes, shapes and status codes are those of Cog's
  `CogRemoteControl/openapi.yaml`. Cog's event stream (`/v1/events`) and web
  remote (`/`, `/web/*`) are not built and say so with 501 rather than 404;
  playlist ids are numbers where Cog's are UUIDs; the signal path's verdict
  covers what the player did and not the system's mixer; and the default port
  stays 7799. Edits by track id, undo, scan jobs, settings and the equaliser are
  this player's additions under the same prefix. `docs/REST.md` has the table,
  including what changed from the `/api/v1` API it replaced.

All of these are also documented at the call site.

**Behaviour**

- **The pitch and tempo sliders have four times Cog's resolution, and half its
  snap window.** Cog's `speedScale` maps a slider position in 0..100 onto a ratio
  in 0.2..5.0 quadratically, and the curve here is that one unchanged: the same
  position, as a fraction of the travel, gives the same ratio, so an imported
  plist and this slider agree about what 1.5 means.

  What changed is how finely it is sampled. Quadratic means a step near 1.0 is
  worth far more than a step at either end -- about 0.039 with a hundred
  positions -- so the slider could not express 0.98 or 0.99 at all. It went 0.97,
  1.00, 1.05: most of a semitone skipped in the range people actually use. 400
  positions puts that step at about 0.0098, which is what the two-decimal readout
  beside the slider can distinguish; finer would be travel that changes nothing a
  reader can see.

  Cog's `snapSpeeds` window follows it down from 0.01 to 0.005, and that is not a
  second opinion about the number. The window has to be wide enough that some
  position falls inside it -- otherwise the slider can never land on exactly 1.0
  and the stretcher runs for nothing audible -- and narrow enough not to swallow
  its neighbours. At 0.01 against the finer slider it caught the positions on
  *both* sides of 1.0, which made 1.01 unreachable: the original complaint moved
  along by one step. Exactly one of the 400 positions now snaps.

  Cog gets away with the coarser slider because its pair sit in the main window
  and are dragged against playing audio; here they are in a preferences pane, set
  deliberately and read off a label.

- **SID playback is reproducible; Cog's is not.** `SidConfig::DEFAULT_POWER_ON_DELAY`
  is deliberately one past `MAX_POWER_ON_DELAY`, and libsidplayfp reads anything
  above the maximum as *pick one at random*, from a generator seeded with
  `time(0)`. It models something true -- a C64 does not come up in the same state
  twice, and a tune reading uninitialised memory sounds slightly different each
  time it is switched on -- but for a music player it means the same file decodes
  to different samples on every run. XPCog pins the delay to the middle of the
  valid range.

  Getting it to take effect needs the calls in the opposite order to Cog's.
  `Player::config()` calls `initialise()` and only *then* assigns `m_cfg = cfg`,
  so a `config()` made while a tune is loaded initialises from the previous
  settings and stores the new ones for next time. Configure first, with no tune
  loaded, and that block is skipped; `load()` then re-configures with `force`
  set, by which point `m_cfg` is the intended one. Measured rather than reasoned:
  with Cog's order the effective delay came back as a fresh random number per run,
  which is visible in `SidInfo::powerOnDelay()`.

  One source of variation remains and is upstream's. Two decodes of the same
  tune *within one process* diverge by a single LSB inside the first twenty
  samples, while a fresh process is reproducible -- the signature of a member
  reSIDfp does not initialise, reading zeroed pages the first time and the
  previous decode's heap afterwards. Not chased down, but recorded here and
  worked around in `tests/codecs/test_sid.cpp`, which compares how *much* two
  subsongs differ rather than whether they differ at all. That matters: written
  as an exact comparison first, the test passed with `selectSong()` sabotaged.

- **A track that was named stops on failure; Next and Previous keep looking.** Cog treats
  every start the same: `-playEntryAtIndex:` reports the failure and moves to the
  next entry, on the reasonable ground that one bad file should not stall a
  playlist. XPCog splits the two apart by what the gesture *said*.

  A double-click names one entry. When its share has gone away every other entry
  has gone away with it, so a skip chain answers a request for one track by
  running the length of the playlist and stopping somewhere nobody chose;
  `finishStart()` reports that entry and stops.

  Next names no entry -- it means "the one after this", and when that one will
  not open, "the next one that works" is what the button is for. Previous is the
  same sentence backwards. So those two search, and they are the only gestures
  that do. A search ends on the first entry that opens, or when the playlist has
  been all the way round and handed back something already tried. A track
  *ending* into a bad neighbour is a third case again, and steps over no more
  than a few (`kMaxFailedAdvances`).

  The direction belongs to the button and is carried the whole way, because both
  shapes would otherwise pick one for themselves: the loud search steps the
  current entry with `next()` or `previous()`, the quiet one peeks with
  `peekNext` or `peekPrevious`. Pressing a button while the *other* one's search
  is running starts a fresh search from the track being heard rather than
  carrying that one on; its position is somewhere the new button was not pressed
  towards.

  Previous keeps the rule that a press more than three seconds in restarts the
  track rather than stepping back -- except while a backwards search is already
  running. That search began with a press near the top of a track and, in the
  quiet shape, that track has gone on playing underneath it, so by the second
  press the clock reads well past the threshold; restarting there would answer a
  question about the previous track with the current one. Running off the top of
  the playlist also leaves what is playing alone, where Next stops -- which is
  Cog's `-prev`.

  Cancelling the search needs nothing of its own: every start takes a new
  generation and a superseded answer is dropped before it is read, so any gesture
  that starts something else has already ended it. What cannot be cancelled is an
  open already under way -- a source waiting out its own timeout is not reachable
  from the interface -- so a cancel takes effect at the next candidate rather
  than at once.

- **The search has two shapes, and `keepPlayingWhileSkipping` picks one.** Off,
  it runs where Next and Previous have always run: what was playing stops, each
  attempt is named in the status line, each dead entry greys as it is passed. On,
  it runs
  silently underneath the track that is playing -- candidates are opened and
  thrown away on the start thread, nothing audible changes until one of them
  opens, and if none does, the track that was playing simply carries on.

  The quiet shape needed one thing from core: `Playlist::peekNext(from)` and its
  mirror `peekPrevious(from)`, "what the button would select from here, without
  selecting it". Walking with `next()` or `previous()` instead would drag the
  current entry -- and with it the bold row and anything following the selection
  -- through rows the audio never reaches. `peekNext` consumes the same state
  `next()` would, the queue included, because it answers the same question.

  The probe is exactly the test the engine applies: `AudioEngine::openTrack()`
  begins with the same `registry_.open()` call and everything after it is
  bookkeeping. The cost is opening a track twice, which for a file is nothing and
  for a stream is one connection made and dropped.

  One candidate per executor task, not one task for the search. The executor is
  serial, so a search written as a single long task would leave a track clicked
  mid-search sitting behind it -- on the share that made all of this necessary,
  that is a wait of minutes.

  **Not tested at the app layer, and this is the gap to close.**
  `PlaybackController` builds a miniaudio output in its constructor, so it cannot
  be constructed in a headless test at all; `peekNext()` has core tests and the
  rest is covered by inspection. Giving the controller its output rather than
  making one is the change that would fix it.

- **Sort order is display-only and never changes playback order.** In Cog, shuffle
  and next/previous operate on `arrangedObjects` — the *sorted* order — a
  long-standing source of confusion. `xpcog::Playlist` owns canonical order and the
  proxy model is display-only.
- Playlist entries carry **stable ids** rather than indices, which removes Cog's
  `deLeted` / `nextEntryAfterDeleted` / negative-index machinery entirely.
- Album repeat over untagged files loops the untagged group instead of repeating the
  single track, which is what `RepeatMode::One` is for.
- Undo exists. Cog has none: `-delete:` removes the managed objects and the only way
  back is to re-add the files.
- **The folder browser is closed on a first launch; Cog's is a fixed part of its
  window.** Cog's FileTree is always there, on the left of the playlist, and there
  is no way to hide it. XPCog's is the same pane behind the same commands, and it
  starts closed: a music player opens onto the music somebody has already added,
  and a folder tree pointing at the home directory is a filing cabinet standing
  where the playlist should be. Ctrl+B, **View > File Browser** and **Choose Root
  Folder...** all open it, whether it was open is remembered from then on, and the
  width it was dragged to survives closing it — so the difference costs one
  keystroke, once, for the listeners who want it.

- **The playlist's context menu is Cog's, minus one item and with one changed.**
  Every row of Cog's ContextualMenu (`MainMenu.xib:2606`) is here in Cog's order:
  the queue toggle that relabels itself, Stop after Selection, Save Selection as
  Playlist, the two searches, Reload Info, Reset Play Count, Remove Rating, Show
  in Finder, Remove, Move to Trash. Two do not carry over as they are:

  - "Information" is dropped. It is hidden in Cog's own XIB and connected to
    nothing.
  - "Properties" is the **Info pane**, on the View menu's own `ViewInfo` command,
    rather than a window of its own. It is checkable, so it says whether the pane
    is already open, which Cog's does not; a second command that only ever showed
    the pane the View menu toggles would be two ways to say one thing.

  Two of the items are also worth knowing about individually. **Search for
  Artist** and **Search for Album** fill in the filter box rather than opening a
  Spotlight window: the filter is what replaced that window, and it searches the
  playlist, which is where the track came from. **Remove Rating** clears something
  XPCog never displays — there is no rating column and no star control — so it
  says in the status line how many tracks it acted on. The ratings are real: they
  arrive with a Cog library through **Import from Cog**, and this is the command
  that clears them.

- **Move to Trash asks with a checkbox rather than with a third button.** Cog's
  consent alert has No / Yes / Always and writes `trashAskedConsent` only on the
  third (`PlaylistController.m:1341`). XPCog asks the same question with the same
  three outcomes as a `wxRichMessageDialog` with a "Do not ask again" checkbox,
  under the same key, so an imported Cog plist carries the answer across. What it
  does afterwards is Cog's too: the files go to the desktop's trash and the rows
  leave the playlist — through the undo stack, so Undo puts the rows back. It does
  not bring the files back, and the dialog says so.

  Trashing is reversible deletion and nothing else. `platform::moveToTrash()`
  returns false where the volume has no trash rather than falling back to
  `unlink()`; a command labelled "Move to Trash" that silently destroys the file
  instead is the worst possible way to be helpful, so the row stays and the status
  line says how many could not be moved.

- **Reload Info goes through the scan queue.** Cog hands the selected entries to
  `PlaylistLoader -loadInfoForEntries:` on a background thread of its own. XPCog
  queues the same URLs behind whatever folder scan may be running, because the
  scans share one `PluginCache` and that is not synchronised — a reload starting
  mid-scan is a real race, not a theoretical one. The results are merged back **by
  URL, never by position**: a scan drops what it cannot open and expands a
  container into several, so the two sequences are different lengths. What the
  file can answer for is replaced; the play count, the queue position, the shuffle
  index and the stop-after mark are kept, because getting that backwards would be
  a reload that silently reset them and still looked like it had worked.

- **A track with no embedded picture takes the folder's cover.** Cog's readers
  hand back an `albumArt` tag from inside the file and nothing looks beside it,
  so an album ripped with a `cover.jpg` -- which is what EAC and dBpoweramp
  write by default -- plays there with a blank Info pane. The scanner here
  looks in the file's folder for `cover`, `folder`, `front`, `album` or
  `albumart` as `.jpg`, `.jpeg` or `.png`, in that order and without regard to
  case, and attaches the bytes under the same `albumart` key the readers use,
  so everything downstream -- the library's content-addressed artwork table,
  the Info pane, notifications, the OS's now-playing card, the remote control
  -- sees no difference. Embedded art wins where both exist. The list is
  fixed on purpose: a folder scanned for "any image" returns the booklet scan.
  `core/include/xpcog/core/library/FolderArtwork.hpp`; `Scanner::Options::
  readFolderArtwork` switches it off.

- **Scrobbling reaches ListenBrainz too.** Cog followed in 99876d026. The
  queue that makes scrobbling trustworthy -- `core/src/scrobble/Scrobbler.cpp`,
  the half Cog's `AudioScrobbler.swift` leaves as a TODO -- turned out to need
  four things of the service behind it: whether it is usable, an announcement,
  a batch submission, and a verdict that says whether waiting could help. Those
  four are `IScrobbleClient` (`ScrobbleClient.hpp`), `LastFmClient` implements
  it, and `ListenBrainzClient` is the second implementation: a user token in an
  `Authorization` header, JSON bodies, HTTP statuses for verdicts, no
  application key and no grant flow. The application runs one `Scrobbler` per
  service over its own queue file, because the two accept and refuse plays
  independently and a shared queue would have to remember which service each
  entry was still owed to. The server root is a setting so that a self-hosted
  ListenBrainz or Maloja can be named; the token is in the secret store beside
  the Last.fm session. `[listenbrainz]` pins the protocol against the scripted
  transport, including which statuses the queue waits out.

- **The Lyrics pane can ask LRCLIB.** Cog followed in 55b3a0241.
  New work on the terms `docs/REST.md` set. `LrclibClient`
  (`core/include/xpcog/core/lyrics/`) speaks the service's one lookup call,
  `/api/get`, over `IHttpClient`, with the `Lrclib-Client` header the service
  asks for; `LyricsLookup` runs it on a `SerialExecutor`, remembers every
  answer, and hands the result back through a `Dispatcher`. The memory is
  two-tier and the rules are deliberate: a hit is kept for good, "not found"
  for a week (the service grows), a failure for a minute and in memory only.
  The on-disk tier is a `lyrics_cache` table in the library (migration 4),
  reached through `ILyricsStore` so the lookup never names the database and
  the tests drive it with a map. Keyed on the question -- artist, title,
  album, rounded length -- rather than on a playlist entry, so two rips of one
  song are one question. The file's own tag always wins and is never
  second-guessed. Off by default (`enableLrclib`), for the reason the
  scrobbling switches are: it sends track metadata to a server. Exact match
  only, no `/api/search`: a guessed match shown as the song's lyrics is worse
  than an honest blank. The service's synced copy is preferred and followed;
  see the next entry. `[lrclib]` pins the protocol and the cache rules
  against the scripted transport and a clock that is a number.

- **The Lyrics pane follows timed lyrics.** New work here; Cog followed in
  358b5dd76.
  `parseLrc()` (`core/include/xpcog/core/lyrics/Lrc.hpp`) reads LRC as real
  files write it and also *decides* whether text is LRC, because a lyrics tag
  does not say: timed lines must outnumber untimed ones, which keeps plain
  lyrics with `[Chorus]` markers plain. Sources, in order: the tag when it is
  LRC, a `.lrc` of the same name beside a local single-track file
  (`readSidecarLrc()`, never for a URL with a fragment), the tag as plain
  text, then LRCLIB's synced copy over its plain one. The pane keeps its
  `wxTextCtrl` (now `wxTE_RICH2`, for Windows) and styles the sung line in
  place, polling `PlaybackController::position()` on a 100 ms timer only
  while the track on screen is the one playing; line offsets are counted from
  the text rather than asked of the control, because `XYToPosition()` means a
  wrapped visual line on Windows. Following stops while text is selected.
  `lyricsSynced` (View -> Timed Lyrics, on by default) shows timed words as
  plain text instead and puts the tag back ahead of the `.lrc`. SYLT is not
  read. `[lrc]` covers the parser and the sidecar.

- **The seek bar can draw the track's waveform.** Cog followed in 80fa8d35d. Cog's position
  slider is a plain `NSSlider` with a time tooltip (`Window/PositionSlider.m`),
  so this is new work on the terms `docs/REST.md` set rather than a port. View →
  Show Waveform, behind the `waveformSeekBar` setting and off by default, makes
  both seek bars taller and draws the track's shape in them: a peak envelope
  with the RMS level inside it, channels averaged, mirrored about the centre
  line, the played part in the accent colour and a playhead line where the
  thumb was. Two drawing choices sit on Preferences → Appearance, under a
  second copy of the toggle (the pane is now built on macOS too, which it was
  not while its only platform-neutral row was the mini player's): Rectified
  stands the shape on the bar's bottom edge instead, with the whole height to
  itself, and Logarithmic lays the levels out in decibels over a -48 dB floor
  -- the floor being one step of the byte a bucket is stored in, so the scale
  runs out where the data does. Beside them the bar's height (20 to 80 DIP)
  and the two colours, played and unplayed, each empty by default so the bar
  follows the desktop's accent and the theme's text colour as the plain bar
  does, and a colour once chosen. All of it is how the bytes are drawn, not
  what is stored: the cache is the same whichever is chosen.

  Nothing in the player had whole-track audio -- the spectrum taps the last
  fraction of a second of played output -- so the shape comes from decoding the
  track a second time, on `WaveformProvider`'s worker, as it starts to play.
  The bar fills in from the left while that runs, and the playlist's guess at
  the next track (`Playlist::peekNextForPlayback()`, which reads what
  `nextForPlayback()` would answer without popping the queue or extending the
  shuffle order) is analysed afterwards so it is whole when it starts. The
  result is 1024 buckets of two bytes each, kept in the platform's cache
  directory (`platform::cacheDirectory()`, `waveforms/`) in a fixed
  little-endian format `WaveformFile.hpp` documents, keyed like `PluginCache`
  on the URL plus the file's modification time and size. Two kilobytes a track,
  no pruning, and instant on every later play. `xpcog-cli waveform` runs the
  same analyser and can pre-warm or dump a cache.

  A stream, which has no declared length, and a DSD file, which has no PCM to
  measure without the decimation filter, draw the plain bar. So does a cue
  track until its sheet's stamp changes: the cache stamps the `.cue`, not the
  audio behind it, because core cannot see that path without the codec.

- **No custom Dock tile.** Cog's `DockIconController` draws playback state onto the
  icon through `NSDockTile`; XPCog does not, and macOS keeps the do-nothing
  `TaskbarIntegration`. The badge and progress bar stay a Windows feature, where the
  taskbar has a place for them that the platform itself defines. On macOS the same
  information is already in the Dock menu and in Now Playing, and buying a third
  copy of it costs hand-drawn tile artwork that has to be maintained against an icon
  the system otherwise composes on its own.

**Bugs fixed rather than reproduced**

- Cog's cue parser keeps one `artist` variable for the whole sheet and never resets
  it per track, so a single track-level `PERFORMER` mis-credits every following
  track.
- A non-`AUDIO` `TRACK` is skipped, but Cog still lets its `INDEX` create an entry,
  so a mixed-mode disc gains a bogus track that decodes to noise.
- `PluginCache` is keyed on mtime and size as well as URL, so retagging a file in
  another program invalidates it. Cog's URL-only key does not.
- FreeSurround's **`center_image` control does nothing**, in Cog and now here.
  Upstream stores the value and never reads it — there is no `center_image`
  anywhere in the decode path. Cog sets it to 0.7 and gets the output it would
  get at any other value. XPCog keeps the setter, documented as a no-op, because
  implementing it would mean inventing an algorithm rather than porting one.
- An ICY metadata block containing no `StreamTitle` no longer switches the
  de-interleaving off. Cog sets `icy_metaint = 0` when its parser returns -1, so a
  server that sends `StreamUrl` on its own costs every later metadata block: they
  reach the decoder as audio, a click every `metaint` bytes for the rest of the
  stream. The framing and the tag parse are separate concerns here.
- A backward seek on an HTTP stream is bounded by what was actually written, not
  only by ring geometry. Cog's test is `pos - target <= bufferSize - remaining`,
  which says nothing about whether those bytes were ever fetched -- so after a
  reconnect, which moves the cursor while leaving the previous request's bytes in
  the ring, it reports stale audio as reachable.
- A failing HTTP reconnect backs off and eventually gives up. Cog retries
  immediately and forever, which against a server that is simply down is a hot
  loop rather than a reconnect.
- **The app layer has no widget-level test harness, and it has now cost twice.**
  `xpcog-app-tests` runs under a `QCoreApplication`, which is right for what it
  covers -- models, commands, icons -- but means nothing that needs
  a real `QWidget` can be tested at all. Two things this milestone were therefore
  verified by hand: `PlaybackController`'s asynchronous start, which builds a
  miniaudio output in its constructor, and the dock-layout save above, which is
  `QMainWindow` behaviour end to end. Both are exactly the kind of thing that
  regresses quietly. A second target under `QApplication` with the offscreen
  platform plugin would cover both; the plugin ships with Qt and CI already has
  it.
- **Starting and stopping playback are off the GUI thread.** `AudioEngine::play()`
  opens the source and primes about 1.5 s of audio before returning; for a file
  that is microseconds, for a URL it is a network round trip, and against a host
  that accepts and then says nothing it was the source's full header timeout of
  frozen window. `stop()` blocks too, on the fade and two joins. Both now run on
  a starter thread owned by `PlaybackController`, which is where Cog puts the
  same work (`-addURLsInBackground:`).

  Two things make that safe rather than merely asynchronous. A generation
  counter: every request bumps it, a stale result is dropped, and the starter
  checks it *before* doing the work -- so a burst of double-clicks settles on the
  last one instead of opening a connection per click. And a `starting_` flag the
  GUI thread consults before touching the engine at all: while a start is in
  flight the device is being renegotiated underneath it, so `playing()`,
  `position()` and `sampleRate()` answer with neutral values and pause and seek
  decline, rather than reading state that is being rebuilt.

  The skip-on-failure rule survives the change: `failedStarts_` carries the
  memory of what has already failed across the asynchronous hops, since
  `nextForPlayback()` still answers from the repeat rules and would otherwise
  offer the same dead entry for ever.

  The window says **Connecting…** while it waits. That is not decoration: a
  window that is responsive but showing nothing reads as the same failure the
  hang did.

  Verified by hand rather than by test, and that is a gap:
  `PlaybackController` constructs a real miniaudio output in its constructor, so
  testing it needs the output injected first.
- **`stop()` interrupts the source before joining the feeder.** `ISource::interrupt()`
  and `IDecoder::interrupt()` were declared from M1a with the right doc comment
  -- "unblocks an in-flight read when playback is stopping" -- and called by
  nothing, because until an HTTP source existed no `read()` ever blocked. With
  one, the feeder parks inside `read()` waiting for audio a quiet server will
  never send; `running_ = false` cannot reach a blocked read, and `closeTrack()`
  -- the thing that would end it -- runs *after* the join. Every attempt to
  switch tracks froze. The interrupt now happens before the join, under a mutex
  that guards the track pointer alone, and the feeder no longer opens a fresh
  track when it wakes to find playback stopping. The test parks a fake source
  and asserts `stop()` returns, rescuing the blocked thread on failure so a
  regression reports rather than hangs the suite.
- The skip-on-failure rule is cycle-checked in *both* places it exists. The
  engine's advance loop and `PlaybackController::playTrack` each ask the
  playlist for the next entry when one fails to open, and the playlist answers
  from the repeat rules -- so repeat-one over a single undecodable entry hands
  back the same answer for ever. The engine version was caught by inspection;
  the controller version was a recursion on the GUI thread and was found the
  honest way, by freezing the application with a dead stream URL in the
  playlist.
- iTunes Sound Check hex is parsed properly.
- Cog stores ReplayGain as scalar floats defaulting to 0, so it cannot tell "no album
  gain" from "0 dB". XPCog keeps absent absent.
- Cog's 6.1 upmix reads the side pair at interleave indexes 4–5 and back centre at 6,
  but 6.1 in flag order is FL FR FC LFE **BC SL SR** — back centre is bit 8 and the
  sides bits 9–10 in Cog's own `AudioChunk.h`. Upmixing 6.1 therefore rotates three
  channels and back centre plays from a side speaker.
- `channelIndexFromConfig` in Cog answers with the index a flag *would* occupy even
  when the config lacks that channel, so a 7.1 layout asked for its back centre says
  6 rather than "absent". That is the root of the bug above; XPCog's returns `~0` as
  its comment always claimed.

**Implementation**

- FLAC emits native-endian.
- Matching sample rates bypass the resampler, so a same-rate file stays bit-exact.
- Metadata readers merge in priority order rather than stopping at the first.
- `AudioChunk` is move-only and read APIs take an out-parameter so storage recycles.
  Cog's `-readAudio` allocates a fresh object every 16 KiB.
- **DSP stages are synchronous, not threaded.** Cog's `DSPNode` owns a thread, a
  `ChunkList`, two semaphores and a recursive lock per stage; XPCog's is an in-place
  transform and the chain is a sequence driven by one pump thread. The buffering that
  Cog's per-node threads provided is kept — see the two-stage ring — because dropping
  it made every DSP change inaudible for three seconds.
- **The equaliser keeps double biquad state** where `vDSP_biquadm` keeps single. A
  20 Hz section's poles sit close enough to the unit circle for it to matter, and 31
  sections cost nothing.
- **A flat equaliser is skipped, not run.** Cog pushes every sample through 31
  sections at 0 dB; skipping makes flat bit-transparent by construction.
- **The output opens at the rate the device will really run**, and XPCog does the
  conversion, rather than asking for the track's rate and letting the backend
  convert behind the seam. Cog reaches the same place from the other direction --
  its device keeps its own format and everything is resampled into it. Exclusive
  mode is the exception in both: there the stream owns the device, so the rate
  asked for is the rate that runs.
- **The preset extrapolation's 1.05 step does nothing.** Cog builds four synthetic
  points beyond each end of a preset's ten, stepping by 1.05 in gain and frequency
  together. They lie on the line through the two outermost stored points, so the
  factor cancels and every extrapolated band is that segment continued straight.
  Kept in Cog's form, tested against the closed form.
- **`altGenres` is read correctly**, where Cog's loop indexes the alias array with
  the wrong variable and so never loads one.
- **Downmix is not a DSP node.** Cog's nodes pass chunks carrying their own format, so
  one can change the channel count; a `DSPNode` here works in place at a fixed format,
  so downmix lives in `AudioConverter` where channel geometry already changes.
- **Upmix is routing, not a per-layout ladder.** Every non-mono branch of Cog's
  `upmix()` reduces to "send each channel to the slot with the same flag", plus one
  real rule for splitting a back centre.
- **The seek crossfade holds power, not amplitude.** Cog ramps linearly; a seek lands
  on unrelated audio, so the two sides add in power and linear complements lose 3 dB
  through the middle. Sine and cosine legs hold the sum of squares at one. The cost is
  that identical audio either side — a very short seek — swells up to 3 dB instead.
- **Repeat-one counts one play, not one a minute.** Cog's accumulator restarts
  with each stream, and repeat-one starts a new stream of the same file every
  lap, so a track left looping reports a play for every minute it runs. Here the
  seam that hands the same entry back keeps the play-count threshold spent
  (`PlayMonitor::repeatTrack`): the tally answers "how many tracks were listened
  to", and a track nobody chose again is one. Scrobbling is untouched and does
  fire per lap, which is Last.fm's own rule and the reason the two thresholds
  part company here at all. Starting the same track over by hand still counts,
  and is told apart by the engine's clock restarting at zero.

**Not ported**

This list is a record of what did not travel, and it stopped being a scope
boundary. XPCog tracks Cog where that is worth doing and extends past it where it
is not, so "Cog does not have it" is not an argument against building something
here — it only means whatever gets built is new work rather than port work, and
is judged on its own. Two entries have already come off this list on those terms.

Mac App Store sandbox, AudioUnit MIDI instrument hosting, AppleScript, Spotlight,
Sparkle. AudioUnit hosting is one of Cog’s four MIDI
backends and not MIDI itself — the other three are portable and are staged in
[MIDI.md](MIDI.md). Cog also does **not** write tags —
`PluginController -putMetadataInURL:` is stubbed `return 0`, the facade has no
callers and `TagEditorController` is fully commented out. Tag writing is therefore a
new feature, not port work, and it has since been built: see "Writing tags back to
files" in the M6 list above. What Cog left half-drawn is the reason the design here
starts from the file rather than from a format table — the commented-out controller
hard-codes a list of fields, and the first question it never had to answer is what to
do with a name that is not on it.

**Last.fm, disabled.** Cog scrobbles to Last.fm; XPCog ported that and has
switched it off at build time (`XPCOG_WITH_LASTFM`, `OFF` in every preset,
December 2026). The client, the account, the queue and the preferences page are
all kept and still compile; with the option off the session builds no Last.fm
account or scrobbler and Preferences shows no Last.fm page. ListenBrainz, which
Cog does not have, is unaffected.

**Sentry, ported and then removed.** It came off the not-ported list in 2.x,
on Cog's own arrangement (`sentryConsented`, `sentryAskedConsent`, a prompt asked
once, the SDK closed the moment the switch was unticked), and was taken out again
in December 2026. XPCog has no crash reporter, no consent prompt and no switch in
Preferences; settings migration v3 erases the two keys from an existing settings
file. The practical reason was sentry-native's dependency chain -- crashpad, a
helper executable staged beside the player, and on Linux vcpkg's libunwind, whose
pinned download broke a cold build -- weighed against a reporter almost nobody
had opted into. A deliberate difference from Cog, which keeps the Cocoa SDK.

---

## Verification strategy

`xpcog-cli` links no toolkit, so it exercises core headlessly in CI on all three
platforms. It was described here as scaffolding due to be deleted once the port
landed, and not worth extending; that is no longer the plan. It is installed
beside the player on Linux, CLAUDE.md documents it as the headless way to exercise
the engine, and it now carries `serve` — the REST remote control with no toolkit
linked at all, which is the sharpest available demonstration that the layering
holds.

It is not the only enforcement, and that is worth knowing either way: the
`*-headless` presets build core and the tests with `XPCOG_BUILD_APP=OFF` and no
toolkit, and `cmake/CheckNoToolkit.cmake` reports a leak earlier and with a
clearer message.

- **Per-codec conformance** — one asymmetric reference signal (440 Hz left, 660 Hz
  right, different amplitudes) catches swapped, duplicated and silent channels, which
  a duration or size check would miss. Adding a codec is one row in that table.
- **Gapless seam** — sample-exactness against separately-decoded references, waveform
  continuity, notification ordering, and a three-track case where a per-seam
  off-by-one accumulates rather than cancels. Plus a format-changing seam
  (44.1 → 48 kHz), which is where it will actually break.
- **Resampler null test** — 44100 → 44100 must be bit-exact passthrough.
- **Architecture** — CI greps `core/` for `#include <Q`; `xpcog-cli` failing to link
  *is* the Qt-free test.

### Five things that bite

**Playlist notifies after the fact; Qt wants to be told before.** `Playlist`
mutates, reindexes, and *then* calls its observers. Qt's model protocol is the
opposite: inside `beginRemoveRows()` the rows must still be there and `rowCount()`
must still report the old total. Reading the playlist live from `rowCount()` looks
obviously right and satisfies the assertion for every removal except one — the row
being removed has to be *less than* the new count, so removing the final row fails.

`Playlist::remove` works descending, so "select all and delete" erases the last row
first and aborts on the very first step. It shipped, and no test caught it, because
every existing test removed from the middle. `PlaylistModel` now keeps the count Qt
expects to see and advances it between begin and end, and its accessors bounds-check
against the *playlist* rather than against that count, since the two disagree for
exactly the width of that window.

The general lesson is worth more than the fix: an adapter between two change
protocols has to hold whichever state the stricter one requires. Reaching through to
the source of truth is what feels natural and is precisely what breaks.


**Tests that build fixtures skip silently when their encoder is missing.** Sixteen
tests shelled out to `flac`, `oggenc`, `opusenc`, `lame`, `wavpack` or `ffmpeg` when
this was found; 41 do now, and the count only goes up. A skip
is not a failure, so CI reported "100% tests passed out of 178" for months while
gapless, seeking, cue spans and tag reading went unrun on every platform. CI now
installs the encoders. **Check the skip count, not just the pass rate.**

**The fixture commands are POSIX shell, and `std::system` on Windows is not.**
Every one of those sixteen tests ended its command with `2>/dev/null`, and the
scanner probed for its encoder with `command -v`. Under `cmd.exe` the redirection
names a file called `\dev\null`, whose directory does not exist, so the
redirection fails and the encoder never runs; `command -v` is a shell builtin
`cmd.exe` does not have. Both surface identically to a missing tool, so
installing the encoders on Windows changed *nothing* — the tests skipped anyway.
Two silent failures composing into a third is why `tests/TestShell.hpp` now owns
the difference (`kSilenceStderr`, `haveTool`) rather than each call site.

**Tests share a temp directory across separate processes.** `catch_discover_tests`
runs every Catch2 case in its own process and ctest orders them *by name*, so a test
that reads a fixture another test writes is an ordering dependency — and one that
never shows locally, because the file survives in `$TMPDIR` from the previous run.
`album.cue` was written by "cue tracks decode the correct span" and read by three
tests, one of which sorts before it. It passed everywhere it had ever run and failed
the first time CI stopped skipping it.

Build every fixture through a lazily-initialised helper (`albumFlac()`, `albumCue()`)
so each process creates what it needs. To check for this, delete the fixture
directories and run the suite:

```sh
rm -rf /tmp/xpcog-*
ctest --preset linux-debug
```

**`OfflineOutput` drains at maximum speed.** Any bug whose symptom is measured in
wall-clock seconds — a stall, a delayed position update, a buffer that takes time to
drain — collapses to nothing under it and cannot be regression-tested that way. This
produced two convincing-looking tests for the seek-position fix that both passed with
the bug deliberately restored.

It also makes any test that acts *during* playback a race, and the test does not
look like one. An eight-second file is consumed in the time it takes to decode it,
so "play, wait for the position to pass 0.5 s, then seek" read a position of 8.0
and seeked a track that had already ended. It passed on macOS for as long as
decoding happened to be slower than the poll loop, and failed immediately on a
faster Windows machine — restoring the unpaced output fails it 3 runs in 5, so it
was always flaky, just not where anyone was looking.

`makeOfflineOutput(ring, speedMultiple)` therefore takes an optional rate limit:
0 (the default) keeps the unlimited drain for every test that only checks *what*
was produced, and a positive value consumes at that multiple of real time for the
few that must observe playback in flight. The entitlement is capped at one read,
so a slow decoder open cannot bank credit and then burst through the ring — which
would be the unpaced behaviour again, intermittently.

Which leads to the general rule, and the most useful habit in this project:

> **Before claiming a fix is tested, put the bug back and confirm the test fails.**

It has caught worthless tests repeatedly — including one in the i18n work that
asserted a property Qt provides rather than the one the code was responsible for.

---

## Known gaps

- Windows CI now installs all six encoders from pinned upstream releases, so the
  suite runs the same tests on every platform — 41 of them, measured by running
  the suite twice with the encoders on and off `PATH`. It depends on those URLs
  staying up, and a failed download fails the job deliberately — a mirror that
  quietly degraded back to 41 skips is the exact failure mode being closed.
  Two of the six come from RareWares, which is not a versioned host in the way a
  GitHub release is.

  **Mirrored on 2026-08-24, and the entry below is kept for how it got there.**
  The two RareWares archives are now served from this repository's own
  `ci-encoders-1` release, byte for byte, with both SHA-256s and the upstream
  URLs recorded in its notes.

  **That had by then happened twice**, so it was a pattern rather than an observation.
  The first time the Windows job failed with a connection timeout during the
  download step, on a commit whose code was fine and which passed on the other
  three platforms. The step behaved correctly — it failed loudly rather than
  degrading to silent skips — and a re-run succeeded. But a build that goes red
  because a third-party web server was briefly unreachable trains people to
  re-run reflexively, which is precisely the habit that later dismisses a real
  failure. Vendoring those two binaries is the fix; making the step tolerant is
  not.

  The second time was 2026-08-24, and it named which host: four attempts at
  `rarewares.org/files/mp3/lame3.100.1-x64.zip`, all failed, on a commit that was
  a one-line test fix. Both occurrences have been RareWares rather than a GitHub
  release, which is the half of the prediction that has now come true twice and
  the half that says what to vendor first. It also cost something the first
  occurrence did not: the failing step is before `Test`, so **the run proves
  nothing about the commit** — every later step is skipped, and a Windows-only
  bug on that commit would look exactly like this.

  **And the retry failed too, which rules out "briefly unreachable".** Eight
  attempts across two runs, all refused. Meanwhile the same URL served a
  developer machine in 1.6 seconds, HTTP 200, all 1.2 MB of it — so the host is
  up and the file is there. What is failing is reaching it *from an Azure-hosted
  runner*, which is a different problem with a different fix: retrying harder
  cannot help, and neither can waiting, because nothing is going to change on
  its own. Mirroring is the answer — a GitHub release on this repository, which
  is a host the runners demonstrably reach, since the other four downloads come
  from one.

  Until that happens **Windows CI cannot go green**, for any commit, regardless
  of its code. That is worth stating in those words rather than as a caveat:
  four jobs still prove what they prove, and the Windows column is currently
  measuring the network rather than the tree.
- The Windows SMTC card is captioned **"Unknown app"** above otherwise correct
  track metadata. This is app identity, not metadata: an unpackaged executable
  has none, and Windows derives the name either from an AppUserModelID backed by
  a Start Menu shortcut carrying `System.AppUserModel.ID`, or from a package
  (MSIX, or an external-location "sparse" package). A version resource does not
  do it — `app/XPCog.rc.in` supplies `FileDescription`, which fixes Task Manager
  and the file's properties but leaves the caption unchanged, and
  `AssocQueryString(ASSOCSTR_FRIENDLYAPPNAME)` still answers `XPCog.exe`.
  Microsoft's guidance is that the shortcut is the installer's job, so this waits
  on there being an installer rather than the app writing to the Start menu
  itself.

  **The installer now exists** — `packaging/windows/`, NSIS, `--target installer`
  — and it writes that Start menu shortcut. What it deliberately does *not* write
  is `System.AppUserModel.ID` on it, for the reason set out at the end of this
  entry: the shortcut is one half of a contract whose other half is in the
  application. So the caption is unchanged, and the thing that was blocking it no
  longer is.

  **Measured twice, and neither works.** A version resource's `FileDescription`
  does not change it, and neither does the `FriendlyAppName` that `--register` now
  writes — even though that is the key `AssocQueryString(ASSOCSTR_FRIENDLYAPPNAME)`
  answers with. So file metadata of any kind is ruled out, by experiment rather
  than by inference.

  What settles *why* is one API: `GlobalSystemMediaTransportControlsSession`
  exposes **`SourceAppUserModelId`**. The SMTC identifies a session by AUMID, and
  Microsoft's package-identity overview states that only packaged apps — full MSIX
  or packaged-with-external-location — have identity at run time, with the AUMID
  *derived from the package family name and the declared application ID*. An
  unpackaged process has no AUMID that resolves to a display name, so the media UI
  has nothing to caption the card with.

  The fix is therefore **package identity**, specifically a signed
  external-location ("sparse") package registered by the installer with
  `Add-AppxPackage -ExternalLocation`. That needs an MSIX identity manifest whose
  `Publisher` matches a code-signing certificate's subject, a signed `.msix`, and
  identity metadata in the application manifest — genuine installer work requiring
  a certificate, not something to bolt onto a build target.

  Note what is deliberately *not* done in the meantime:
  `SetCurrentProcessExplicitAppUserModelID`. It is otherwise good practice — the
  Win32 AppUserModelID documentation strongly recommends an explicit ID — but that
  same page requires the same ID to be assigned to every window, shortcut and file
  association the application owns. Setting one half of that contract can leave
  taskbar pinning worse off than the heuristic ID Windows assigns on its own, and
  it would not touch this caption regardless.

  With the installer written, the halves are now: an AUMID on the Start menu
  shortcut (`packaging/windows/XPCog.nsi.in`, `SecStartMenu`, where the comment
  says where it goes), and `SetCurrentProcessExplicitAppUserModelID` plus the same
  ID on every window in the application. Both, or neither — and neither of them
  fixes the caption on their own, because that needs package identity. Still
  neither, therefore, and now for a reason that is one commit's work rather than
  a missing installer.
- **File associations exist but only on request.** `XPCog --register` adds XPCog to
  each supported extension's `OpenWithProgids` under `HKCU`; `--unregister` removes
  it. Never done at startup: an application that claims file types the first time
  it runs has taken them from whatever held them before without asking.

  The installer runs it, as a component on the components page — ticked, visible,
  and untickable, which is a question asked rather than a default taken. `/NOASSOC`
  is how a silent install answers no, because `/S` is precisely the mode in which
  nobody sees the page. Until then this was a feature reachable only by someone
  who had read the source.

  It cannot make itself the *default*, and that is a fact about Windows rather than
  a gap — since Windows 8 the effective default lives in a hash-protected
  `UserChoice` key that only the Settings UI can write. So the registration makes
  XPCog available to choose, and choosing it is the user's step. The extension list
  comes from `PluginRegistry::allExtensions()` rather than being written out
  anywhere, so it cannot fall behind the codecs.

  macOS gets the same list by the route a bundle allows, which is the plist and
  not a run-time call. `xpcog-doctypes` (`tools/doctypes/`) runs after every
  build, reads the registry, and writes `CFBundleDocumentTypes` plus one imported
  type declaration per extension macOS has no type of its own for;
  `app/SpliceDocumentTypes.cmake` puts them into `Info.plist` between two markers.
  Cog's `Info.plist.template` carries the same content by hand — seventy entries
  generated once by a disabled block in `PluginController.mm` and kept in step by
  eye ever since. Two deliberate differences from Windows: the rank is
  `Alternate` everywhere, since a Mac *can* be told to take a default and this
  declines to, and an extension the system already knows as something other than
  audio (`.m`, `.svg`, `.raw`…) is left out rather than offered, where Windows
  offers XPCog for all of them.
- **The interface is English only, on purpose.** The `tr()` calls are all there
  and cost nothing, but the catalogues, `qt_add_translations()`, the `QTranslator`
  at startup and the `:/i18n` resource have been taken back out until the strings
  settle — a catalogue that has to be re-scanned after every wording change is
  upkeep bought before there is a translator to spend it on.
  [`../app/i18n/README.md`](../app/i18n/README.md) says what to put back.
- **Scrobbling is verified against the real Last.fm as far as it can be without
  a person, and no further.** Updated 2026-08-24.

  **What is settled.** `tests/core/test_lastfm_live.cpp` is a hidden case —
  `xpcog-tests "[.lastfmlive]"`, credentials from the environment rather than
  from the build, so it runs against a checkout configured with no key — that
  calls `auth.getToken` against the real service. It passes. That is the whole
  signing path confirmed by the only witness that counts: the parameter set, the
  sorted concatenation, the exclusion of `format`, the MD5, the percent-encoding,
  the transport and the parse of a real reply. It was the item most likely to be
  wrong and the one with no other way to check it, because the server's entire
  complaint about a bad signature is error 13, which names no parameter.

  `auth.getToken` specifically, because it is the only call in the flow that is
  fully signed, reaches the service and needs no human — a request token is
  issued to anyone who asks correctly and is inert until somebody grants it. So
  nothing is scrobbled and no account is touched.

  **The rest was exercised by hand on 2026-08-24** -- the browser grant,
  `auth.getSession`, and scrobbles reaching a real account -- which is the only
  way that half can be checked, since it is behind a step somebody has to press
  Allow in. So the feature is verified end to end; what has no automated witness
  is everything past `auth.getToken`, and it stays that way.

  **One thing the live run corrected**, which is why it was worth doing beyond
  the signature. The test first asserted that a request token is 32 lowercase hex
  characters, reasoning from the API key and secret, which are. It is not: it is
  32 characters of base64url, mixed case with `-` and `_`. Last.fm documents no
  format for it, so the assertion had been invented and only the real service
  could say so. It now checks the property the code depends on — that the token
  survives a URL unescaped — rather than a shape that merely happened to be
  guessed.

- The macOS Now Playing integration is verified by hand, not by test. So are the
  pause and stop fades against a real device: the offline output shows the ramp in
  the capture, but that it sounds like a fade rather than a duck is a listening
  judgement.
- Nothing here, but worth keeping: **the tree is warning-free**, on a clean build,
  on all four CI jobs. That is a recent and hard-won property rather than a
  standing one, and the way it was lost is the point.

  Each compiler emits a different set, and a Windows-only development host sees
  only MSVC's. CI's jobs between them reported nine warnings this host had never
  shown: two `-Wshadow` from GCC (one a `data` that shadowed a `QWidget` member),
  C++20's deprecation of a bitwise operation between two different enumeration
  types, and `-Wdouble-promotion` in five places, three of which only Clang
  reported. Meanwhile a *clean* local rebuild turned up four `C4244`s from
  FFmpeg's own `libavutil/common.h`, which an incremental build had not
  recompiled — those are now suppressed at the source, by passing a codec's
  `INCLUDES` as `SYSTEM` in `xpcog_add_codec()`, since a decoder library's
  warnings are not ours to fix and reading like ours is the harm.

  `C4324` on `RingBuffer`'s deliberate cache-line `alignas` is suppressed
  narrowly, around exactly the three declarations that raise it, rather than
  project-wide — the padding is the entire point of the `alignas`, but switching
  the warning off globally would also hide the next unintended padding somewhere
  it matters.

  So: the list to check is CI's annotations across every job **plus** a clean
  local build, not the incremental log in front of you. Zero is only useful as a
  threshold while it is actually zero.
- **Preferences has no keyboard shortcut on Windows or Linux.**
  `QKeySequence::Preferences` is bound only on macOS, so `ActionRegistry` gives the
  action an empty sequence everywhere else. The menu item works; the keyboard does
  not.
- The `deploy` target's payload was measured at **74.4 MB**, down from 94.8 MB,
  and the shipped SoundFont bank has since added **12.8 MB** to it — the
  measurement below predates that and has not been retaken on a release build.
  The bank is the single largest thing XPCog itself contributes, and it buys
  MIDI that plays on real instruments with no configuration; see "Shipping a
  bank" in `docs/MIDI.md`. That gap was
  being held open on purpose until the visualisation's rendering was decided: if it
  had gone through Qt Quick, `opengl32sw.dll` — Mesa's software GL fallback, 19.7 MB
  of it — is exactly what keeps the application working on a machine with no usable
  GL driver. The spectrum draws with QPainter, so nothing here needs a GL context,
  and `--no-opengl-sw` now drops it. **Reinstate that flag's removal the moment
  anything starts using Qt Quick or a `QOpenGLWidget`.**

  What remains is **19.6 MB of shader compilers** — `dxcompiler.dll`, `dxil.dll`
  and `d3dcompiler_47.dll` — which come with Qt6Gui's RHI and which `windeployqt`
  has no switch to decline. A raster-only application almost certainly never loads
  them, so they could be deleted after deployment; that is not done, because
  "almost certainly" is doing a lot of work in that sentence and the failure mode is
  a missing DLL at startup on someone else's machine.
- Reducing one multichannel layout to a smaller one — 7.1 into quad — still uses a
  positional copy rather than a matrix. Cog runs every reduction through its stereo
  matrix, which would throw away a real quad device's back speakers, so the plain
  copy stays until that case has a matrix of its own.
- Gapless playback against a **real** Windows device — both a cue sheet's spans
  and consecutive loose FLACs — is verified by hand. `OfflineOutput` establishes
  that the seam is sample-exact, which is the part that can be automated; that it
  is also inaudible through WASAPI is not.
- `app/icons/xpcog.icns` was **structurally verified but never rendered**, and has
  since been checked on a Mac and then demoted. `iconutil` parses it and returns
  all ten chunks as PNGs at the sizes they claim, so the hand-built container was
  sound — the concern that a wrong chunk type for a size would be silently
  declined was unfounded. It is now the no-Xcode fallback rather than the bundle's
  icon; see "The macOS icon is a layered source, not a bitmap" above. The Windows
  `.ico` and the Qt resource remain verified on the Windows host, the `.ico` by
  extracting it back out of the linked executable.
- The **Dock menu** on macOS is likewise unrendered here. It compiles in CI, and
  `QMenu::setAsDockMenu()` is Qt's own call, but that the menu carries the right
  items *below* the ones AppKit appends is a thing to look at rather than assert.
- **MPRIS is compiled but not exercised.** CI's Linux job builds it; nothing on
  any of the three hosts has run `playerctl` against it or clicked a panel's media
  widget. Compilation is a weak check for a D-Bus contract, where the failures are
  a wrong variant type or a missing `PropertiesChanged` — both of which produce a
  player that appears on the bus and then quietly does not update.
- MPRIS now reports a `DesktopEntry` of `co.losno.XPCog`, and `packaging/linux/`
  installs the file it names. **Neither end is verified against a running panel.**
  The files validate — `desktop-file-validate` is clean and `appstreamcli
  validate` passes, with one pedantic note about the uppercase in the ID — and
  the install tree is correct, but that a panel actually resolves the transport
  to XPCog's icon and localised name is the same kind of claim as the rest of
  MPRIS here: compiled, plausible, unobserved.
- **The window's desktop identity is now set rather than guessed, but nobody has
  looked at a window yet.** The defaults were wrong on Wayland and not repairable
  from the desktop file: GTK uses `g_get_prgname()` as both the X11 `WM_CLASS`
  instance and the Wayland `app_id`, `gtk_init()` fills it from `argv[0]` —
  `XPCog` — and a Wayland shell matches `app_id` against the desktop file's
  *basename*, `co.losno.XPCog.desktop`, with no `StartupWMClass` equivalent to
  bridge the difference. Checking the wx library settles what it does and does
  not do here: `nm -D` shows it calls `gdk_set_program_class` and never
  `g_set_prgname`, so it sets the class half of the X11 pair and leaves the
  program name alone.

  So `XPCogApp::Initialize` — overridden for this, because wxGTK runs
  `gtk_init()` inside the base implementation and it is the last hook before
  that — calls `platform::applyDesktopIdentity()` and `SetClassName()`, putting
  the application ID in all three places: `app_id`, and both halves of
  `WM_CLASS`. `StartupWMClass` is that same string, so it matches whichever half
  a given shell compares against. See `xpcog/platform/DesktopIdentity.hpp`.

  **What is unverified is the observation, not the reasoning.** No window has
  been inspected on either protocol. Worth doing once, on each:
  `xprop WM_CLASS` under X11, and under Wayland whether the task list shows the
  icon at all — that is the whole symptom, and the player works either way,
  which is what makes it easy to miss.
- MPRIS omits the optional **`LoopStatus` and `Shuffle`** properties, so a panel
  cannot see or change the repeat and shuffle modes even though the playlist has
  both. They map onto `RepeatMode` and `ShuffleMode`, which have three and four
  values against MPRIS's two and one — a mapping worth designing rather than
  guessing at.
