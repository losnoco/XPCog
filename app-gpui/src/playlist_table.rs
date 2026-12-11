//! The playlist, as rows.
//!
//! Written here rather than taken from the component library, whose table
//! selects one row at a time and has no notion of dragging a row: a playlist is
//! selected in ranges and reordered by hand, and both are the point of it. What
//! it is built on is GPUI's uniform list, so only the rows on screen exist, and
//! each of those asks the session for its text when it is drawn — the playlist
//! is never copied to this side of the bridge.
//!
//! **Selection is by track, not by row.** A sort or a filter moves every row and
//! must not move the selection with it, so the set holds `TrackId`s and a row
//! is selected if the track on it is in the set.

use std::collections::HashSet;
use std::ops::Range;

use gpui_kit::component::scroll::ScrollableElement as _;
use gpui_kit::component::{ActiveTheme as _, Icon, IconName, Sizable as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, AppContext as _, Context, DragMoveEvent, Entity, EventEmitter, ExternalPaths, FocusHandle,
    Focusable, InteractiveElement as _, IntoElement, KeyDownEvent, MouseButton, MouseDownEvent,
    ParentElement as _, Pixels, Render, Role, ScrollHandle, ScrollStrategy, SharedString,
    StatefulInteractiveElement as _, Styled as _, UniformListScrollHandle, Window, div, px,
    uniform_list,
};

use crate::commands::PLAYLIST_CONTEXT;
use crate::events::Event;
use crate::ffi::ffi;
use crate::player::Player;
use crate::tr::tr;

/// `PlaylistView::Column`, in its order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Column {
    Status = 0,
    Track = 1,
    Title = 2,
    Artist = 3,
    Album = 4,
    Length = 5,
}

const COLUMNS: [Column; 6] =
    [Column::Status, Column::Track, Column::Title, Column::Artist, Column::Album, Column::Length];
/// `PlaylistView::kNoSort`.
const NO_SORT: i32 = 6;

const DEFAULT_WIDTHS: [f32; 6] = [28., 56., 320., 220., 220., 72.];
const MIN_WIDTH: f32 = 24.;
const ROW_HEIGHT: f32 = 26.;
const HEADER_HEIGHT: f32 = 28.;

/// Where the column widths are kept between runs.
pub const WIDTHS_KEY: &str = "xpcog.gpui.playlist.columns";

const FLAG_CURRENT: u8 = 1;
const FLAG_QUEUED: u8 = 2;
const FLAG_STOP_AFTER: u8 = 4;
const FLAG_ERROR: u8 = 8;

pub enum TableEvent {
    /// A row was double-clicked, or Enter pressed on it.
    Activated(u64),
    SelectionChanged,
}

/// Rows being dragged to a new place in the same playlist.
#[derive(Clone)]
struct DraggedRows {
    ids: Vec<u64>,
}

/// What follows the pointer while rows are dragged.
struct DragLabel(SharedString);

impl Render for DragLabel {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        div()
            .px_2()
            .py_1()
            .rounded(cx.theme().radius)
            .bg(cx.theme().popover)
            .text_color(cx.theme().popover_foreground)
            .border_1()
            .border_color(cx.theme().border)
            .text_sm()
            .child(self.0.clone())
    }
}

/// A column edge being dragged.
#[derive(Clone)]
struct ResizeColumn(usize);

struct Invisible;

impl Render for Invisible {
    fn render(&mut self, _: &mut Window, _: &mut Context<Self>) -> impl IntoElement {
        div()
    }
}

pub struct PlaylistTable {
    player: Entity<Player>,
    focus: FocusHandle,
    scroll: UniformListScrollHandle,
    /// Sideways, for columns wider than the window between them.
    sideways: ScrollHandle,
    widths: [f32; 6],
    headings: [SharedString; 6],
    selected: HashSet<u64>,
    /// Where a Shift-click or Shift-arrow extends from.
    anchor: Option<u64>,
    /// The row the keyboard is on.
    cursor: Option<u64>,
}

impl EventEmitter<TableEvent> for PlaylistTable {}

impl Focusable for PlaylistTable {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl PlaylistTable {
    pub fn new(player: Entity<Player>, cx: &mut Context<Self>) -> Self {
        cx.subscribe(&player, |this, _, event: &Event, cx| match event {
            Event::PlaylistRebuilt => {
                this.prune(cx);
                cx.notify();
            }
            Event::PlaylistRowChanged(_)
            | Event::PlaylistsChanged
            | Event::TrackChanged { .. }
            | Event::TracksUpdated => cx.notify(),
            Event::RevealRequested(track) => {
                this.reveal(*track, cx);
            }
            _ => {}
        })
        .detach();

        let mut widths = DEFAULT_WIDTHS;
        let saved = player.read(cx).ffi().setting(WIDTHS_KEY);
        for (width, text) in widths.iter_mut().zip(saved.split(',')) {
            if let Ok(value) = text.trim().parse::<f32>() {
                if value >= MIN_WIDTH {
                    *width = value;
                }
            }
        }

        Self {
            player,
            focus: cx.focus_handle(),
            scroll: UniformListScrollHandle::new(),
            sideways: ScrollHandle::new(),
            widths,
            headings: COLUMNS.map(|column| ffi::column_heading(column as i32).into()),
            selected: HashSet::new(),
            anchor: None,
            cursor: None,
        }
    }

    /// The selected tracks, in the order they are on screen.
    pub fn selected_tracks(&self, cx: &App) -> Vec<u64> {
        let player = self.player.read(cx).ffi();
        let mut rows: Vec<(i64, u64)> = self
            .selected
            .iter()
            .map(|&id| (player.row_for_track(id), id))
            .filter(|(row, _)| *row >= 0)
            .collect();
        rows.sort_unstable();
        rows.into_iter().map(|(_, id)| id).collect()
    }

    pub fn select_all(&mut self, cx: &mut Context<Self>) {
        let player = self.player.read(cx).ffi();
        self.selected = (0..player.row_count()).map(|row| player.track_at(row)).collect();
        self.changed(cx);
    }

    /// Puts `track` on screen and selects it alone. False when the filter hides
    /// it, or it is in a playlist that is not the one shown.
    pub fn reveal(&mut self, track: u64, cx: &mut Context<Self>) -> bool {
        let row = self.player.read(cx).ffi().row_for_track(track);
        let Ok(row) = usize::try_from(row) else { return false };
        self.selected = HashSet::from([track]);
        self.anchor = Some(track);
        self.cursor = Some(track);
        self.scroll.scroll_to_item(row, ScrollStrategy::Center);
        self.changed(cx);
        true
    }

    /// The column widths, as they are kept between runs.
    pub fn widths_text(&self) -> String {
        self.widths.map(|w| format!("{w:.0}")).join(",")
    }

    fn changed(&mut self, cx: &mut Context<Self>) {
        cx.emit(TableEvent::SelectionChanged);
        cx.notify();
    }

    /// Drops tracks that are no longer in the view from the selection.
    fn prune(&mut self, cx: &mut Context<Self>) {
        if self.selected.is_empty() {
            return;
        }
        let player = self.player.read(cx).ffi();
        let before = self.selected.len();
        self.selected.retain(|&id| player.row_for_track(id) >= 0);
        if self.selected.len() != before {
            cx.emit(TableEvent::SelectionChanged);
        }
    }

    fn row_of(&self, track: Option<u64>, cx: &App) -> Option<usize> {
        let row = self.player.read(cx).ffi().row_for_track(track?);
        usize::try_from(row).ok()
    }

    fn select_range(&mut self, from: usize, to: usize, cx: &App) {
        let player = self.player.read(cx).ffi();
        let (low, high) = if from <= to { (from, to) } else { (to, from) };
        self.selected = (low..=high).map(|row| player.track_at(row)).collect();
    }

    fn click(&mut self, row: usize, event: &MouseDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        window.focus(&self.focus, cx);
        let track = self.player.read(cx).ffi().track_at(row);
        if event.click_count >= 2 {
            cx.emit(TableEvent::Activated(track));
            return;
        }
        if event.modifiers.shift {
            let from = self.row_of(self.anchor, cx).unwrap_or(row);
            self.select_range(from, row, cx);
        } else if event.modifiers.secondary(cx) {
            if !self.selected.remove(&track) {
                self.selected.insert(track);
            }
            self.anchor = Some(track);
        } else {
            // A press on a row that is already selected keeps the selection, so
            // that several rows can be picked up and dragged together.
            if !self.selected.contains(&track) {
                self.selected = HashSet::from([track]);
            }
            self.anchor = Some(track);
        }
        self.cursor = Some(track);
        self.changed(cx);
    }

    /// A plain click that turned out not to be the start of a drag: the row
    /// alone, which is what releasing over one of several selected rows means.
    fn click_released(&mut self, row: usize, cx: &mut Context<Self>) {
        let track = self.player.read(cx).ffi().track_at(row);
        if self.selected.len() > 1 && self.selected.contains(&track) {
            self.selected = HashSet::from([track]);
            self.changed(cx);
        }
    }

    fn secondary_click(&mut self, row: usize, window: &mut Window, cx: &mut Context<Self>) {
        window.focus(&self.focus, cx);
        let track = self.player.read(cx).ffi().track_at(row);
        if !self.selected.contains(&track) {
            self.selected = HashSet::from([track]);
            self.anchor = Some(track);
            self.cursor = Some(track);
            self.changed(cx);
        }
    }

    fn key(&mut self, event: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        let count = self.player.read(cx).ffi().row_count();
        if count == 0 {
            return;
        }
        let page = ((window.viewport_size().height / px(ROW_HEIGHT)) as usize).max(2) - 1;
        let current = self.row_of(self.cursor, cx);
        let target = match event.keystroke.key.as_str() {
            "up" => current.map_or(0, |row| row.saturating_sub(1)),
            "down" => current.map_or(0, |row| (row + 1).min(count - 1)),
            "pageup" => current.map_or(0, |row| row.saturating_sub(page)),
            "pagedown" => current.map_or(0, |row| (row + page).min(count - 1)),
            "home" => 0,
            "end" => count - 1,
            "enter" => {
                if let Some(track) = self.cursor {
                    cx.emit(TableEvent::Activated(track));
                }
                cx.stop_propagation();
                return;
            }
            _ => return,
        };
        cx.stop_propagation();
        let track = self.player.read(cx).ffi().track_at(target);
        if event.keystroke.modifiers.shift {
            let from = self.row_of(self.anchor, cx).unwrap_or(target);
            self.select_range(from, target, cx);
        } else {
            self.selected = HashSet::from([track]);
            self.anchor = Some(track);
        }
        self.cursor = Some(track);
        self.scroll.scroll_to_item(target, ScrollStrategy::Nearest);
        self.changed(cx);
    }

    fn sort_by(&mut self, column: Column, cx: &mut Context<Self>) {
        if column == Column::Status {
            return;
        }
        // Ascending, descending, then back to the playlist's own order.
        let (now, ascending) = {
            let player = self.player.read(cx).ffi();
            (player.sort_column(), player.sort_ascending())
        };
        let (next, ascending) = if now != column as i32 {
            (column as i32, true)
        } else if ascending {
            (column as i32, false)
        } else {
            (NO_SORT, true)
        };
        self.player.update(cx, |player, _| player.ffi_mut().set_sort(next, ascending));
        cx.notify();
    }

    fn drop_rows(&mut self, dragged: &DraggedRows, onto_row: Option<usize>, cx: &mut Context<Self>) {
        let anchor = match onto_row {
            Some(row) => self.player.read(cx).ffi().track_at(row),
            None => 0, // kInvalidTrackId: the end
        };
        if dragged.ids.contains(&anchor) {
            return;
        }
        let ids = dragged.ids.clone();
        self.player.update(cx, |player, _| player.ffi_mut().move_tracks(&ids, anchor));
    }

    fn drop_files(&mut self, paths: &ExternalPaths, onto_row: Option<usize>, cx: &mut Context<Self>) {
        let files: Vec<String> =
            paths.paths().iter().map(|path| path.to_string_lossy().into_owned()).collect();
        if files.is_empty() {
            return;
        }
        let at = onto_row.and_then(|row| i64::try_from(row).ok()).unwrap_or(-1);
        self.player.update(cx, |player, _| player.ffi_mut().add_paths(&files, at));
    }

    fn total_width(&self) -> Pixels {
        px(self.widths.iter().sum::<f32>() + 16.)
    }

    fn render_header(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let (sorted, ascending) = {
            let player = self.player.read(cx).ffi();
            (player.sort_column(), player.sort_ascending())
        };
        let theme = cx.theme();
        h_flex()
            .id("playlist-header")
            .role(Role::Row)
            .h(px(HEADER_HEIGHT))
            .w_full()
            .min_w(self.total_width())
            .flex_shrink_0()
            .bg(theme.table_head)
            .text_color(theme.table_head_foreground)
            .text_sm()
            .border_b_1()
            .border_color(theme.border)
            .children(COLUMNS.iter().enumerate().map(|(ix, &column)| {
                let is_sorted = sorted == column as i32;
                h_flex()
                    .id(("playlist-th", ix))
                    .role(Role::ColumnHeader)
                    // The first column's heading is blank to the eye; it
                    // still has to be called something.
                    .aria_label(if column == Column::Status {
                        tr("Status").into()
                    } else {
                        self.headings[ix].clone()
                    })
                    .aria_column_index(ix + 1)
                    .relative()
                    .w(px(self.widths[ix]))
                    .h_full()
                    .flex_shrink_0()
                    .px_2()
                    .gap_1()
                    .overflow_hidden()
                    .when(column == Column::Length || column == Column::Track, |this| {
                        this.justify_end()
                    })
                    .child(div().truncate().child(self.headings[ix].clone()))
                    .when(is_sorted, |this| {
                        this.child(
                            Icon::new(if ascending {
                                IconName::ChevronUp
                            } else {
                                IconName::ChevronDown
                            })
                            .xsmall(),
                        )
                    })
                    .when(column != Column::Status, |this| {
                        this.cursor_pointer().on_click(cx.listener(move |table, _, _, cx| {
                            table.sort_by(column, cx);
                        }))
                    })
                    .child(
                        // The edge. Wider than it is drawn, so it can be caught.
                        div()
                            .id(("playlist-th-edge", ix))
                            .absolute()
                            .top_0()
                            .right_0()
                            .w(px(6.))
                            .h_full()
                            .cursor_col_resize()
                            .border_r_1()
                            .border_color(theme.border)
                            .on_click(|_, _, cx| cx.stop_propagation())
                            .on_drag(ResizeColumn(ix), |_, _, _, cx| {
                                cx.stop_propagation();
                                cx.new(|_| Invisible)
                            }),
                    )
            }))
    }

    fn render_rows(
        &mut self,
        range: Range<usize>,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) -> Vec<impl IntoElement + use<>> {
        struct RowData {
            row: usize,
            track: u64,
            flags: u8,
            cells: [SharedString; 6],
        }
        let rows: Vec<RowData> = {
            let player = self.player.read(cx).ffi();
            range
                .map(|row| RowData {
                    row,
                    track: player.track_at(row),
                    flags: player.row_flags(row),
                    cells: COLUMNS.map(|column| player.cell_text(row, column as i32).into()),
                })
                .collect()
        };
        let widths = self.widths;
        let total = self.total_width();
        let dragged_ids = self.selected.clone();

        rows.into_iter()
            .map(|data| {
                let theme = cx.theme();
                let row = data.row;
                let selected = self.selected.contains(&data.track);
                let current = data.flags & FLAG_CURRENT != 0;
                let failed = data.flags & FLAG_ERROR != 0;
                // Title, artist, album -- those of them the track has.
                let label: SharedString = [&data.cells[2], &data.cells[3], &data.cells[4]]
                    .into_iter()
                    .filter(|text| !text.is_empty())
                    .map(|text| text.as_ref())
                    .collect::<Vec<&str>>()
                    .join(", ")
                    .into();
                let drag_label: SharedString = if dragged_ids.len() > 1 && selected {
                    crate::tr::trnf("%zu track", "%zu tracks", dragged_ids.len(), &[&dragged_ids.len()])
                        .into()
                } else {
                    data.cells[2].clone()
                };
                let drag_ids: Vec<u64> = if selected {
                    dragged_ids.iter().copied().collect()
                } else {
                    vec![data.track]
                };

                h_flex()
                    .id(("playlist-row", row))
                    .role(Role::Row)
                    .aria_label(label)
                    .aria_selected(selected)
                    .aria_row_index(row + 1)
                    .h(px(ROW_HEIGHT))
                    .w_full()
                    .min_w(total)
                    .text_sm()
                    .when(row % 2 == 1, |this| this.bg(theme.table_even))
                    .when(selected, |this| this.bg(theme.table_active))
                    .when(!selected, |this| this.hover(|style| style.bg(theme.table_hover)))
                    .when(current, |this| this.font_weight(gpui_kit::FontWeight::SEMIBOLD))
                    .when(failed, |this| this.text_color(theme.danger))
                    .drag_over::<DraggedRows>(|style, _, _, cx| {
                        style.border_t_2().border_color(cx.theme().drag_border)
                    })
                    .drag_over::<ExternalPaths>(|style, _, _, cx| {
                        style.border_t_2().border_color(cx.theme().drag_border)
                    })
                    .on_mouse_down(
                        MouseButton::Left,
                        cx.listener(move |table, event, window, cx| {
                            table.click(row, event, window, cx);
                        }),
                    )
                    .on_mouse_down(
                        MouseButton::Right,
                        cx.listener(move |table, _, window, cx| {
                            table.secondary_click(row, window, cx);
                        }),
                    )
                    .on_click(cx.listener(move |table, event: &gpui_kit::ClickEvent, _, cx| {
                        if !event.modifiers().shift && !event.modifiers().secondary(cx) {
                            table.click_released(row, cx);
                        }
                    }))
                    .on_drag(DraggedRows { ids: drag_ids }, move |_, _, _, cx| {
                        cx.stop_propagation();
                        cx.new(|_| DragLabel(drag_label.clone()))
                    })
                    .on_drop(cx.listener(move |table, dragged: &DraggedRows, _, cx| {
                        cx.stop_propagation();
                        table.drop_rows(dragged, Some(row), cx);
                    }))
                    .on_drop(cx.listener(move |table, paths: &ExternalPaths, _, cx| {
                        cx.stop_propagation();
                        table.drop_files(paths, Some(row), cx);
                    }))
                    .children(COLUMNS.iter().enumerate().map(|(ix, &column)| {
                        let cell = div()
                            .id(("cell", ix))
                            .role(Role::Cell)
                            .aria_column_index(ix + 1)
                            .when(column != Column::Status, |this| {
                                this.aria_label(data.cells[ix].clone())
                            })
                            .w(px(widths[ix]))
                            .flex_shrink_0()
                            .px_2()
                            .overflow_hidden();
                        match column {
                            Column::Status => cell.px_1().child(status_mark(data.flags, cx)),
                            Column::Track | Column::Length => cell
                                .text_right()
                                .text_color(theme.muted_foreground)
                                .child(div().truncate().child(data.cells[ix].clone())),
                            _ => cell.child(div().truncate().child(data.cells[ix].clone())),
                        }
                    }))
            })
            .collect()
    }
}

/// The first column: what the row is doing, as a picture with a name.
fn status_mark(flags: u8, cx: &App) -> impl IntoElement {
    let (icon, name) = if flags & FLAG_ERROR != 0 {
        (Some(IconName::TriangleAlert), tr("Could not be opened"))
    } else if flags & FLAG_CURRENT != 0 {
        (Some(IconName::Play), tr("Playing"))
    } else if flags & FLAG_STOP_AFTER != 0 {
        (Some(IconName::CircleX), tr("Stop after this track"))
    } else if flags & FLAG_QUEUED != 0 {
        (Some(IconName::Plus), tr("Queued"))
    } else {
        (None, String::new())
    };
    div().id("mark").when_some(icon, |this, icon| {
        this.role(Role::Image)
            .aria_label(name)
            .child(Icon::new(icon).xsmall().text_color(cx.theme().primary))
    })
}

impl Render for PlaylistTable {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let count = self.player.read(cx).ffi().row_count();
        let header = self.render_header(cx).into_any_element();
        let theme = cx.theme();
        let empty = count == 0;

        v_flex()
            .id("playlist")
            .role(Role::Table)
            .aria_label(tr("Playlist"))
            .aria_row_count(count)
            .aria_column_count(COLUMNS.len())
            .key_context(PLAYLIST_CONTEXT)
            .track_focus(&self.focus)
            .on_key_down(cx.listener(Self::key))
            .relative()
            .size_full()
            .overflow_hidden()
            .bg(theme.table)
            .on_drag_move(cx.listener(|table, event: &DragMoveEvent<ResizeColumn>, _, cx| {
                let ix = event.drag(cx).0;
                let left: f32 = table.widths[..ix].iter().sum();
                // In the columns' own terms: the offset is negative once the
                // table has been scrolled to the right.
                let pointer = f32::from(
                    event.event.position.x - event.bounds.left() - table.sideways.offset().x,
                );
                let width = (pointer - left).max(MIN_WIDTH);
                if (table.widths[ix] - width).abs() >= 0.5 {
                    table.widths[ix] = width;
                    cx.notify();
                }
            }))
            .child(
                // The header and the rows scroll sideways as one, so a heading
                // stays over its column. Up and down is the list's own.
                div()
                    .id("playlist-sideways")
                    .size_full()
                    .overflow_x_scroll()
                    // Sideways only for a sideways gesture. Without this GPUI
                    // gives a scroller with one axis the wheel's other one,
                    // and the playlist slid across as it scrolled down.
                    .restrict_scroll_to_axis()
                    .track_scroll(&self.sideways)
                    .child(
                        v_flex()
                            .h_full()
                            .w_full()
                            .min_w(self.total_width())
                            .flex_shrink_0()
                            .child(header)
                            .child(
                div()
                    .id("playlist-body")
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .on_drop(cx.listener(|table, dragged: &DraggedRows, _, cx| {
                        table.drop_rows(dragged, None, cx);
                    }))
                    .on_drop(cx.listener(|table, paths: &ExternalPaths, _, cx| {
                        table.drop_files(paths, None, cx);
                    }))
                    .when(empty, |this| {
                        this.flex().items_center().justify_center().child(
                            div()
                                .text_color(theme.muted_foreground)
                                .child(tr("Drop music here, or open some from the File menu")),
                        )
                    })
                    .when(!empty, |this| {
                        this.child(
                            uniform_list(
                                "playlist-rows",
                                count,
                                cx.processor(|table, range, window, cx| {
                                    table.render_rows(range, window, cx)
                                }),
                            )
                            .track_scroll(&self.scroll)
                            .size_full(),
                        )
                    }),
                            ),
                    ),
            )
            .horizontal_scrollbar(&self.sideways)
    }
}
