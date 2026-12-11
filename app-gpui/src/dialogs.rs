//! The smaller dialogs: Open URL, About, Keyboard Shortcuts. Each is a view
//! put inside the window's dialog layer; what they say comes from `uicore`.

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::component::kbd::Kbd;
use gpui_kit::component::link::Link;
use gpui_kit::component::{
    ActiveTheme as _, Selectable as _, Sizable as _, WindowExt as _, h_flex, v_flex,
};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AppContext as _, ClipboardItem, Context, Entity, FontWeight, InteractiveElement as _,
    IntoElement, ParentElement as _, Render, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, Subscription, Window, div, px,
};

use crate::commands::{self, Menu};
use crate::ffi::ffi::About;
use crate::player::Player;
use crate::tr::tr;

// --- Open URL --------------------------------------------------------------------

/// An address to type, and the ones typed before.
pub struct OpenUrl {
    player: Entity<Player>,
    input: Entity<InputState>,
    /// Newest first.
    recent: Vec<SharedString>,
    /// What was wrong with the last attempt.
    complaint: Option<SharedString>,
    _subscription: Subscription,
}

impl OpenUrl {
    pub fn new(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let mut recent: Vec<SharedString> =
            player.read(cx).ffi().url_history().into_iter().map(SharedString::from).collect();
        recent.reverse();
        // The last address is the likeliest next one: a stream that is
        // listened to daily is opened daily.
        let last = recent.first().cloned().unwrap_or_default();
        let input = cx.new(|cx| {
            InputState::new(window, cx).placeholder("https://example.com/stream").default_value(last)
        });
        let subscription = cx.subscribe_in(&input, window, |this, _, event, window, cx| match event {
            InputEvent::PressEnter { .. } => this.submit(window, cx),
            InputEvent::Change => {
                if this.complaint.take().is_some() {
                    cx.notify();
                }
            }
            _ => {}
        });
        Self { player, input, recent, complaint: None, _subscription: subscription }
    }

    pub fn input(&self) -> &Entity<InputState> {
        &self.input
    }

    fn submit(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let typed = self.input.read(cx).value();
        if typed.trim().is_empty() {
            return;
        }
        let complaint = self.player.update(cx, |player, _| player.ffi_mut().open_typed_url(&typed));
        if complaint.is_empty() {
            window.close_dialog(cx);
        } else {
            self.complaint = Some(complaint.into());
            cx.notify();
        }
    }
}

impl Render for OpenUrl {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let recent = (!self.recent.is_empty()).then(|| {
            v_flex()
                .gap_1()
                .child(div().text_sm().font_weight(FontWeight::SEMIBOLD).child(tr("Recent")))
                .child(
                    v_flex()
                        .id("url-recent")
                        .role(Role::List)
                        .aria_label(tr("Recent"))
                        .max_h(px(200.))
                        .overflow_y_scroll()
                        .children(self.recent.iter().enumerate().map(|(ix, url)| {
                            let chosen = url.clone();
                            div()
                                .id(("url-recent-row", ix))
                                .role(Role::ListItem)
                                .aria_label(url.clone())
                                .px_2()
                                .py_1()
                                .rounded(theme.radius)
                                .text_sm()
                                .truncate()
                                .cursor_pointer()
                                .hover(|this| this.bg(theme.list_hover))
                                .child(url.clone())
                                .on_click(cx.listener(move |this, _, window, cx| {
                                    let chosen = chosen.clone();
                                    this.input.update(cx, |input, cx| {
                                        input.set_value(chosen, window, cx);
                                    });
                                }))
                        })),
                )
        });
        v_flex()
            .w_full()
            .gap_3()
            .child(div().text_sm().child(tr("Address of a stream or file:")))
            .child(Input::new(&self.input).aria_label(tr("Address")))
            .when_some(self.complaint.clone(), |this, complaint| {
                this.child(
                    div()
                        .id("url-complaint")
                        .role(Role::Alert)
                        .aria_label(complaint.clone())
                        .text_sm()
                        .text_color(theme.danger)
                        .whitespace_normal()
                        .child(complaint),
                )
            })
            .when_some(recent, |this, recent| this.child(recent))
            .child(
                h_flex()
                    .gap_2()
                    .justify_end()
                    .child(
                        Button::new("url-cancel")
                            .outline()
                            .label(tr("Cancel"))
                            .on_click(|_, window, cx| window.close_dialog(cx)),
                    )
                    .child(
                        Button::new("url-open")
                            .primary()
                            .label(tr("Open"))
                            .on_click(cx.listener(|this, _, window, cx| this.submit(window, cx))),
                    ),
            )
    }
}

// --- About -----------------------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq)]
enum AboutPage {
    About,
    Credits,
    Formats,
}

pub struct AboutBox {
    about: About,
    page: AboutPage,
}

impl AboutBox {
    pub fn new(about: About) -> Self {
        Self { about, page: AboutPage::About }
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn credit_count(&self) -> usize {
        self.about.credits.len()
    }

    /// Turns to the next page, round and round.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn turn(&mut self, cx: &mut Context<Self>) {
        self.page = match self.page {
            AboutPage::About => AboutPage::Credits,
            AboutPage::Credits => AboutPage::Formats,
            AboutPage::Formats => AboutPage::About,
        };
        cx.notify();
    }

    fn front(&self, cx: &Context<Self>) -> gpui_kit::AnyElement {
        let muted = cx.theme().muted_foreground;
        v_flex()
            .gap_2()
            .items_center()
            .child(div().text_2xl().font_weight(FontWeight::BOLD).child("XPCog"))
            .child(div().text_sm().text_color(muted).child(self.about.version.clone()))
            .child(div().text_sm().child(self.about.comments.clone()))
            .child(
                h_flex()
                    .gap_4()
                    .child(Link::new("about-website").href(self.about.website.clone()).child(tr("Website")))
                    .child(Link::new("about-issues").href(self.about.issues.clone()).child(tr("Report an Issue"))),
            )
            .child(div().pt_2().text_sm().font_weight(FontWeight::SEMIBOLD).child(tr("Ported from Cog")))
            .children(self.about.ported_from.iter().map(|name| div().text_sm().child(name.clone())))
            .child(div().pt_2().text_xs().text_color(muted).child(self.about.copyright.clone()))
            .child(div().text_xs().text_color(muted).child("GPL-3.0-or-later"))
            .into_any_element()
    }

    fn credits(&self, cx: &Context<Self>) -> gpui_kit::AnyElement {
        let theme = cx.theme();
        let mut rows = v_flex().gap_0p5();
        let mut group = "";
        for (ix, credit) in self.about.credits.iter().enumerate() {
            if credit.group != group {
                group = &credit.group;
                rows = rows.child(
                    div().pt_2().text_sm().font_weight(FontWeight::SEMIBOLD).child(credit.group.clone()),
                );
            }
            rows = rows.child(
                h_flex()
                    .id(("credit", ix))
                    .role(Role::ListItem)
                    .aria_label(format!("{}, {}, {}", credit.name, credit.purpose, credit.licence))
                    .gap_2()
                    .items_start()
                    .text_xs()
                    .child(div().w(px(150.)).flex_shrink_0().child(credit.name.clone()))
                    .child(div().flex_1().whitespace_normal().child(credit.purpose.clone()))
                    .child(
                        div()
                            .w(px(130.))
                            .flex_shrink_0()
                            .text_color(theme.muted_foreground)
                            .child(credit.licence.clone()),
                    ),
            );
        }
        rows.into_any_element()
    }

    fn formats(&self, cx: &Context<Self>) -> gpui_kit::AnyElement {
        let text = self.about.formats.clone();
        let copied = format!("XPCog {}\n\n{}", self.about.version, self.about.formats);
        v_flex()
            .gap_2()
            .child(
                div()
                    .text_xs()
                    .font_family(cx.theme().mono_font_family.clone())
                    .whitespace_normal()
                    .children(text.lines().map(|line| {
                        // An empty line still has to take a line's room.
                        div().min_h(px(14.)).child(line.to_owned())
                    })),
            )
            .child(
                h_flex().child(Button::new("formats-copy").small().outline().label(tr("Copy")).on_click(
                    move |_, _, cx| cx.write_to_clipboard(ClipboardItem::new_string(copied.clone())),
                )),
            )
            .into_any_element()
    }
}

impl Render for AboutBox {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let tab = |id: &'static str, label: String, page: AboutPage, this: &Self, cx: &mut Context<Self>| {
            Button::new(id)
                .small()
                .ghost()
                .label(label)
                .selected(this.page == page)
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.page = page;
                    cx.notify();
                }))
        };
        let tabs = h_flex()
            .gap_1()
            .justify_center()
            .child(tab("about-page", tr("About"), AboutPage::About, self, cx))
            .child(tab("about-credits", tr("Credits"), AboutPage::Credits, self, cx))
            .child(tab("about-formats", tr("Formats"), AboutPage::Formats, self, cx));
        let body = match self.page {
            AboutPage::About => self.front(cx),
            AboutPage::Credits => self.credits(cx),
            AboutPage::Formats => self.formats(cx),
        };
        v_flex().w_full().gap_3().child(tabs).child(
            div().id("about-body").h(px(380.)).overflow_y_scroll().pr_2().child(body),
        )
    }
}

// --- Keyboard Shortcuts ----------------------------------------------------------

/// Every command that has a key, under its menu.
pub fn shortcuts(menus: &[Menu]) -> impl IntoElement + use<> {
    let mut sections = v_flex().gap_1();
    for menu in menus {
        let keyed: Vec<_> = menu
            .items
            .iter()
            .filter_map(|item| {
                // Only the ones that are bound here, spelled as the table
                // spells them: that is how they read on a keyboard.
                commands::keystroke(&item.accelerator)?;
                Some((item.label.clone(), item.accelerator.clone()))
            })
            .collect();
        if keyed.is_empty() {
            continue;
        }
        sections = sections
            .child(div().pt_2().text_sm().font_weight(FontWeight::SEMIBOLD).child(menu.label.clone()));
        for (label, stroke) in keyed {
            sections = sections.child(
                h_flex()
                    .gap_2()
                    .text_sm()
                    .child(div().flex_1().child(label))
                    .child(Kbd::label(stroke)),
            );
        }
    }
    div().id("shortcuts").role(Role::List).aria_label(tr("Keyboard Shortcuts")).max_h(px(460.)).overflow_y_scroll().pr_2().child(sections)
}

/// What the About box says, for a caller that has only the player.
pub fn about(player: &Player) -> About {
    player.ffi().about()
}
