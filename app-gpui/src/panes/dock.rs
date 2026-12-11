//! One pane of the main window, as the kit's dock holds it.
//!
//! The dock is what lets a pane be dragged by its title to another edge, into
//! a group of tabs with another pane, or beside one. It knows nothing about
//! what a pane is for: this wrapper gives each of them a name the saved layout
//! finds it by, a title, and a close button, and says whether it is shown.
//!
//! Shown is not the dock's to decide. A pane the listener closed stays where
//! it was put, invisible, so that opening it again from the View menu brings
//! it back to the place it was dragged to and not to where it started.

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::dock::{BasePanel, Panel, PanelControl, PanelEvent};
use gpui_kit::component::{IconName, Sizable as _};
use gpui_kit::{
    AnyElement, AnyView, App, Context, EventEmitter, FocusHandle, Focusable,
    InteractiveElement as _, IntoElement, ParentElement as _, Render, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, WeakEntity, Window, div,
};

use crate::main_window::MainWindow;
use crate::tr::trf;

/// What a pane draws.
pub enum Content {
    /// A view of its own: the tools, the file tree.
    View(AnyView),
    /// The playlist and its tabs, which the window draws: they are tied to
    /// its menus and its commands.
    Playlist,
    /// Info or Lyrics, whichever the window has turned to.
    Side,
}

pub struct Pane {
    /// Stable: the saved layout and the View menu both know the pane by it.
    name: &'static str,
    title: SharedString,
    content: Content,
    main: WeakEntity<MainWindow>,
    shown: bool,
    focus: FocusHandle,
}

impl Pane {
    pub fn new(
        name: &'static str,
        title: SharedString,
        content: Content,
        main: WeakEntity<MainWindow>,
        focus: FocusHandle,
    ) -> Self {
        Self { name, title, content, main, shown: false, focus }
    }

    /// The playlist is the window: it is always there and has no bar of its
    /// own to be dragged or closed by.
    fn is_playlist(&self) -> bool {
        matches!(self.content, Content::Playlist)
    }

    pub fn set_shown(&mut self, shown: bool, cx: &mut Context<Self>) {
        if self.shown != shown {
            self.shown = shown;
            cx.notify();
        }
    }
}

impl EventEmitter<PanelEvent> for Pane {}

impl Focusable for Pane {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl BasePanel for Pane {
    fn panel_name(&self) -> &'static str {
        self.name
    }

    fn visible(&self, _: &App) -> bool {
        self.shown || self.is_playlist()
    }

    /// Never removed by the dock: closing is hiding, and the window does it.
    fn closable(&self, _: &App) -> bool {
        false
    }

    fn zoomable(&self, _: &App) -> bool {
        false
    }
}

impl Panel for Pane {
    fn title(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        match self.content {
            // The two pages, as the pair of buttons that turns between them.
            Content::Side => self
                .main
                .update(cx, |main, cx| main.side_title(window, cx))
                .unwrap_or_else(|_| div().into_any_element()),
            _ => div().child(self.title.clone()).into_any_element(),
        }
    }

    fn toolbar_buttons(&mut self, _: &mut Window, _: &mut Context<Self>) -> Option<Vec<Button>> {
        if self.is_playlist() {
            return None;
        }
        let (main, name) = (self.main.clone(), self.name);
        Some(vec![
            Button::new("pane-close")
                .ghost()
                .xsmall()
                .icon(IconName::Close)
                .accessibility_label(trf("Close %s", &[&self.title]))
                .on_click(move |_, _, cx| {
                    main.update(cx, |main, cx| main.close_pane(name, cx)).ok();
                }),
        ])
    }

    fn zoom_control(&self, _: &App) -> Option<PanelControl> {
        None
    }

    /// Each pane pads itself, as it did before it was in a dock.
    fn inner_padding(&self, _: &App) -> bool {
        false
    }

    fn title_bar(&self, _: &App) -> bool {
        !self.is_playlist()
    }
}

impl Render for Pane {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let body: AnyElement = match &self.content {
            Content::View(view) => view.clone().into_any_element(),
            Content::Playlist => self
                .main
                .update(cx, |main, cx| main.playlist_pane(window, cx))
                .unwrap_or_else(|_| div().into_any_element()),
            Content::Side => self
                .main
                .update(cx, |main, cx| main.side_body(window, cx))
                .unwrap_or_else(|_| div().into_any_element()),
        };
        if self.is_playlist() {
            return div().size_full().child(body).into_any_element();
        }
        div()
            .id(self.name)
            .role(Role::Group)
            .aria_label(self.title.clone())
            .track_focus(&self.focus)
            .size_full()
            .overflow_hidden()
            // Eases in each time it is shown; see `motion`.
            .child(crate::motion::rising(
                div().size_full().child(body),
                gpui_kit::ElementId::Name(format!("pane-arrives-{}", self.name).into()),
            ))
            .into_any_element()
    }
}
