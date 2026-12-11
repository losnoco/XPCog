//! The file tree: a folder of music, browsed in place.
//!
//! It lists folders and the files a decoder exists for, folders first, and
//! reads a folder when it is opened rather than the whole tree at once — a
//! music library is the size it is. Opening a row (a double click, or Enter)
//! adds what is selected to the playlist.
//!
//! Unlike the GTK pane's directory model this does not watch the disk: a
//! folder is read again each time it is expanded, and the whole tree when the
//! pane is shown.

use std::collections::HashSet;
use std::path::{Path, PathBuf};

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::{ActiveTheme as _, Icon, IconName, Sizable as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, Context, EventEmitter, FocusHandle, Focusable, InteractiveElement as _, IntoElement,
    KeyDownEvent, MouseButton, MouseDownEvent, ParentElement as _, PathPromptOptions, Render, Role,
    ScrollStrategy, SharedString, StatefulInteractiveElement as _, Styled as _,
    UniformListScrollHandle, Window, div, px, uniform_list,
};

use crate::tr::tr;

const ROW_HEIGHT: f32 = 26.;
const INDENT: f32 = 16.;

pub enum FileTreeEvent {
    /// Rows were opened: add these to the playlist.
    Activated(Vec<String>),
    /// The listener chose a different folder to browse.
    RootChosen(String),
}

#[derive(Clone, Debug, PartialEq)]
struct Row {
    path: PathBuf,
    name: SharedString,
    depth: usize,
    directory: bool,
    expanded: bool,
}

pub struct FileTreePane {
    focus: FocusHandle,
    scroll: UniformListScrollHandle,
    /// Lower case, without the dot.
    extensions: HashSet<String>,
    root: Option<PathBuf>,
    /// The tree as it is on screen: every row of every expanded folder, in order.
    rows: Vec<Row>,
    selected: HashSet<PathBuf>,
    anchor: Option<usize>,
    cursor: Option<usize>,
}

impl EventEmitter<FileTreeEvent> for FileTreePane {}

impl Focusable for FileTreePane {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl FileTreePane {
    pub fn new(extensions: Vec<String>, root: &str, cx: &mut Context<Self>) -> Self {
        let mut pane = Self {
            focus: cx.focus_handle(),
            scroll: UniformListScrollHandle::new(),
            extensions: extensions.into_iter().map(|e| e.to_lowercase()).collect(),
            root: None,
            rows: Vec::new(),
            selected: HashSet::new(),
            anchor: None,
            cursor: None,
        };
        pane.set_root(root, cx);
        pane
    }

    /// Browses `path`. Ignored unless it is a folder that exists: a root that
    /// has gone — an unplugged drive — leaves the pane as it was.
    pub fn set_root(&mut self, path: &str, cx: &mut Context<Self>) -> bool {
        if path.is_empty() || !Path::new(path).is_dir() {
            return false;
        }
        self.root = Some(PathBuf::from(path));
        self.reload(cx);
        true
    }

    /// Reads the tree again, keeping open what was open.
    pub fn reload(&mut self, cx: &mut Context<Self>) {
        let Some(root) = self.root.clone() else { return };
        let open: HashSet<PathBuf> =
            self.rows.iter().filter(|row| row.expanded).map(|row| row.path.clone()).collect();
        self.rows = self.list(&root, 0);
        let mut ix = 0;
        while ix < self.rows.len() {
            if self.rows[ix].directory && open.contains(&self.rows[ix].path) {
                self.expand(ix);
            }
            ix += 1;
        }
        let present: HashSet<&PathBuf> = self.rows.iter().map(|row| &row.path).collect();
        self.selected.retain(|path| present.contains(path));
        self.anchor = None;
        self.cursor = None;
        cx.notify();
    }

    pub fn row_count(&self) -> usize {
        self.rows.len()
    }

    fn shows(&self, name: &str, directory: bool) -> bool {
        if name.starts_with('.') {
            return false;
        }
        if directory {
            return true;
        }
        name.rsplit_once('.').is_some_and(|(_, ext)| self.extensions.contains(&ext.to_lowercase()))
    }

    /// One folder's rows: what it holds that is worth showing, folders first,
    /// each group in the order a person would file them.
    fn list(&self, directory: &Path, depth: usize) -> Vec<Row> {
        let Ok(entries) = std::fs::read_dir(directory) else { return Vec::new() };
        let mut rows: Vec<Row> = entries
            .flatten()
            .filter_map(|entry| {
                let name = entry.file_name().to_string_lossy().into_owned();
                // Followed, so that a link to a folder is a folder.
                let is_directory = entry.path().is_dir();
                self.shows(&name, is_directory).then(|| Row {
                    path: entry.path(),
                    name: name.into(),
                    depth,
                    directory: is_directory,
                    expanded: false,
                })
            })
            .collect();
        rows.sort_by(|a, b| {
            b.directory.cmp(&a.directory).then_with(|| natural(&a.name).cmp(&natural(&b.name)))
        });
        rows
    }

    fn expand(&mut self, ix: usize) {
        let row = &mut self.rows[ix];
        if !row.directory || row.expanded {
            return;
        }
        row.expanded = true;
        let (path, depth) = (row.path.clone(), row.depth + 1);
        let children = self.list(&path, depth);
        self.rows.splice(ix + 1..ix + 1, children);
    }

    fn collapse(&mut self, ix: usize) {
        let row = &mut self.rows[ix];
        if !row.expanded {
            return;
        }
        row.expanded = false;
        let depth = row.depth;
        let end = self.rows[ix + 1..]
            .iter()
            .position(|below| below.depth <= depth)
            .map_or(self.rows.len(), |offset| ix + 1 + offset);
        for gone in self.rows.drain(ix + 1..end) {
            self.selected.remove(&gone.path);
        }
    }

    fn toggle(&mut self, ix: usize, cx: &mut Context<Self>) {
        if self.rows[ix].expanded {
            self.collapse(ix);
        } else {
            self.expand(ix);
        }
        cx.notify();
    }

    fn select_only(&mut self, ix: usize) {
        self.selected = HashSet::from([self.rows[ix].path.clone()]);
        self.anchor = Some(ix);
        self.cursor = Some(ix);
    }

    fn select_range(&mut self, from: usize, to: usize) {
        let (low, high) = if from <= to { (from, to) } else { (to, from) };
        self.selected = self.rows[low..=high].iter().map(|row| row.path.clone()).collect();
        self.cursor = Some(to);
    }

    fn activate(&mut self, cx: &mut Context<Self>) {
        // In the order they are on screen, which is the order they will play in.
        let paths: Vec<String> = self
            .rows
            .iter()
            .filter(|row| self.selected.contains(&row.path))
            .map(|row| row.path.to_string_lossy().into_owned())
            .collect();
        if !paths.is_empty() {
            cx.emit(FileTreeEvent::Activated(paths));
        }
    }

    fn click(&mut self, ix: usize, event: &MouseDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        window.focus(&self.focus, cx);
        if event.click_count >= 2 {
            self.activate(cx);
            return;
        }
        if event.modifiers.shift {
            self.select_range(self.anchor.unwrap_or(ix), ix);
        } else if event.modifiers.secondary(cx) {
            let path = self.rows[ix].path.clone();
            if !self.selected.remove(&path) {
                self.selected.insert(path);
            }
            self.anchor = Some(ix);
            self.cursor = Some(ix);
        } else {
            self.select_only(ix);
        }
        cx.notify();
    }

    fn key(&mut self, event: &KeyDownEvent, _: &mut Window, cx: &mut Context<Self>) {
        if self.rows.is_empty() {
            return;
        }
        let last = self.rows.len() - 1;
        let current = self.cursor;
        let target = match event.keystroke.key.as_str() {
            "up" => current.map_or(0, |ix| ix.saturating_sub(1)),
            "down" => current.map_or(0, |ix| (ix + 1).min(last)),
            "home" => 0,
            "end" => last,
            "right" => {
                if let Some(ix) = current.filter(|&ix| self.rows[ix].directory) {
                    self.expand(ix);
                    cx.notify();
                }
                cx.stop_propagation();
                return;
            }
            "left" => {
                if let Some(ix) = current {
                    if self.rows[ix].expanded {
                        self.collapse(ix);
                    } else if let Some(parent) = self.parent_of(ix) {
                        self.select_only(parent);
                        self.scroll.scroll_to_item(parent, ScrollStrategy::Nearest);
                    }
                    cx.notify();
                }
                cx.stop_propagation();
                return;
            }
            "enter" => {
                self.activate(cx);
                cx.stop_propagation();
                return;
            }
            _ => return,
        };
        cx.stop_propagation();
        if event.keystroke.modifiers.shift {
            self.select_range(self.anchor.unwrap_or(target), target);
        } else {
            self.select_only(target);
        }
        self.scroll.scroll_to_item(target, ScrollStrategy::Nearest);
        cx.notify();
    }

    fn parent_of(&self, ix: usize) -> Option<usize> {
        let depth = self.rows[ix].depth;
        self.rows[..ix].iter().rposition(|row| row.depth < depth)
    }

    fn choose_root(&mut self, cx: &mut Context<Self>) {
        let chosen = cx.prompt_for_paths(PathPromptOptions {
            files: false,
            directories: true,
            multiple: false,
            prompt: Some(tr("Choose the folder to browse").into()),
        });
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(paths))) = chosen.await else { return };
            let Some(path) = paths.first() else { return };
            let path = path.to_string_lossy().into_owned();
            this.update(cx, |pane: &mut Self, cx| {
                if pane.set_root(&path, cx) {
                    cx.emit(FileTreeEvent::RootChosen(path));
                }
            })
            .ok();
        })
        .detach();
    }

    /// The command's way in: View → Choose Folder.
    pub fn prompt_for_root(&mut self, cx: &mut Context<Self>) {
        self.choose_root(cx);
    }
}

/// A sort key that files "Track 2" before "Track 10" and ignores case: each
/// piece is a run of text and the number that follows it, compared in that
/// order.
fn natural(name: &str) -> Vec<(String, u64)> {
    let mut key = Vec::new();
    let mut text = String::new();
    let mut chars = name.chars().peekable();
    while let Some(c) = chars.next() {
        if let Some(digit) = c.to_digit(10) {
            let mut number = u64::from(digit);
            while let Some(next) = chars.peek().and_then(|c| c.to_digit(10)) {
                number = number.saturating_mul(10).saturating_add(u64::from(next));
                chars.next();
            }
            key.push((std::mem::take(&mut text), number));
        } else {
            text.extend(c.to_lowercase());
        }
    }
    key.push((text, 0));
    key
}

impl Render for FileTreePane {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let root_label: SharedString = match &self.root {
            Some(root) => root
                .file_name()
                .map_or_else(|| root.to_string_lossy().into_owned(), |n| n.to_string_lossy().into_owned())
                .into(),
            None => tr("Choose the folder to browse").into(),
        };
        let count = self.rows.len();

        v_flex()
            .id("file-tree")
            .size_full()
            .bg(theme.sidebar)
            .border_r_1()
            .border_color(theme.border)
            .child(
                h_flex().px_1().py_0p5().border_b_1().border_color(theme.border).child(
                    Button::new("file-tree-root")
                        .ghost()
                        .small()
                        .icon(IconName::FolderOpen)
                        .label(root_label)
                        .tooltip(tr("Choose the folder to browse"))
                        .on_click(cx.listener(|pane, _, _, cx| pane.choose_root(cx))),
                ),
            )
            .child(
                div()
                    .id("file-tree-rows")
                    .role(Role::Tree)
                    .aria_label(tr("Files"))
                    .track_focus(&self.focus)
                    .on_key_down(cx.listener(Self::key))
                    .flex_1()
                    .min_h_0()
                    .child(
                        uniform_list(
                            "file-tree-list",
                            count,
                            cx.processor(|pane, range: std::ops::Range<usize>, _, cx| {
                                let theme = cx.theme();
                                range
                                    .map(|ix| {
                                        let row = pane.rows[ix].clone();
                                        let selected = pane.selected.contains(&row.path);
                                        h_flex()
                                            .id(("file", ix))
                                            .role(Role::TreeItem)
                                            .aria_label(row.name.clone())
                                            .aria_selected(selected)
                                            .aria_level(row.depth + 1)
                                            .when(row.directory, |this| this.aria_expanded(row.expanded))
                                            .h(px(ROW_HEIGHT))
                                            .w_full()
                                            .pl(px(6. + INDENT * row.depth as f32))
                                            .pr_2()
                                            .gap_1()
                                            .text_sm()
                                            .when(selected, |this| this.bg(theme.list_active))
                                            .when(!selected, |this| {
                                                this.hover(|style| style.bg(theme.list_hover))
                                            })
                                            .on_mouse_down(
                                                MouseButton::Left,
                                                cx.listener(move |pane, event, window, cx| {
                                                    pane.click(ix, event, window, cx);
                                                }),
                                            )
                                            .child(
                                                div()
                                                    .id(("twisty", ix))
                                                    .w_4()
                                                    .flex_shrink_0()
                                                    .when(row.directory, |this| {
                                                        this.cursor_pointer()
                                                            .child(
                                                                Icon::new(if row.expanded {
                                                                    IconName::ChevronDown
                                                                } else {
                                                                    IconName::ChevronRight
                                                                })
                                                                .xsmall(),
                                                            )
                                                            .on_mouse_down(
                                                                MouseButton::Left,
                                                                cx.listener(move |pane, _, _, cx| {
                                                                    cx.stop_propagation();
                                                                    pane.toggle(ix, cx);
                                                                }),
                                                            )
                                                    }),
                                            )
                                            .child(
                                                Icon::new(if row.directory {
                                                    IconName::Folder
                                                } else {
                                                    IconName::File
                                                })
                                                .small()
                                                .text_color(theme.muted_foreground),
                                            )
                                            .child(div().truncate().child(row.name.clone()))
                                    })
                                    .collect::<Vec<_>>()
                            }),
                        )
                        .track_scroll(&self.scroll)
                        .size_full(),
                    ),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::natural;

    #[test]
    fn names_sort_the_way_a_person_files_them() {
        let mut names =
            vec!["Track 10.flac", "track 2.flac", "B10.flac", "a.flac", "Track 1.flac", "b9.flac"];
        names.sort_by_key(|name| natural(name));
        assert_eq!(
            names,
            ["a.flac", "b9.flac", "B10.flac", "Track 1.flac", "track 2.flac", "Track 10.flac"]
        );
    }
}
