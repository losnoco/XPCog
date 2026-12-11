//! The session, as the interface holds it.
//!
//! One entity. It owns the C++ `Player` (and through it the engine, the
//! playlists and the settings), it is the only thing that drains the event
//! queue, and it keeps the handful of facts nearly every view wants — what is
//! playing, where it has got to, the status line — so that a view renders from
//! a field rather than from a call across the bridge each frame.
//!
//! Views subscribe to it for [`Event`]s and observe it for those fields.

use std::pin::Pin;
use std::time::Duration;

use cxx::UniquePtr;
use futures::StreamExt as _;
use gpui_kit::{App, AppContext as _, Context, Entity, EventEmitter, Task};

use crate::events::{self, Event, Message};
use crate::ffi::ffi::{self, NowPlaying};

/// How often the desktop's own event sources are serviced; see
/// `platform/EventPump.hpp`. A media key waits at most this long.
const PUMP_INTERVAL: Duration = Duration::from_millis(20);

pub struct Player {
    inner: UniquePtr<ffi::Player>,

    pub now: NowPlaying,
    pub playing: bool,
    pub paused: bool,
    pub position: f64,
    pub duration: f64,
    pub volume: f64,
    pub status: String,
    /// `Some((done, total))` while a scan runs; a total of zero is "still
    /// counting".
    pub scan: Option<(i32, i32)>,

    started: bool,
    _drain: Task<()>,
    _heartbeat: Task<()>,
}

impl EventEmitter<Event> for Player {}

impl Player {
    /// `rehearsal` is the self-test's player; `Bridge.hpp`'s `make_player` says
    /// what that changes.
    pub fn new(rehearsal: bool, cx: &mut App) -> Entity<Self> {
        cx.new(|cx| {
            let (sink, mut messages) = events::channel();
            let inner = ffi::make_player(sink, rehearsal);

            let drain = cx.spawn(async move |this, cx| {
                while let Some(message) = messages.next().await {
                    match message {
                        Message::Task(mut task) => {
                            if let Some(task) = task.as_mut() {
                                task.run();
                            }
                        }
                        Message::Event(event) => {
                            if this.update(cx, |player: &mut Player, cx| player.handle(event, cx)).is_err() {
                                break;
                            }
                        }
                    }
                }
            });

            let heartbeat = cx.spawn(async move |this, cx| {
                let tick = Duration::from_millis(u64::from(ffi::tick_interval_ms()));
                let mut since_tick = Duration::ZERO;
                loop {
                    cx.background_executor().timer(PUMP_INTERVAL).await;
                    since_tick += PUMP_INTERVAL;
                    let due = since_tick >= tick;
                    if due {
                        since_tick = Duration::ZERO;
                    }
                    let alive = this.update(cx, |player: &mut Player, _| {
                        if !player.started {
                            return;
                        }
                        player.ffi_mut().pump();
                        if due {
                            player.ffi_mut().tick();
                        }
                    });
                    if alive.is_err() {
                        break;
                    }
                }
            });

            let volume = inner.volume();
            let status = inner.last_status();
            Player {
                inner,
                now: NowPlaying::default(),
                playing: false,
                paused: false,
                position: 0.0,
                duration: 0.0,
                volume,
                status,
                scan: None,
                started: false,
                _drain: drain,
                _heartbeat: heartbeat,
            }
        })
    }

    /// Attaches the desktop integration and puts the last session back. Once,
    /// after the window exists and the views have subscribed.
    pub fn start(&mut self, native_window: usize) {
        if !self.started {
            self.started = true;
            self.ffi_mut().start(native_window);
        }
    }

    pub fn ffi(&self) -> &ffi::Player {
        self.inner.as_ref().expect("the player outlives every view of it")
    }

    pub fn ffi_mut(&mut self) -> Pin<&mut ffi::Player> {
        self.inner.as_mut().expect("the player outlives every view of it")
    }

    /// A setting, as text; see `Bridge.hpp`'s `setting` for the spellings.
    pub fn setting(&self, key: &str) -> String {
        self.ffi().setting(key)
    }

    pub fn setting_bool(&self, key: &str) -> bool {
        self.ffi().setting(key) == "true"
    }

    pub fn setting_i32(&self, key: &str) -> i32 {
        self.ffi().setting(key).trim().parse().unwrap_or(0)
    }

    pub fn setting_f64(&self, key: &str) -> f64 {
        self.ffi().setting(key).trim().parse().unwrap_or(0.0)
    }

    /// Writes a setting and has the session apply it.
    pub fn set_setting(&mut self, key: &str, value: &str) {
        self.ffi_mut().set_setting(key, value);
    }

    pub fn set_setting_bool(&mut self, key: &str, value: bool) {
        self.ffi_mut().set_setting(key, if value { "true" } else { "false" });
    }

    /// Carries out a command that needs nothing drawn. False means it is the
    /// interface's to deal with.
    pub fn invoke(&mut self, id: i32, selection: &[u64]) -> bool {
        self.ffi_mut().invoke(id, selection)
    }

    pub fn set_volume(&mut self, gain: f64, cx: &mut Context<Self>) {
        self.volume = gain;
        self.ffi_mut().set_volume(gain);
        cx.notify();
    }

    fn handle(&mut self, event: Event, cx: &mut Context<Self>) {
        match &event {
            Event::Status(text) => self.status = text.clone(),
            Event::ScanStarted => self.scan = Some((0, 0)),
            Event::ScanProgress { done, total } => self.scan = Some((*done, *total)),
            Event::ScanFinished => self.scan = None,
            Event::TrackChanged { now, .. } => self.now = now.clone(),
            Event::PlaybackStateChanged { playing, paused } => {
                self.playing = *playing;
                self.paused = *paused;
                if !playing {
                    self.position = 0.0;
                    self.duration = 0.0;
                }
            }
            Event::PositionChanged { seconds, duration } => {
                self.position = *seconds;
                self.duration = *duration;
            }
            Event::VolumeChanged(gain) => self.volume = *gain,
            _ => {}
        }
        cx.emit(event);
        cx.notify();
    }
}
