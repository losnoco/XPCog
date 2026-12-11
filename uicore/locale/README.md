# Translations

One `.po` per language, compiled into the binary. `xpcog.pot` is the template:
every message the interface can show, with no translations in it.

```
uicore/locale/xpcog.pot     the template, regenerated from the sources
uicore/locale/es.po         Spanish
```

## How a message gets here

Mark it in `uicore/src`, in `app-gpui/bridge` or in the Rust crate
(`app-gpui/src`), and nowhere else — `core`, `codecs` and `platform` have no
catalogue to consult. The C++ markers are in `uicore/src/Translations.hpp`, the
Rust ones in `app-gpui/src/tr.rs`, and both end in the same lookup.

```cpp
tr("Open Files")                                  // translated here and now
trn("%zu track", "%zu tracks", n)                 // and the plural of it
trf("Playing %s", title)                          // a sentence with a hole in it
XPCOG_TRANSLATE("&File")                          // marked; looked up later
```

```rust
tr("Open Files")
trn("%zu track", "%zu tracks", n)
trf("Playing %s", &[&title])
```

`XPCOG_TRANSLATE` is for a literal that has to sit in a file-scope table — a
menu row, a settings choice, a field caption — where `tr()` cannot run. Whatever
reads that table calls `tr()` on the way to the screen. In every case the
message must be a string literal: the extractor reads the source, not the
running program.

Then regenerate the template and add the message to each `.po`:

```sh
python tools/extract-messages.py
```

That script replaces `xgettext`; `cmake/CompileCatalog.cmake` replaces `msgfmt`.
Both exist because gettext is not a dependency this project has anywhere else,
and the one platform most of this is built on is the one least likely to have
it. `extract-messages.py` does **not** merge: it writes a fresh template, and the
diff against the committed one is how you see what a change added. If you do have
gettext, `msgmerge --update es.po xpcog.pot` does the merging properly.

It does **report** the drift, though, and that report is the part to read:

```
es.po: 2 missing, 1 obsolete
  missing  'Close to tray'
  missing  'Closing the window leaves XPCog running in the notification area...'
  obsolete 'Closing the window keeps XPCog running'
```

Rewording an English label is the case to watch. It is a **new msgid**: the old
translation goes on sitting in the `.po` answering a question nothing asks any
more, and the reworded label falls back to English -- in one row of one pane,
which is exactly the kind of thing that ships unnoticed. Nothing else catches
it; the build is happy and so are the tests, because a catalogue with a message
missing is a perfectly valid catalogue.

## What is not translated

- **Setting values.** `settings.def` keys and the strings stored under them are
  Cog's, and a Cog plist has to import verbatim. Only the label beside a value is
  language.
- **Equaliser preset names.** They are matched against a track's genre tag, so a
  translated "Rock" would stop matching the tag that chose it. The *Custom* row
  beside them is translated, because it names no preset.
- **File-dialog patterns.** `*.flac;*.mp3` is not language. The description in
  front of each is.
- **Command-line switch names.** `--register` has to be the same word in a
  script whatever the interface is set to. Its help text is translated.
- **The window title's separator.** `Track — XPCog` is a formatting convention;
  making it a message would invite reordering, and a title that does not start
  with the track is a taskbar button that reads "XPCog" forty times.
- **Proper nouns**: XPCog, Cog, Last.fm, MIDI, SoundFont, Rubber Band, the
  format and library names in the About box's licence table, and the SPDX
  identifiers beside them.

## Accelerators

The letter after `&` in a menu label is part of the translation and has to be
reassigned rather than carried across: it must be unique within its menu and it
must be a letter the translated label actually contains. Avoid accented vowels —
several platforms underline them badly.

## Adding a language

1. Copy `xpcog.pot` to `<code>.po`, where `<code>` is what the operating system
   calls the language: `pt_BR`, `fr`, `de`. The filename is the only place the
   build learns it.
2. Fill in `Language:` and `Plural-Forms:` in the header. The plural rule is read
   at run time, so getting it wrong is a wrong sentence rather than a build
   failure.
3. Add the file to `xpcog_add_catalogs()` in `uicore/CMakeLists.txt`.
4. Add the language's own name for itself to `kEndonyms` in
   `uicore/src/Translations.cpp`. Without it the Preferences picker shows the bare
   code, which works and looks like an oversight.

A partly translated `.po` is fine: an empty `msgstr` is dropped at compile time
rather than shown, so an untranslated message falls back to English.
