//! The strip under the playlist: the tools, side by side, each with a title
//! and a way to put it away.

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::{ActiveTheme as _, IconName, Sizable as _, h_flex, v_flex};
use gpui_kit::{
    AnyElement, App, InteractiveElement as _, IntoElement, ParentElement as _, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, Window, div,
};

use crate::tr::trf;

/// One tool in the strip, already drawn.
pub struct Section {
    /// Stable, and what the window knows the tool by: `equalizer`, `speed`…
    pub name: &'static str,
    pub title: SharedString,
    pub content: AnyElement,
}

/// Lays the sections out in a row that scrolls sideways when they do not fit.
/// `close` is told a section's name when its close button is pressed.
pub fn strip(
    sections: Vec<Section>,
    close: impl Fn(&'static str, &mut Window, &mut App) + Clone + 'static,
    cx: &App,
) -> impl IntoElement {
    let theme = cx.theme();
    h_flex()
        .id("tools-strip")
        .role(Role::Group)
        .w_full()
        .items_start()
        .overflow_x_scroll()
        .border_t_1()
        .border_color(theme.border)
        .children(sections.into_iter().enumerate().map(|(ix, section)| {
            let close = close.clone();
            let name = section.name;
            v_flex()
                .id(("tool", ix))
                .role(Role::Group)
                .aria_label(section.title.clone())
                .flex_shrink_0()
                .border_r_1()
                .border_color(theme.border)
                .child(
                    h_flex()
                        .px_2()
                        .pt_1()
                        .gap_1p5()
                        .text_xs()
                        .text_color(theme.muted_foreground)
                        .child(div().flex_1().child(section.title.clone()))
                        .child(
                            Button::new(("tool-close", ix))
                                .ghost()
                                .xsmall()
                                .icon(IconName::Close)
                                .accessibility_label(trf("Close %s", &[&section.title]))
                                .on_click(move |_, window, cx| close(name, window, cx)),
                        ),
                )
                .child(section.content)
        }))
}
