//! What the session tells the interface, queued.
//!
//! The C++ side publishes on the interface's thread, in the middle of whatever
//! it was doing — a scan inserting rows, a track change half-way through telling
//! the desktop. A GPUI entity cannot be updated from in there: the call that got
//! us into C++ is very often itself inside an update. So nothing is handled
//! where it is raised. Each event is a value pushed onto one channel, and one
//! foreground task (see `player.rs`) takes them off in order.
//!
//! The same channel carries the session's dispatcher. That is not a coincidence
//! of plumbing: a task posted from a decoder thread and an event raised by the
//! task before it have to reach the interface in the order they happened, and
//! one queue is the cheapest way to make that true.

use cxx::UniquePtr;
use futures::channel::mpsc::{UnboundedReceiver, UnboundedSender, unbounded};

use crate::ffi::ffi::{NowPlaying, Task};

/// One thing the session said. Owned data throughout: by the time it is read
/// the entry it described may have been edited or removed.
#[derive(Clone, Debug)]
pub enum Event {
    Status(String),
    PlaylistsChanged,
    PlaylistRebuilt,
    PlaylistRowChanged(usize),
    FilterChanged(String),
    UndoChanged,
    ScanStarted,
    ScanProgress { done: i32, total: i32 },
    ScanFinished,
    TrackChanged { now: NowPlaying, looping: bool },
    PlaybackStateChanged { playing: bool, paused: bool },
    PositionChanged { seconds: f64, duration: f64 },
    EffectApplied { effect: Effect, key: String },
    RevealRequested(u64),
    RaiseRequested,
    QuitRequested,
    VolumeChanged(f64),
    AnnounceTrack { title: String, body: String, cover: Option<Vec<u8>> },
    WaveformUpdated,
    TracksUpdated,
    ChaptersChanged(Vec<String>),
    /// The lyrics asked for with `show_lyrics` have an answer.
    LyricsChanged,
    /// A scrobbling account's state moved.
    AccountsChanged,
}

/// `uicore/src/SettingEffect.hpp`'s `Effect`, in its order. The interface's half
/// of a setting taking hold; the session has done its own by the time this is
/// seen.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Effect {
    None,
    ReloadDsp,
    EqualizerCurve,
    ReopenOutput,
    RefreshSpeed,
    RefreshPanels,
    RefreshSpectrum,
    RefreshScope,
    GenreEqualizer,
    PlaylistMode,
    Volume,
    MiniFloating,
    WaveformSeekBar,
    Scrobbler,
    OnlineLyrics,
    RestartRemote,
    Internal,
}

impl Effect {
    fn from_raw(raw: i32) -> Self {
        const ALL: [Effect; 17] = [
            Effect::None,
            Effect::ReloadDsp,
            Effect::EqualizerCurve,
            Effect::ReopenOutput,
            Effect::RefreshSpeed,
            Effect::RefreshPanels,
            Effect::RefreshSpectrum,
            Effect::RefreshScope,
            Effect::GenreEqualizer,
            Effect::PlaylistMode,
            Effect::Volume,
            Effect::MiniFloating,
            Effect::WaveformSeekBar,
            Effect::Scrobbler,
            Effect::OnlineLyrics,
            Effect::RestartRemote,
            Effect::Internal,
        ];
        usize::try_from(raw).ok().and_then(|i| ALL.get(i).copied()).unwrap_or(Effect::None)
    }
}

pub(crate) enum Message {
    /// The session's dispatcher: run this on the interface's thread.
    Task(UniquePtr<Task>),
    Event(Event),
}

/// The C++ side's handle on the queue. It owns one of these for as long as the
/// session lives.
pub struct Sink {
    queue: UnboundedSender<Message>,
}

pub(crate) fn channel() -> (Box<Sink>, UnboundedReceiver<Message>) {
    let (queue, messages) = unbounded();
    (Box::new(Sink { queue }), messages)
}

impl Sink {
    fn send(&self, event: Event) {
        // A closed channel is the interface going away with the session still
        // winding down, which is not an error and has nobody left to tell.
        let _ = self.queue.unbounded_send(Message::Event(event));
    }

    pub(crate) fn post(&self, task: UniquePtr<Task>) {
        let _ = self.queue.unbounded_send(Message::Task(task));
    }

    pub(crate) fn status(&self, text: &str) {
        self.send(Event::Status(text.to_owned()));
    }
    pub(crate) fn playlists_changed(&self) {
        self.send(Event::PlaylistsChanged);
    }
    pub(crate) fn playlist_rebuilt(&self) {
        self.send(Event::PlaylistRebuilt);
    }
    pub(crate) fn playlist_row_changed(&self, row: usize) {
        self.send(Event::PlaylistRowChanged(row));
    }
    pub(crate) fn filter_changed(&self, text: &str) {
        self.send(Event::FilterChanged(text.to_owned()));
    }
    pub(crate) fn undo_changed(&self) {
        self.send(Event::UndoChanged);
    }
    pub(crate) fn scan_started(&self) {
        self.send(Event::ScanStarted);
    }
    pub(crate) fn scan_progress(&self, done: i32, total: i32) {
        self.send(Event::ScanProgress { done, total });
    }
    pub(crate) fn scan_finished(&self) {
        self.send(Event::ScanFinished);
    }
    pub(crate) fn track_changed(&self, now: NowPlaying, looping: bool) {
        self.send(Event::TrackChanged { now, looping });
    }
    pub(crate) fn playback_state_changed(&self, playing: bool, paused: bool) {
        self.send(Event::PlaybackStateChanged { playing, paused });
    }
    pub(crate) fn position_changed(&self, seconds: f64, duration: f64) {
        self.send(Event::PositionChanged { seconds, duration });
    }
    pub(crate) fn effect_applied(&self, effect: i32, key: &str) {
        self.send(Event::EffectApplied { effect: Effect::from_raw(effect), key: key.to_owned() });
    }
    pub(crate) fn reveal_requested(&self, track: u64) {
        self.send(Event::RevealRequested(track));
    }
    pub(crate) fn raise_requested(&self) {
        self.send(Event::RaiseRequested);
    }
    pub(crate) fn quit_requested(&self) {
        self.send(Event::QuitRequested);
    }
    pub(crate) fn volume_changed(&self, gain: f64) {
        self.send(Event::VolumeChanged(gain));
    }
    pub(crate) fn announce_track(&self, title: &str, body: &str, cover: &[u8]) {
        self.send(Event::AnnounceTrack {
            title: title.to_owned(),
            body: body.to_owned(),
            cover: (!cover.is_empty()).then(|| cover.to_vec()),
        });
    }
    pub(crate) fn waveform_updated(&self) {
        self.send(Event::WaveformUpdated);
    }
    pub(crate) fn tracks_updated(&self) {
        self.send(Event::TracksUpdated);
    }
    pub(crate) fn lyrics_changed(&self) {
        self.send(Event::LyricsChanged);
    }
    pub(crate) fn accounts_changed(&self) {
        self.send(Event::AccountsChanged);
    }

    pub(crate) fn chapters_changed(&self, files: Vec<String>) {
        self.send(Event::ChaptersChanged(files));
    }
}
