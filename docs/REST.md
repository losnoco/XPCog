# The REST remote control

An HTTP/JSON API over the transport, the playlists, the DSP chain, the settings
and the cover art, with a generated OpenAPI 3.1 document and an interactive
reference served beside it.

**The API is Cog's.** The routes, the requests, the answers and the status codes
are those of Cog's remote control (`CogRemoteControl/openapi.yaml` in Cog's
tree), under the same `/v1` prefix, so a client written for one player drives
the other. What Cog has and this player does not answers **501**; what this
player has and Cog does not sits beside Cog's routes and is marked. Both lists
are under **Endpoints** below.

It is off in a default build and off again at run time. `XPCOG_WITH_REST`
decides whether a server is compiled; `remoteEnable` decides whether it ever
binds; and the bind defaults to loopback. See **Why the socket is answered
twice** below — that arrangement is deliberate and it is the point of the
feature's shape.

```sh
# In the player: Preferences -> Remote. Or headless:
xpcog-cli serve --port 8080

curl -H "Authorization: Bearer $TOKEN" localhost:8080/v1/status
xdg-open http://localhost:8080/v1/docs
```

## The shape of it

```
                       ┌─ uicore/src/AppPlayerControl (hops via Session's dispatcher)
core/src/remote/ ──────┤
  Router + route table └─ tools/cli/CliPlayerControl (SerialExecutor stands in
  OpenApi                                             for the interface thread)
  CallGate ── calls ──▶ IPlayerControl   (pure interface, core, no JSON)
  RemoteServer (cpp-httplib, behind a pimpl)
```

`RemoteServer::handle()` is the whole request pipeline — the Host and Origin
checks, auth, routing, validation, dispatch, serialisation — and it takes a struct and answers with a
struct. cpp-httplib sits outside it and does nothing but convert. That is why
almost every test of this subsystem binds no socket at all, and why the one that
does is testing the socket rather than the API.

## Threading, and why there is a gate

Requests arrive on cpp-httplib's threads. Nearly nothing in this program may be
touched from one: `Playlist`, `PlaylistView`, `UndoStack`, `Library`, `Settings`
and `Signal` are unlocked and single-threaded by convention, and `PluginCache` is
explicitly unsynchronised.

`platform::MediaIntegration` had already solved half of this — take a
`Dispatcher`, hop to the interface thread — but it is fire-and-forget, and an
HTTP request has to come back with something. `CallGate` is the difference. It
posts the work and waits, with three details that are not decoration:

- **The shared state is heap-allocated and captured by value**, never a
  `std::promise` on the caller's stack. A dispatcher may drop what it was
  posted when the interface goes away, and a merely slow interface thread runs the
  closure *after* the wait has timed out. Either would be a use-after-free with a
  delay on it.
- **Dispatch happens before the lock is taken**, so a dispatcher that runs its
  callable inline — `xpcog-cli`'s, and every test's — does not deadlock against
  itself.
- **Two seconds, then 503** with `Retry-After`. Not 504: nothing here is a
  gateway, the interface is busy. A dialog does *not* cause this — the
  interface thread goes on draining its queue behind one — and the real causes
  are a long synchronous handler and shutdown.

**Every route hops, including the read-only ones.** An earlier version of this
document claimed `GET /v1/status` was served from a snapshot pushed in by the
interface; that was never built, and the claim was wrong. The hop costs
microseconds against an idle interface.

What it costs is availability rather than speed: while the interface thread is
busy — a long scan, a slow track opening — the status endpoints answer 503 like
everything else, so a display polling them goes blank instead of showing a
stale-but-true answer. A pushed snapshot would fix that, and that is the reason
to build one if it becomes worth it.

**Nothing on the interface thread may call `handle()`.** It would wait on itself.

## Saying what actually happened

Two places where the easy answer would be a lie, and neither is given.

**409, not 200, for a command that was declined.** `PlaybackController` guards a
start in flight and silently ignores commands while one is running — right for a
menu item, where the gesture is cheap to repeat, and wrong for something that has
to report an outcome. `PlaybackController::busy()` exists so this can be reported.

**`applies_from` on every settings and DSP response.** An equaliser band moves
what is already playing; a ReplayGain mode is read when the next track opens and
cannot. The five answers are `immediately`, `nextTrack`, `nextDeviceOpen`,
`nextScan` and `nextLaunch`, and they come from `uicore/src/SettingEffect.cpp` —
the same table the window's own fan-out switches on, so the API and the player
cannot disagree about it.

**501, not 404, for what is not built.** A route Cog has and this player does
not — the event stream, the web remote — is in the route table and answers 501
with a sentence saying so, and so does a route this host cannot serve: artwork
and ratings under `xpcog-cli serve`, which opens no library, and the signal
path there. 404 is kept for a path that is wrong or a thing that is not there —
a playlist, an entry, a track with no cover — so a client can tell "you
mistyped" from "this player cannot".

## Entries by row, tracks by id

Cog names an entry by its **index**: its zero-based row in the shown playlist,
in the order the table shows it. Those routes are served as Cog serves them, and
each resolves the row and acts on the track inside one hop, so the row cannot
come to mean another track in between.

A row is only as stable as the playlist is still, which is why this player's own
interface names a track by id and why every entry here also carries one. The
routes this player adds — `/v1/tracks/{id}`, the batch edits — take ids.

## Track ids are scoped to a session

Nothing persists a `TrackId`. The same number means a different track after a
restart, so a client that cached one and acted on it later would edit the wrong
thing. `Status` carries a `session_id`, random per launch, and a
`playlist_revision` bumped on every change. **When either moves, re-read.**

## Authentication

A bearer token on every request, checked in constant time, and by default with
**no exemption for loopback** — granted unasked, that would hand every process on
the machine the transport. It is offered as a setting rather than taken as a
default; see *Skipping the token on this machine* below.

Missing, malformed and wrong produce the same 401 down to the byte: a client that
could tell them apart could learn about the token by asking. After five failures
in a minute a peer waits a quarter of a second for each further one, which is the
difference between a 64-character token and one that can be tried at line rate.

The token is 32 bytes from the operating system's cryptographic generator, as 64
hex characters. In the player it lives in the system's secret store, for the reason
`LastFmAccount.hpp` gives about the Last.fm session key: settings are a registry
key or a plist — readable text, backed up, synced — and not where a credential
goes. **With no secret store the server does not start**, and the pane says so;
falling back to `settings.def` is refused deliberately.

`xpcog-cli serve` takes `--token-file`, then `$XPCOG_REMOTE_TOKEN`, then
generates one and prints it.

### Skipping the token on this machine

`remoteLoopbackNoToken` (Preferences → Remote, *Let programs on this computer
connect without the token*; `xpcog-cli serve --local-no-token`) answers a
connection whose peer is in `127.0.0.0/8` or is `::1` without asking for one. Off
by default.

What it is for: driving your own player from a shell, a script or a hotkey
without first getting a credential out of the system password store. What it
costs is stated in the same breath — **every process on the machine can then
control the player**, and that includes a page in a browser that some site talked
into fetching `http://127.0.0.1:7799/`, which is the one way to reach a loopback
server from outside it. That page is what the Host and Origin checks below are
for, and they hold whatever this setting says: a request carrying another
origin's `Origin`, or a `Host` that is a name rather than an address, is refused
before the token is looked at. They are not the same as needing a token.

Loopback and nothing else. The peer is what the socket reports —
`getpeername()`, never a header — so `X-Forwarded-For: 127.0.0.1` is not
loopback, a spoofed source address never completes a handshake, and binding to
`0.0.0.0` does not widen this: a request from another machine needs the token
whatever the setting says. The address is parsed strictly, so
`127.0.0.1.example.com` is not an address at all.

It is the address that decides, not the machine: a program here that connects to
this host's *LAN* address rather than to `127.0.0.1` is a peer like any other and
still needs the token.

### What is *not* behind the token

`/v1/docs`, the two scripts it loads, and the document it renders at
`/v1/openapi.yaml` and `/v1/openapi.json` — the same set Cog leaves open, plus
the 501 that stands where Cog's web remote is. A browser cannot put an
`Authorization` header on a top-level navigation, so a token-gated reference is
a page nobody can open; and the document describes an open-source player's
routes, not this player's contents. Every endpoint still needs the token, which
goes into the page's authentication panel.

The page is Cog's too: Scalar's API reference (`assets/scalar/`, vendored at the
version Cog vendors), with what would reach Scalar's servers switched off and
Cog's Content-Security-Policy on it — `default-src 'none'`, `'self'` for scripts
and fetches. The configuration is a file rather than an inline block, because
`script-src 'self'` blocks inline execution outright.

The document is generated from the route table and is JSON. JSON is YAML, so it
is served as it is under Cog's `.yaml` name rather than re-serialised.

### Host and Origin

Two checks, taken from Cog, on every request and before the token:

- **`Host` must be `localhost` or an IP address** — or, when the server is bound
  beyond loopback, a `.local` name. Anything else is 403 `Host not allowed.`
  This is what stops DNS rebinding: a page on a hostile site whose name is
  re-pointed at `127.0.0.1` reaches this server with its own name still in the
  header. An address cannot be re-pointed.
- **`Origin`, when present, must be this server itself.** Otherwise 403
  `Cross-origin requests are not allowed.` Only a browser sends the header, and
  the only pages served here are this server's own.

And one on the body: **a request body must be sent as `application/json`**
(else 415), which a form on somebody else's page cannot do without a preflight
this server never answers.

A reverse proxy that rewrites `Host` to a name will be refused; have it pass an
address, or not rewrite.

## The security posture, stated plainly

- **Off twice over.** Not built without `XPCOG_WITH_REST`; not listening without
  `remoteEnable`.
- **Loopback by default.** Binding wider is a choice the pane offers and labels.
- **A token from everywhere by default.** Skipping it for this machine is a
  choice the pane offers and labels, and it never extends past loopback.
- **No TLS, and none planned.** A self-signed certificate on a LAN is theatre —
  nothing verifies it, so it stops no one — and it would be a dependency and a
  certificate lifetime to manage for that. **The connection is not encrypted and
  the token travels in a header on every request.** Use it on a network you
  trust, or over a tunnel you already have.
- **No CORS headers at all, and a 403 for another origin.** A page on another
  origin cannot reach the API even holding a stolen token.
- **A 403 for a `Host` that is a name.** Rebinding does not get as far as the
  token.
- **No mDNS or discovery.** The player does not announce itself.
- **`X-Content-Type-Options: nosniff` and `Cache-Control: no-store`** on
  everything.

### What a token grants

Control of playback and the playlist, and — through `POST /v1/playlist/entries`
followed by `GET /v1/playlist/entries/{index}/info` — **read access to the tags of anything the
player can decode, anywhere it can reach.** That is inherent in being able to add
a track, and it is what the token is protecting.

What it deliberately does *not* grant, and the interface header says so: revealing
a file in a file manager, moving one to the trash, or writing a playlist to a
path the request names. Adding a track implies arbitrary *read*; filesystem write
and delete driven by a network peer are a different order of consequence and stay
in the window.

## Why the socket is answered twice

`app/src/SingleInstance.hpp`, in the wxWidgets player, recorded a decision against this program owning a
listening socket at all:

> A listening TCP socket on Windows means the firewall asks the user to approve a
> *music player* wanting network access, which is alarming, unanswerable and
> entirely self-inflicted.

That argument has not gone away, and this feature is shaped by it rather than
around it. The answer is to opt in twice.
The build option decides whether a server exists; the setting decides whether it
listens; and the default bind is loopback, which raises no firewall prompt.

## Endpoints

The generated document at `/v1/openapi.json` (and `/v1/openapi.yaml`) is the
reference — it is produced by walking the same table the router dispatches from,
so it cannot drift — and `/v1/docs` renders it. In outline:

### Cog's

| Group | Endpoints |
| --- | --- |
| Status | `GET /v1/status`; `GET /v1/now-playing`; `GET /v1/now-playing/artwork`; `GET /v1/now-playing/info`; `GET /v1/signal` |
| Transport | `POST /v1/{play,pause,resume,stop,next,previous}` |
| Playback | `GET\|PUT /v1/volume`; `GET\|PUT /v1/position`; `GET\|PUT /v1/shuffle`; `GET\|PUT /v1/repeat`; `PUT /v1/now-playing/rating` |
| Playlists | `GET /v1/playlists`; `GET /v1/playlists/{id}/entries`; `POST /v1/playlists/{id}/show`; `GET /v1/playlist`; `POST /v1/playlist/entries`; `DELETE /v1/playlist/entries/{index}`; `POST /v1/playlist/entries/{index}/{play,queue}`; `PUT /v1/playlist/entries/{index}/rating`; `GET /v1/playlist/entries/{index}/info` |
| Documentation | `GET /v1/openapi.yaml`; `GET /v1/docs`; `GET /v1/docs/api-docs.js`; `GET /v1/docs/scalar.js` |

As in Cog: a command answers **204** with no body; `pause` toggles, `play`
resumes or starts, `resume` only resumes; volume is percent and clamped;
position is seconds and **409** when nothing is playing or the track cannot
seek; shuffle is `off|albums|all` and repeat `none|one|album|all`; a rating is
whole stars 0–5 and 0 removes it; pages default to 200 entries and stop at 1000;
adding entries answers **202**. Arguments are read from the JSON body, then the
query string, and a path parameter wins — so `PUT /v1/volume?volume=40` works —
and a number or a flag may arrive as text.

Errors are `{"error": "…"}`, the sentence, as Cog's are. Beside it this player
adds `code`, a stable name to branch on, and `field` where one argument is at
fault. They are **untranslated**: core has no catalogue and never will, and JSON
keys and error codes are protocol rather than interface text. The signal path's
stage names and details are English for the same reason, whatever language the
window is in.

### Cog's, and not built here: 501

| Endpoint | Why |
| --- | --- |
| `GET /v1/events` | Cog streams changes as Server-Sent Events. Every request here is answered through the gate and closed; a connection held open and written to as the player changes is a different kind of server, and it has not been built. Poll `GET /v1/status`. |
| `GET /`, `GET /web/{file}` | Cog's web remote. There is none here. |

### This player's own

Tagged **XPCog** in the document. Fields this player adds to Cog's objects are
described there as *Not Cog's*: `id`, `stop_after`, `error`, `has_artwork` and
`play_count` on an entry; `stop_after_current`, `playlist_revision` and
`session_id` on the status; `current_offset` on a page; `job_id` on the answer
to adding entries, and `at` on the request.

| Group | Endpoints |
| --- | --- |
| Tracks by id | `GET\|PATCH /v1/tracks/{id}`; `GET /v1/tracks/{id}/artwork` |
| Playlist edits | `DELETE /v1/playlist`; `DELETE /v1/playlist/entries` (`ids`); `POST /v1/playlist/{move,randomize,undo,redo}`; `POST\|DELETE /v1/playlist/queue` |
| Jobs | `GET /v1/jobs/{id}` |
| DSP | `GET\|PUT /v1/dsp/equalizer`; `GET /v1/dsp/equalizer/presets`; `POST /v1/dsp/equalizer/preset` |
| Settings | `GET /v1/settings`; `PATCH /v1/settings`; `GET\|PUT /v1/settings/{key}` |
| Meta | `GET /v1/version`; `GET /v1/openapi.json` |

### What changed from the API before 6.0.0

The old API lived under `/api/v1` with its own shapes, and it is gone rather
than aliased: two spellings of one API is a thing to keep in step for ever.

| Before | Now |
| --- | --- |
| `GET /api/v1/status`, `GET /api/v1/nowplaying` | `GET /v1/status`, `GET /v1/now-playing`, in Cog's shapes |
| `POST transport/{play,pause,playPause,stop,next,previous}` answering the status | `POST /v1/{play,pause,resume,stop,next,previous}` answering 204; `pause` is the toggle |
| `POST transport/play {"trackId"}` | `POST /v1/playlist/entries/{index}/play` |
| `POST transport/seek` (`seconds` or `fraction`) | `PUT /v1/position` (`position`, seconds) |
| `GET\|PUT transport/volume`, linear 0–1, 400 out of range | `GET\|PUT /v1/volume`, percent, clamped |
| `GET\|PUT transport/order` | `GET\|PUT /v1/shuffle`, `GET\|PUT /v1/repeat`; stop-after-current is the setting `alwaysStopAfterCurrent` |
| `GET playlist` (`q`, `items`, `currentRow`) | `GET /v1/playlist` (`query`, `entries`, `current_offset`) |
| `GET\|PATCH playlist/{id}`, `GET playlist/{id}/artwork` | `GET\|PATCH /v1/tracks/{id}`, `GET /v1/tracks/{id}/artwork` |
| `POST playlist/tracks`, `DELETE playlist/tracks` | `POST /v1/playlist/entries`, `DELETE /v1/playlist/entries` |
| `{"error":{"code","message","field"}}` | `{"error": message, "code", "field"}` |
| camelCase keys (`appliesFrom`, `stopAfter`, `playCount`) | snake_case, as Cog's are |
| `/openapi.json` behind the token; `/docs` on Swagger UI | `/v1/openapi.json` and `.yaml`, open; `/v1/docs` on Scalar |

### Where this differs from Cog on Cog's own routes

Deliberate, and small:

- **Playlist ids are numbers in a string** (`"1"`, `"4"`), where Cog's are
  UUIDs. Both are documented as opaque.
- **`GET /v1/signal` says `bit_perfect` when this player left the samples
  alone**, and never `unknown`. Cog holds the device in integer mode and can
  vouch for the path to it; this player hands the system float, so the verdict
  covers what the player did and not what the system's mixer does afterwards.
  Its `status` object carries this engine's numbers — latency, queued audio,
  underruns, the two formats — rather than Core Audio's stream descriptions.
- **The default port is 7799**, not Cog's 7391. Two players on one machine
  should not fight over one port, and existing settings name this one.
- **There is no pairing flow.** The token is copied from Preferences, or the
  listener lets this computer in without one.

### Now playing, in one request

`GET /v1/now-playing` is the endpoint a display wants: the transport state and
the playing track together.

```json
{ "status": "playing", "title": "…", "artist": "…", "album": "…", "url": "…",
  "length": 247.0, "position": 91.3, "seekable": true, "rating": 4, "id": 42 }
```

When nothing is playing it is `{"status":"stopped"}` and still 200 — nothing
playing is a real answer to the question rather than a missing resource, and a
display polling once a second should not have to treat the idle case as an error.

It is one hop, not two: the transport and the track it names are read together,
so a track change cannot land between them. `GET /v1/status` carries the same
object as `now_playing`.

### Several playlists

`GET /v1/playlists` lists them, and says which is `shown` and which is
`playing`; `POST /v1/playlists/{id}/show` brings one to the front without
touching playback.

The entry routes address **the playlist on screen**, since they share the
window's view and commands: a client sees and edits what the listener sees, in
the order the table is sorted, and a change of tab bumps `playlist_revision`.
The transport follows what is playing, which may be another playlist, so
`now_playing` can name a track that `GET /v1/playlist` does not list.
`GET /v1/playlists/{id}/entries` reads any playlist — one that is not shown has
no sort, and is listed in its own order — and `GET /v1/tracks/{id}` finds a
track in any of them.

### Finding the playing track in a long playlist

Each entry carries Cog's `current` flag. A page that does not hold the playing
track has it false on every row, which reads exactly like nothing playing at
all, so `GET /v1/playlist` also answers `current_offset`: where the playing
track sits **in the whole filtered, sorted result**, not within the page you
happened to ask for.

```json
{ "total": 312, "offset": 0, "count": 200, "next_offset": 200,
  "current_offset": 247, "entries": [ … ] }
```

It is absent when nothing is playing or when `query` excludes the playing
track, and it moves with the filter: a track that is fourth overall but third
among the matches reports `2`. An entry's `index` does not move with the filter
— it is always the row, which is what the entry routes take.

A few behaviours worth knowing without reading the whole document:

- `POST /v1/playlist/entries` answers **202**, `added` — how many paths were
  taken, not how many tracks they will turn out to hold — and a `job_id` to
  follow at `GET /v1/jobs/{id}`. A directory of ten thousand files is not
  something to hold a request open for.
- `?query=` filters the response and **does not touch the player's own filter
  box**. A remote read that changed what the user is looking at would be a bug.
- `PATCH /v1/settings` answers **207** when some key was refused and the rest
  took. Neither 200 nor 400 is true of that.
- Session state — `settingsSchemaVersion`, `lastPlaybackStatus`, `miniMode` and
  the rest — is readable and **not writable**, the same rule the Advanced pane
  applies. What the last session did is not a preference.
- **Applying a preset switches the equaliser on**, unless it is Flat — a curve is
  inaudible while the equaliser is off, and a preset that stored 31 numbers and
  changed nothing you could hear would be the same trap the player's own preset
  dropdown already avoids. Flat is excepted because Flat is what somebody reaches
  for to *stop* hearing the equaliser. It never switches one off.
- `GET /v1/dsp/equalizer` reports `preset`, which is the name the curve came from
  or null once a band has been set by hand. Setting one marks it custom, so the
  window's dropdown does not go on naming a curve that is no longer there.
- Playlist edits go through the same undo stack the Edit menu drives, so a track
  deleted from a phone is undone with Ctrl+Z in the window. The label says
  `(remote)` so it is clear where it came from. The per-entry flags — queue,
  stop-after, rating, play count — are not undoable, because they are not
  undoable from the window either.

## What `xpcog-cli serve` cannot do

It exists to prove the seam: a target that links no toolkit at all driving the
same routes. What it cannot do answers **501**, and is listed here and in
`--help` rather than discovered.

| Missing | Why |
| --- | --- |
| Skipping a track that will not open | The hunt for a playable entry is `PlaybackController`'s, and it is app-layer. A bad file stops playback here. |
| `409 Busy` | No `starting_`/`stopping_` guards. The executor serialises instead, so a slow URL holds its queue and requests time out at the gate as 503. |
| Cover art, ratings | Both live in the SQLite library, which this host does not open. Every artwork and rating route answers 501. |
| The signal path | `GET /v1/signal` is worded by `uicore`'s `SignalChain`, beside the catalogue, and this host links neither. |
| More than one playlist | It has the one, listed under the id `1`. |
| Output-device switching under a running stream, resume-at | `PlaybackController`'s. |
| Translated undo labels | core has no catalogue. |
| Any desktop integration | There is no desktop. |

Moving `PlaybackController` into core would collapse most of that table. It
names no toolkit any more — it lives in `uicore/` and is ticked by whoever owns
it — so what is left is the move itself. That is a real and worthwhile refactor,
and it is not this feature's.
