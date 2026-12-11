//! Preferences: a window of pages, one per subject, with a search over all of
//! them. The pages and their rows are the GTK player's, row for row; the
//! sidebar, the search and the typed fields are Kit's `Settings`.
//!
//! Nothing here is applied on a button: a row writes its setting as it
//! changes, and the session does whatever that setting needs done. The pages
//! are rebuilt from the settings each time the window draws, which is what
//! lets a row come and go with another row's value -- the Rubber Band options
//! with the engine, the SoundFont with the synthesiser -- without any of them
//! knowing about the others.

use std::collections::HashMap;

use gpui_kit::component::button::{Button, ButtonVariant};
use gpui_kit::component::color_picker::{ColorPicker, ColorPickerEvent, ColorPickerState};
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::component::link::Link;
use gpui_kit::component::setting::{
    NumberFieldOptions, SelectIndex, SettingField, SettingGroup, SettingItem, SettingPage,
    SettingSection, Settings, SettingsState,
};
use gpui_kit::component::{
    ActiveTheme as _, Disableable as _, Sizable as _, TitleBar, WindowExt as _, h_flex, v_flex,
};
use gpui_kit::{
    App, AppContext as _, ClipboardItem, Context, Entity, Hsla, IntoElement, ParentElement as _,
    PathPromptOptions, Render, Rgba, SharedString, Styled as _, Subscription, Window, div, px,
};

use crate::events::{Effect, Event};
use crate::ffi::ffi::{self, Choice};
use crate::paint::parse_colour;
use crate::panes::speed::SpeedPane;
use crate::player::Player;
use crate::tr::tr;

/// The pages something outside the window can ask for by name.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Page {
    Playlist,
    PitchTempo,
    Visualizers,
}

/// The colour rows, each with the colour it shows when the setting is empty
/// or unreadable.
const COLOURS: [(&str, u32); 6] = [
    ("spectrumBarColor", 0xff8000),
    ("spectrumDotColor", 0xff3b30),
    ("scopeColor", 0x30d158),
    ("scopeBackgroundColor", 0x121214),
    ("waveformPlayedColor", 0x0a84ff),
    ("waveformUnplayedColor", 0x808080),
];

pub struct Preferences {
    player: Entity<Player>,
    state: Entity<SettingsState>,
    colours: HashMap<&'static str, Entity<ColorPickerState>>,
    /// The pitch and tempo sliders: the Speed tool's, without its way here.
    speed: Entity<SpeedPane>,
    /// The ListenBrainz user token, while it is being typed. Never a setting:
    /// it goes to the password store or nowhere.
    token: Entity<InputState>,
    /// Whether this session has a notification area to close to.
    has_tray: bool,
    _subscriptions: Vec<Subscription>,
}

fn hex(colour: Hsla) -> String {
    let rgba = Rgba::from(colour);
    let byte = |channel: f32| (channel.clamp(0., 1.) * 255.).round() as u8;
    format!("#{:02x}{:02x}{:02x}", byte(rgba.r), byte(rgba.g), byte(rgba.b))
}

impl Preferences {
    pub fn new(
        player: Entity<Player>,
        page: Page,
        has_tray: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        let state = cx.new(|cx| SettingsState::new(window, cx));
        let mut subscriptions = Vec::new();

        let mut colours = HashMap::new();
        for (key, fallback) in COLOURS {
            let shown = parse_colour(&player.read(cx).setting(key))
                .unwrap_or_else(|| gpui_kit::rgb(fallback).into());
            let picker = cx.new(|cx| ColorPickerState::new(window, cx).default_value(shown));
            subscriptions.push(cx.subscribe(&picker, move |this, _, event, cx| {
                let ColorPickerEvent::Change(Some(colour)) = event else { return };
                let wanted = hex(*colour);
                // Only the two waveform colours can be empty, and empty there
                // means "follow"; picking a colour is not how that is undone.
                let current = this.player.read(cx).setting(key);
                if current.is_empty() || current.eq_ignore_ascii_case(&wanted) {
                    return;
                }
                this.player.update(cx, |player, _| player.set_setting(key, &wanted));
                cx.notify();
            }));
            colours.insert(key, picker);
        }

        let speed = {
            let player = player.clone();
            cx.new(|cx| SpeedPane::embedded(player, window, cx))
        };
        let token = cx.new(|cx| {
            InputState::new(window, cx).masked(true).placeholder(tr("User token"))
        });
        subscriptions.push(cx.subscribe_in(&token, window, |this, _, event, window, cx| {
            if matches!(event, InputEvent::PressEnter { .. }) {
                this.connect_listenbrainz(window, cx);
            }
        }));
        subscriptions.push(cx.subscribe_in(&player, window, |this, _, event, window, cx| {
            match event {
                Event::EffectApplied { effect: Effect::RefreshSpeed, .. } => {
                    this.speed.update(cx, |pane, cx| pane.refresh(window, cx));
                }
                Event::AccountsChanged => {
                    // Connected: the token has done its work and is not kept
                    // on screen.
                    if this.player.read(cx).ffi().listenbrainz_state().connected {
                        this.token.update(cx, |input, cx| input.set_value("", window, cx));
                    }
                }
                _ => {}
            }
            cx.notify();
        }));

        let this = Self { player, state, colours, speed, token, has_tray, _subscriptions: subscriptions };
        this.show(page, cx);
        this
    }

    /// The order the pages are in, which is the order they are numbered in.
    fn page_names(&self, cx: &App) -> Vec<&'static str> {
        let mut names =
            vec!["general", "playlist", "appearance", "notifications", "visualizers", "output", "pitch-tempo", "midi"];
        if self.player.read(cx).ffi().listenbrainz_state().present {
            names.push("listenbrainz");
        }
        names.extend(["remote", "advanced"]);
        names
    }

    pub fn show(&self, page: Page, cx: &mut Context<Self>) {
        let name = match page {
            Page::Playlist => "playlist",
            Page::PitchTempo => "pitch-tempo",
            Page::Visualizers => "visualizers",
        };
        if let Some(ix) = self.page_names(cx).iter().position(|page| *page == name) {
            self.select(ix, cx);
        }
    }

    pub fn page_count(&self, cx: &App) -> usize {
        self.page_names(cx).len()
    }

    pub fn select(&self, page_ix: usize, cx: &mut Context<Self>) {
        self.state.update(cx, |state, cx| {
            state.set_selected_index(SelectIndex { page_ix, group_ix: None }, cx);
        });
    }

    pub fn selected(&self, cx: &App) -> usize {
        self.state.read(cx).selected_index().page_ix
    }

    fn connect_listenbrainz(&mut self, _: &mut Window, cx: &mut Context<Self>) {
        let token = self.token.read(cx).value().trim().to_string();
        self.player.update(cx, |player, _| player.ffi_mut().listenbrainz_connect(&token));
        cx.notify();
    }
}

// --- rows --------------------------------------------------------------------------

/// What every row is built from: the player, to read and write settings by key.
#[derive(Clone)]
struct Rows {
    player: Entity<Player>,
}

impl Rows {
    fn value(&self, key: &str, cx: &App) -> String {
        self.player.read(cx).setting(key)
    }

    fn on(&self, key: &str, cx: &App) -> bool {
        self.player.read(cx).setting_bool(key)
    }

    fn toggle(&self, label: String, key: &'static str) -> SettingItem {
        let (read, write) = (self.player.clone(), self.player.clone());
        SettingItem::new(
            label,
            SettingField::switch(
                move |cx| read.read(cx).setting_bool(key),
                move |on, cx| {
                    write.update(cx, |player, _| player.set_setting_bool(key, on));
                    cx.refresh_windows();
                },
            ),
        )
    }

    /// A picker over the choices the setting itself declares.
    fn choice(&self, label: String, key: &'static str) -> SettingItem {
        self.picker(label, key, ffi::setting_choices(key))
    }

    /// A picker over `choices`, stored under `key` as it stands.
    fn picker(&self, label: String, key: &'static str, choices: Vec<Choice>) -> SettingItem {
        let write = self.player.clone();
        self.picker_with(label, key, choices, move |value, cx| {
            write.update(cx, |player, _| player.set_setting(key, value));
        })
    }

    /// A picker whose choice is written by `set`, for the ones that are more
    /// than one setting.
    fn picker_with(
        &self,
        label: String,
        key: &'static str,
        choices: Vec<Choice>,
        set: impl Fn(&str, &mut App) + 'static,
    ) -> SettingItem {
        let read = self.player.clone();
        let options: Vec<(SharedString, SharedString)> =
            choices.into_iter().map(|choice| (choice.value.into(), choice.label.into())).collect();
        SettingItem::new(
            label,
            SettingField::scrollable_dropdown(
                options,
                move |cx| read.read(cx).setting(key).into(),
                move |value: SharedString, cx| {
                    set(&value, cx);
                    cx.refresh_windows();
                },
            ),
        )
    }

    fn number(&self, label: String, key: &'static str, min: f64, max: f64, step: f64, whole: bool) -> SettingItem {
        let (read, write) = (self.player.clone(), self.player.clone());
        SettingItem::new(
            label,
            SettingField::number_input(
                NumberFieldOptions { min, max, step },
                move |cx| read.read(cx).setting_f64(key),
                move |value: f64, cx| {
                    let value = value.clamp(min, max);
                    let text =
                        if whole { format!("{}", value.round() as i64) } else { format!("{value}") };
                    write.update(cx, |player, _| player.set_setting(key, &text));
                    cx.refresh_windows();
                },
            ),
        )
    }

    fn text(&self, label: String, key: &'static str) -> SettingItem {
        let (read, write) = (self.player.clone(), self.player.clone());
        SettingItem::new(
            label,
            SettingField::input(
                move |cx| read.read(cx).setting(key).into(),
                move |value: SharedString, cx| {
                    write.update(cx, |player, _| player.set_setting(key, &value));
                },
            ),
        )
    }

    /// A file or folder, shown as its path, with a button for each way of
    /// choosing one.
    fn path(&self, label: String, key: &'static str, folders: bool, files: bool) -> SettingItem {
        let player = self.player.clone();
        let title = label.clone();
        SettingItem::new(
            label,
            SettingField::render(move |_, _, cx| {
                let shown = player.read(cx).setting(key);
                let muted = cx.theme().muted_foreground;
                let button = |id: &'static str, caption: String, folders: bool| {
                    let player = player.clone();
                    let prompt = title.clone();
                    Button::new(id).small().outline().label(caption).on_click(move |_, _, cx| {
                        let chosen = cx.prompt_for_paths(PathPromptOptions {
                            files: !folders,
                            directories: folders,
                            multiple: false,
                            prompt: Some(prompt.clone().into()),
                        });
                        let player = player.clone();
                        cx.spawn(async move |cx| {
                            let Ok(Ok(Some(paths))) = chosen.await else { return };
                            let Some(path) = paths.first() else { return };
                            let path = path.to_string_lossy().into_owned();
                            cx.update(|cx| {
                                player.update(cx, |player, _| player.set_setting(key, &path));
                                cx.refresh_windows();
                            });
                        })
                        .detach();
                    })
                };
                h_flex()
                    .gap_2()
                    .justify_end()
                    .child(div().max_w(px(260.)).truncate().text_xs().text_color(muted).child(shown))
                    .when(folders, |this| this.child(button("folder", tr("Folder..."), true)))
                    .when(files, |this| {
                        let caption = if folders { tr("Archive...") } else { tr("Choose...") };
                        this.child(button("file", caption, false))
                    })
            }),
        )
    }

    fn colour(&self, label: String, state: &Entity<ColorPickerState>) -> SettingItem {
        let state = state.clone();
        let name = label.clone();
        SettingItem::new(
            label,
            SettingField::render(move |_, _, _| {
                ColorPicker::new(&state).small().accessibility_label(name.clone())
            }),
        )
    }

    /// A row that is a page somewhere else.
    fn link(&self, label: String, url: &'static str) -> SettingItem {
        let keyword = label.clone();
        SettingItem::render(move |options, _, _| {
            Link::new(("link", options.item_ix())).href(url).child(label.clone())
        })
        .keywords([keyword])
    }
}

/// Words under the rows they are about. Found by the search like any row.
fn note(text: String) -> SettingItem {
    let keyword = text.clone();
    SettingItem::render(move |_, _, cx| {
        div()
            .w_full()
            .text_xs()
            .text_color(cx.theme().muted_foreground)
            .whitespace_normal()
            .child(text.clone())
    })
    .keywords([keyword])
}

/// A row of buttons, or of anything else that is not a setting.
fn custom<E: IntoElement>(
    keywords: Vec<String>,
    render: impl Fn(&mut Window, &mut App) -> E + 'static,
) -> SettingItem {
    SettingItem::render(move |_, window, cx| render(window, cx)).keywords(keywords)
}

use gpui_kit::prelude::FluentBuilder as _;

// --- pages -------------------------------------------------------------------------

impl Preferences {
    fn general(&self, rows: &Rows) -> SettingPage {
        let language = {
            let player = self.player.clone();
            rows.picker_with(tr("Language"), "language", ffi::languages(), move |code, cx| {
                player.update(cx, |player, _| {
                    player.set_setting("language", code);
                    // A restart is what applies it, so it has to be on disk
                    // before one.
                    player.ffi_mut().sync_settings();
                });
            })
        };
        let http = ffi::http_available();
        let lyrics = if http {
            vec![
                rows.toggle(tr("Look up lyrics on LRCLIB when the file has none"), "enableLrclib"),
                note(tr("The artist, title, album and length of the track you are looking at are sent to LRCLIB, a free lyrics service with no accounts. Each answer is kept in the library, so a track is asked about once.")),
                rows.link(tr("About LRCLIB"), "https://lrclib.net/"),
                rows.text(tr("API address"), "lrclibUrl"),
            ]
        } else {
            vec![
                rows.toggle(tr("Look up lyrics on LRCLIB when the file has none"), "enableLrclib")
                    .disabled(true),
                note(tr("This build was configured without HTTP support, so it cannot reach LRCLIB.")),
            ]
        };
        let chapters = {
            let player = self.player.clone();
            let choices = vec![
                Choice { value: "ask".into(), label: tr("Ask every time") },
                Choice { value: "rebuild".into(), label: tr("Rebuild the rows") },
                Choice { value: "keep".into(), label: tr("Keep the rows") },
            ];
            rows.picker_with(
                tr("After a save changes a file's chapters"),
                "tagEditorChapterRows",
                choices,
                move |value, cx| {
                    player.update(cx, |player, _| {
                        player.set_setting("tagEditorChapterRows", value);
                        player.ffi_mut().sync_settings();
                    });
                },
            )
        };
        SettingPage::new(tr("General"))
            .group(
                SettingGroup::new()
                    .item(language)
                    .item(note(tr("Restart XPCog to apply.")))
                    .item(rows.number(
                        tr("Streaming buffer (bytes)"),
                        "httpStreamingBufferSize",
                        65536.,
                        134_217_728.,
                        65536.,
                        true,
                    ))
                    .item(note(tr("How much of an internet radio stream is read ahead. Raise it for a slow or distant station."))),
            )
            .group(
                SettingGroup::new()
                    .title(tr("Lyrics"))
                    .item(rows.toggle(tr("Follow timed lyrics line by line"), "lyricsSynced"))
                    .item(note(tr("Off, timed lyrics are shown as plain text, and a file's own lyrics tag is preferred over a .lrc file beside it.")))
                    .items(lyrics),
            )
            .group(
                SettingGroup::new()
                    .title(tr("Tag editor"))
                    .item(chapters)
                    .item(note(tr("Rebuilding replaces the file's rows in every playlist with the chapters it has now. The question's own check writes this choice too."))),
            )
    }

    fn playlist(&self, rows: &Rows) -> SettingPage {
        SettingPage::new(tr("Playlist")).group(
            SettingGroup::new()
                .item(rows.toggle(tr("Stop after every track"), "alwaysStopAfterCurrent"))
                .item(
                    rows.toggle(tr("Follow the playing track in the playlist"), "selectionFollowsPlayback")
                        .description(tr("Move the selection to each track as it starts.")),
                )
                .item(
                    rows.toggle(tr("Keep playing while looking for the next playable track"), "keepPlayingWhileSkipping")
                        .description(tr("When Next or Previous lands on a track that will not open, carry on playing the current one until a playable track is found.")),
                )
                .item(
                    rows.toggle(tr("Resume playback on startup"), "resumePlaybackOnStartup")
                        .description(tr("Continue the last track from where it stopped. The track is selected either way.")),
                )
                .item(rows.toggle(tr("Read cue sheets when adding folders"), "readCueSheetsInFolders"))
                .item(rows.toggle(tr("Read playlists when adding folders"), "readPlaylistsInFolders"))
                .item(
                    rows.toggle(tr("Ignore AppleDouble files"), "skipAppleDoubleFiles")
                        .description(tr("The \"._\" files macOS leaves beside the audio. They keep the track's extension but hold no audio.")),
                ),
        )
    }

    fn appearance(&self, rows: &Rows, cx: &App) -> SettingPage {
        let waveform = rows.on("waveformSeekBar", cx);
        let close_to_tray = rows
            .toggle(tr("Close to tray"), "closeToTray")
            .description(if self.has_tray {
                tr("Closing the window leaves XPCog running in the notification area instead of quitting.")
            } else {
                tr("This session has no notification area to keep XPCog in.")
            })
            .disabled(!self.has_tray);

        // A waveform colour is either the theme's, which is the setting left
        // empty, or one picked here.
        let followed = |follow: String, pick: String, key: &'static str| {
            let following = rows.value(key, cx).is_empty();
            let (read, write) = (self.player.clone(), self.player.clone());
            let picker = self.colours[key].clone();
            let follows = SettingItem::new(
                follow,
                SettingField::switch(
                    move |cx| read.read(cx).setting(key).is_empty(),
                    move |on, cx| {
                        let value = if on {
                            String::new()
                        } else {
                            picker.read(cx).value().map(hex).unwrap_or_default()
                        };
                        write.update(cx, |player, _| player.set_setting(key, &value));
                        cx.refresh_windows();
                    },
                ),
            )
            .disabled(!waveform);
            let colour = rows.colour(pick, &self.colours[key]).disabled(!waveform || following);
            [follows, colour]
        };

        SettingPage::new(tr("Appearance")).group(
            SettingGroup::new()
                .item(close_to_tray)
                .item(rows.toggle(tr("Keep the mini player on top"), "floatingMiniWindow"))
                .item(
                    rows.toggle(tr("Take the colours from the album art"), crate::theme::SETTING)
                        .description(tr("The accent and a tint for the window, from the playing track's cover. A track without one gets the ordinary colours.")),
                )
                .item(rows.picker(
                    tr("Font"),
                    crate::font::SETTING,
                    crate::font::choices(cx),
                ))
                .item(
                    rows.toggle(tr("Animate the interface"), crate::motion::SETTING)
                        .description(tr("Panes ease in and colours fade from one track's to the next. Off as well whenever the system asks for reduced motion.")),
                )
                .item(
                    rows.toggle(tr("Show the waveform in the seek bar"), "waveformSeekBar")
                        .description(tr("The track's shape behind the playhead, analysed the first time it plays and kept for every play after.")),
                )
                .item(
                    rows.toggle(tr("Rectified: stand the waveform on the bottom edge"), "waveformRectified")
                        .description(tr("Instead of mirroring it about the centre line."))
                        .disabled(!waveform),
                )
                .item(
                    rows.toggle(tr("Logarithmic: draw levels in decibels"), "waveformLogScale")
                        .description(tr("So quiet material is a shape rather than a line."))
                        .disabled(!waveform),
                )
                .item(rows.number(tr("Height"), "waveformHeight", 20., 80., 1., true).disabled(!waveform))
                .items(followed(
                    tr("Played part follows the system accent colour"),
                    tr("Played colour"),
                    "waveformPlayedColor",
                ))
                .items(followed(
                    tr("Unplayed part follows the theme's text colour"),
                    tr("Unplayed colour"),
                    "waveformUnplayedColor",
                )),
        )
    }

    fn notifications(&self, rows: &Rows) -> SettingPage {
        SettingPage::new(tr("Notifications")).group(
            SettingGroup::new()
                .item(rows.toggle(tr("Enable notifications"), "notifications.enable"))
                .item(rows.toggle(tr("Show album art"), "notifications.show-album-art"))
                .item(note(tr("Shown as each track starts. Focus Assist or Do Not Disturb can hold notifications back."))),
        )
    }

    fn visualizers(&self, rows: &Rows) -> SettingPage {
        let bands = {
            let player = self.player.clone();
            let read = self.player.clone();
            let options: Vec<(SharedString, SharedString)> = vec![
                ("false".into(), tr("Musical notes (one bar per semitone)").into()),
                ("true".into(), tr("Even frequency spacing").into()),
            ];
            SettingItem::new(
                tr("Bands"),
                SettingField::dropdown(
                    options,
                    move |cx| if read.read(cx).setting_bool("spectrumFreqMode") { "true" } else { "false" }.into(),
                    move |value: SharedString, cx| {
                        player.update(cx, |player, _| {
                            player.set_setting_bool("spectrumFreqMode", value.as_ref() == "true");
                        });
                        cx.refresh_windows();
                    },
                ),
            )
        };
        let channels = |stereo: &[(&str, String)]| -> Vec<Choice> {
            [("mono", tr("Mono")), ("left", tr("Left")), ("right", tr("Right"))]
                .into_iter()
                .map(|(value, label)| Choice { value: value.into(), label })
                .chain(stereo.iter().map(|(value, label)| Choice { value: (*value).into(), label: label.clone() }))
                .collect()
        };
        SettingPage::new(tr("Visualizers"))
            .group(
                SettingGroup::new()
                    .title(tr("Spectrum"))
                    .item(bands)
                    .item(rows.picker(
                        tr("Channels"),
                        "spectrumChannels",
                        channels(&[
                            ("mirrored", tr("Stereo, mirrored")),
                            ("stacked", tr("Stereo, stacked")),
                            ("overlaid", tr("Stereo, overlaid")),
                        ]),
                    ))
                    .item(rows.colour(tr("Bar colour"), &self.colours["spectrumBarColor"]))
                    .item(rows.colour(tr("Peak colour"), &self.colours["spectrumDotColor"]))
                    .item(rows.toggle(tr("Show peak markers"), "spectrumShowPeaks"))
                    .item(rows.number(tr("Quietest level shown (dB)"), "spectrumFloorDb", -120., -20., 1., true))
                    .item(note(tr("Bars sit on semitones from C0, so the display lines up with the notes being played."))),
            )
            .group(
                SettingGroup::new()
                    .title(tr("Oscilloscope"))
                    .item(rows.picker(
                        tr("Channels"),
                        "scopeChannels",
                        channels(&[("stacked", tr("Stereo, stacked")), ("overlaid", tr("Stereo, overlaid"))]),
                    ))
                    .item(rows.colour(tr("Trace colour"), &self.colours["scopeColor"]))
                    .item(rows.colour(tr("Background"), &self.colours["scopeBackgroundColor"]))
                    .item(rows.number(tr("Stroke width"), "scopeStrokeWidth", 0.5, 6.0, 0.5, false))
                    .item(rows.number(tr("Vertical gain"), "scopeGain", 0.25, 8.0, 0.25, false))
                    .item(rows.number(tr("Window (ms)"), "scopeWindowMs", 5., 100., 1., true))
                    .item(rows.number(tr("Frames per second"), "scopeFrameRate", 15., 120., 1., true))
                    .item(
                        rows.toggle(tr("Hold a steady tone still"), "scopeTrigger")
                            .description(tr("Start each frame at a rising zero crossing, so a tone does not crawl across the display.")),
                    )
                    .item(rows.toggle(tr("Fill under the trace"), "scopeFill"))
                    .item(
                        rows.toggle(tr("Logarithmic scale"), "scopeLogScale")
                            .description(tr("Levels in decibels rather than linear, so quiet material is a shape rather than a line.")),
                    ),
            )
    }

    fn output(&self, rows: &Rows, cx: &App) -> SettingPage {
        let device = {
            let player = self.player.clone();
            let devices = self.player.read(cx).ffi().output_devices();
            rows.picker_with(tr("Output device"), "outputDeviceId", devices, move |id, cx| {
                player.update(cx, |player, _| player.ffi_mut().set_output_device(id));
            })
        };
        SettingPage::new(tr("Output")).group(
            SettingGroup::new()
                .item(device)
                .item(
                    rows.toggle(tr("Play exclusively"), "exclusiveOutput")
                        .description(tr("Use the file's own rate and format instead of the system mixer's. Other applications cannot play while this is active. Falls back to sharing if the device is unavailable.")),
                )
                .item(rows.choice(tr("Volume scaling"), "volumeScaling"))
                .item(rows.choice(tr("Resampler quality"), "resampling"))
                .item(
                    rows.toggle(tr("Decode HDCD"), "enableHDCD")
                        .description(tr("Applies to 16-bit 44.1 kHz stereo only. Files without HDCD codes are unaffected.")),
                )
                .item(
                    rows.toggle(tr("Halve DSD volume"), "halveDSDVolume")
                        .description(tr("DSD is converted with a filter whose gain puts half modulation — as loud as most SACDs go — at full scale. Turn on if a loud SACD rip clips.")),
                )
                .item(
                    rows.toggle(tr("Upmix stereo to surround"), "enableFSurround")
                        .description(tr("Uses FreeSurround. Takes effect when the device is next opened.")),
                )
                .item(rows.toggle(tr("Fade on seek and stop"), "enableFading"))
                .item(
                    rows.toggle(tr("Release the device while paused"), "suspendOutputOnPause")
                        .description(tr("Let other applications use the device while playback is paused. Turn off to keep an exclusive device reserved.")),
                )
                .item(note(tr("Volume scaling and resampler quality apply from the next track. Changing the device moves playback across with a brief gap."))),
        )
    }

    fn pitch_tempo(&self, rows: &Rows, cx: &App) -> SettingPage {
        let engine = rows.value("rubberbandEngine", cx);
        let any = engine != "disabled";
        let varispeed = engine == "varispeed";
        let finer = engine == "finer";
        let rubber = engine == "faster" || finer;

        let mut group = SettingGroup::new().item(rows.choice(tr("Engine"), "rubberbandEngine"));
        if any {
            let speed = self.speed.clone();
            group = group.item(custom(
                vec![tr("Pitch"), tr("Tempo"), tr("Lock pitch and tempo together")],
                move |_, _| speed.clone(),
            ));
        }
        if rubber && !finer {
            group = group
                .item(rows.choice(tr("Transients"), "rubberbandTransients"))
                .item(rows.choice(tr("Detector"), "rubberbandDetector"))
                .item(rows.choice(tr("Phase"), "rubberbandPhase"));
        }
        if rubber {
            // The finer engine has no long window, and a setting left on one
            // reads as standard there.
            let windows: Vec<Choice> = ffi::setting_choices("rubberbandWindow")
                .into_iter()
                .filter(|choice| !(finer && choice.value == "long"))
                .collect();
            let player = self.player.clone();
            let read = self.player.clone();
            let options: Vec<(SharedString, SharedString)> =
                windows.into_iter().map(|choice| (choice.value.into(), choice.label.into())).collect();
            group = group.item(SettingItem::new(
                tr("Window"),
                SettingField::dropdown(
                    options,
                    move |cx| {
                        let stored = read.read(cx).setting("rubberbandWindow");
                        if finer && stored == "long" { "standard".into() } else { stored.into() }
                    },
                    move |value: SharedString, cx| {
                        player.update(cx, |player, _| player.set_setting("rubberbandWindow", &value));
                        cx.refresh_windows();
                    },
                ),
            ));
        }
        if rubber && !finer {
            group = group.item(rows.choice(tr("Smoothing"), "rubberbandSmoothing"));
        }
        if rubber {
            group = group
                .item(rows.choice(tr("Formant"), "rubberbandFormant"))
                .item(rows.choice(tr("Pitch mode"), "rubberbandPitch"))
                .item(rows.choice(tr("Channels"), "rubberbandChannels"));
        }
        if varispeed {
            group = group.item(note(tr("Varispeed resamples, as a record player would: one tempo slider, and the pitch follows it.")));
        }
        SettingPage::new(tr("Pitch & Tempo")).group(group)
    }

    fn midi(&self, rows: &Rows, cx: &App) -> SettingPage {
        let synth = rows.value("midiPlugin", cx);
        let spessa = synth == "Spessa";
        let sc55 = synth == "NukeSc55";
        let mut group = SettingGroup::new().item(rows.choice(tr("Synthesiser"), "midiPlugin"));
        if spessa {
            group = group
                .item(rows.path(tr("SoundFont"), "soundFontPath", false, true))
                .item(rows.path(tr("XG SoundFont"), "soundFontPathXG", false, true));
        }
        if sc55 {
            group = group.item(rows.path(tr("SC-55 ROMs"), "midiRomPath", true, true));
        }
        group = group
            .item(rows.number(tr("Sample rate (Hz)"), "synthSampleRate", 8000., 192_000., 100., true))
            .item(rows.number(tr("Default play time (s)"), "synthDefaultSeconds", 0., 3600., 0.1, false))
            .item(rows.number(tr("Default fade time (s)"), "synthDefaultFadeSeconds", 0., 60., 0.1, false))
            .item(rows.number(tr("Default loop count"), "synthDefaultLoopCount", 0., 10., 1., true));
        if spessa {
            group = group
                .item(note(tr("SpessaSynth needs a bank: any .sf2, .sf3 or .dls. Files that carry their own bank use that instead.")))
                .item(note(tr("Files that announce XG play on the XG SoundFont when it is filled out, and on the SoundFont above when it is not; with neither set, on the XG bank XPCog ships.")));
        }
        if sc55 {
            group = group.item(note(tr("The SC-55 needs its five ROM files, which are not supplied. Choose the folder or the archive they came in; they are recognised by content, so nothing needs renaming. Without them, MIDI plays on the OPL3. It also ignores the sample rate and always renders at its own.")));
        }
        group = group.item(note(tr("These apply to every synthesised format, not only MIDI.")));
        // An acronym, the same in every language.
        SettingPage::new("MIDI").group(group)
    }

    fn listenbrainz(&self, rows: &Rows, cx: &App) -> SettingPage {
        let state = self.player.read(cx).ffi().listenbrainz_state();
        let status = state.text.clone();
        let mut account = SettingGroup::new()
            .item(rows.toggle(tr("Scrobble to ListenBrainz"), "enableListenBrainz").disabled(!state.ready))
            .item(custom(vec![status.clone()], move |_, _| {
                div().w_full().text_sm().whitespace_normal().child(status.clone())
            }));
        if !state.connected {
            let token = self.token.clone();
            let enabled = state.ready && !state.working;
            account = account
                .item(custom(vec![tr("User token")], move |_, _| {
                    Input::new(&token).small().mask_toggle().disabled(!enabled).aria_label(tr("User token"))
                }))
                .item(rows.link(tr("Your ListenBrainz user token"), "https://listenbrainz.org/settings/"));
        }
        let buttons = {
            let player = self.player.clone();
            let token = self.token.clone();
            let (connected, ready, working) = (state.connected, state.ready, state.working);
            custom(vec![tr("Connect"), tr("Disconnect")], move |_, _| {
                let player = player.clone();
                let token = token.clone();
                h_flex().gap_2().child(if connected {
                    Button::new("listenbrainz-forget")
                        .small()
                        .outline()
                        .label(tr("Disconnect"))
                        .disabled(working)
                        .on_click(move |_, _, cx| {
                            player.update(cx, |player, _| player.ffi_mut().listenbrainz_forget());
                            cx.refresh_windows();
                        })
                } else {
                    Button::new("listenbrainz-connect")
                        .small()
                        .outline()
                        .label(tr("Connect"))
                        .disabled(!ready || working)
                        .on_click(move |_, _, cx| {
                            let typed = token.read(cx).value().trim().to_string();
                            player.update(cx, |player, _| player.ffi_mut().listenbrainz_connect(&typed));
                            cx.refresh_windows();
                        })
                })
            })
        };
        account = account.item(buttons).item(note(tr("Plays are sent once you have heard half a track, or four minutes of it, whichever comes first. Tracks under 30 seconds are never scrobbled.")));
        // A proper noun.
        SettingPage::new("ListenBrainz").group(account).group(
            SettingGroup::new()
                .title(tr("Server"))
                .item(rows.text(tr("API address"), "listenBrainzUrl"))
                .item(note(tr("The public service by default. A ListenBrainz you run yourself, or Maloja, takes the same requests at its own address."))),
        )
    }

    fn remote(&self, rows: &Rows, cx: &App) -> SettingPage {
        let state = self.player.read(cx).ffi().remote_state();
        let ready = state.ready;
        let token_row = {
            let token = state.token.clone();
            let player = self.player.clone();
            SettingItem::new(
                tr("Access token"),
                SettingField::render(move |_, _, cx| {
                    let muted = cx.theme().muted_foreground;
                    let copied = token.clone();
                    let player = player.clone();
                    h_flex()
                        .gap_2()
                        .justify_end()
                        .child(div().max_w(px(240.)).truncate().text_xs().text_color(muted).child(token.clone()))
                        .child(Button::new("token-copy").small().outline().label(tr("Copy")).disabled(!ready).on_click(
                            move |_, _, cx| cx.write_to_clipboard(ClipboardItem::new_string(copied.clone())),
                        ))
                        .child(
                            Button::new("token-regenerate")
                                .small()
                                .outline()
                                .label(tr("Regenerate"))
                                .disabled(!ready)
                                .on_click(move |_, window, cx| {
                                    let player = player.clone();
                                    window.open_alert_dialog(cx, move |alert, _, _| {
                                        let player = player.clone();
                                        alert
                                            .title(tr("Regenerate Access Token"))
                                            .description(tr("Every device using the current token will stop working until it is given the new one.\n\nGenerate a new token?"))
                                            .confirm()
                                            .ok_text(tr("Regenerate"))
                                            .ok_variant(ButtonVariant::Danger)
                                            .cancel_text(tr("Cancel"))
                                            .on_ok(move |_, _, cx| {
                                                player.update(cx, |player, _| player.ffi_mut().remote_regenerate());
                                                cx.refresh_windows();
                                                true
                                            })
                                    });
                                }),
                        )
                }),
            )
        };
        let status = state.text.clone();
        let addresses = vec![
            Choice { value: "127.0.0.1".into(), label: tr("This computer only") },
            Choice { value: "0.0.0.0".into(), label: tr("Any computer on the network") },
        ];
        SettingPage::new(tr("Remote")).group(
            SettingGroup::new()
                .item(rows.toggle(tr("Allow remote control over HTTP"), "remoteEnable").disabled(!ready))
                .item(rows.picker(tr("Listen on"), "remoteAddress", addresses))
                .item(rows.number(tr("Port"), "remotePort", 1024., 65535., 1., true))
                .item(rows.toggle(tr("Allow changes, not just reading"), "remoteAllowWrite"))
                .item(
                    rows.toggle(tr("Let programs on this computer connect without the token"), "remoteLoopbackNoToken")
                        .disabled(!ready),
                )
                .item(note(tr("For a script or a command line driving your own player. Any program on this computer can then control it, including a web page that was told to try. Other computers still need the token.")))
                .item(token_row.disabled(!ready))
                .item(custom(vec![status.clone()], move |_, _| {
                    div().w_full().text_sm().whitespace_normal().child(status.clone())
                })),
        )
    }

    /// Every setting with no row of its own above, by its name in
    /// `settings.def`: the point of the page is that nothing is hidden.
    fn advanced(&self, rows: &Rows) -> SettingPage {
        let items = ffi::advanced_settings().into_iter().map(|desc| {
            // The key outlives the window: one leak per setting per opening
            // of Preferences would add up, so each key is leaked once.
            let key = leaked(&desc.key);
            let item = match desc.kind.as_str() {
                "bool" => rows.toggle(desc.ident.clone(), key),
                "int" => rows.number(desc.ident.clone(), key, -1_000_000., 1_000_000., 1., true),
                "double" => rows.number(desc.ident.clone(), key, -1_000_000., 1_000_000., 0.001, false),
                _ => rows.text(desc.ident.clone(), key),
            };
            item.keywords([desc.key.clone()]).disabled(desc.internal)
        });
        SettingPage::new(tr("Advanced")).group(SettingGroup::new().items(items))
    }
}

/// `text` with a `'static` lifetime, the same one each time it is asked for.
fn leaked(text: &str) -> &'static str {
    use std::cell::RefCell;
    use std::collections::HashSet;
    thread_local! {
        static KEPT: RefCell<HashSet<&'static str>> = RefCell::new(HashSet::new());
    }
    KEPT.with(|kept| {
        let mut kept = kept.borrow_mut();
        if let Some(found) = kept.get(text) {
            return *found;
        }
        let made: &'static str = Box::leak(text.to_owned().into_boxed_str());
        kept.insert(made);
        made
    })
}

impl Render for Preferences {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let rows = Rows { player: self.player.clone() };
        let sound = SettingSection::new(tr("Sound"))
            .page(self.output(&rows, cx))
            .page(self.pitch_tempo(&rows, cx))
            .page(self.midi(&rows, cx));
        let mut services = SettingSection::new(tr("Services"));
        if self.player.read(cx).ffi().listenbrainz_state().present {
            services = services.page(self.listenbrainz(&rows, cx));
        }
        services = services.page(self.remote(&rows, cx));

        let settings = Settings::new("preferences")
            .state(&self.state)
            .sidebar_width(px(220.))
            .page(self.general(&rows))
            .page(self.playlist(&rows))
            .page(self.appearance(&rows, cx))
            .page(self.notifications(&rows))
            .page(self.visualizers(&rows))
            .section(sound)
            .section(services)
            .section(SettingSection::new("").page(self.advanced(&rows)));

        let theme = cx.theme();
        v_flex()
            .size_full()
            .bg(theme.background)
            .text_color(theme.foreground)
            .child(TitleBar::new().child(div().text_sm().child(tr("Preferences"))))
            .child(div().flex_1().min_h_0().child(settings))
    }
}

/// The size the window opens at: the GTK dialog's.
pub fn default_size() -> gpui_kit::Size<gpui_kit::Pixels> {
    gpui_kit::size(px(860.), px(640.))
}

#[cfg(test)]
mod tests {
    use gpui_kit::{Hsla, Rgba};

    use super::{hex, leaked};

    #[test]
    fn a_colour_is_written_as_six_hex_digits() {
        let orange: Hsla = Rgba { r: 1.0, g: 0.5, b: 0.0, a: 1.0 }.into();
        assert_eq!(hex(orange), "#ff8000");
    }

    #[test]
    fn a_key_is_leaked_once() {
        assert!(std::ptr::eq(leaked("someKey"), leaked("someKey")));
    }
}
