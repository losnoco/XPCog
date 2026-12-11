//! The tag editor: the tags of one file, or the ones several files share, as
//! rows of text. What a row means, what may be edited and what saving writes
//! are all `uicore`'s (`TagEditorModel`, behind the bridge's `TagEditor`);
//! this is the rows.
//!
//! A single file gets everything it carries -- the named fields, any other
//! tag by name, its cover, its chapters. Several get the named fields only,
//! and only the ones typed into are written.

use cxx::UniquePtr;
use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::component::{
    ActiveTheme as _, Disableable as _, IconName, Sizable as _, WindowExt as _, h_flex, v_flex,
};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AppContext as _, Context, Entity, InteractiveElement as _, IntoElement, ParentElement as _,
    PathPromptOptions, Render, Role, StatefulInteractiveElement as _, Styled as _, Subscription,
    Window, div, px,
};

use crate::ffi::ffi::TagEditor;
use crate::tr::{tr, trf};

/// One row that comes and goes: its two inputs and what listens to them.
struct Pair {
    first: Entity<InputState>,
    second: Entity<InputState>,
    _subscriptions: [Subscription; 2],
}

pub struct TagEditorView {
    editor: UniquePtr<TagEditor>,
    fields: Vec<Entity<InputState>>,
    /// The other tags: name, then values.
    free: Vec<Pair>,
    /// The chapters: start time, then title.
    chapters: Vec<Pair>,
    _subscriptions: Vec<Subscription>,
}

impl TagEditorView {
    pub fn new(editor: UniquePtr<TagEditor>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let mut fields = Vec::new();
        let mut subscriptions = Vec::new();
        for field in 0..editor.field_count() {
            let input =
                cx.new(|cx| InputState::new(window, cx).default_value(editor.field_value(field)));
            subscriptions.push(cx.subscribe(&input, move |this: &mut Self, input, event, cx| {
                if matches!(event, InputEvent::Change) {
                    let text = input.read(cx).value();
                    this.editor.pin_mut().set_field(field, &text);
                    cx.notify();
                }
            }));
            fields.push(input);
        }
        let mut this = Self {
            editor,
            fields,
            free: Vec::new(),
            chapters: Vec::new(),
            _subscriptions: subscriptions,
        };
        this.rebuild_free(window, cx);
        this.rebuild_chapters(window, cx);
        this
    }

    /// Makes the inputs for the other tags afresh. After a row is added or
    /// removed, every row after it has a new number, and a row knows itself
    /// by its number.
    fn rebuild_free(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.free = (0..self.editor.free_count())
            .map(|row| {
                let key = cx.new(|cx| {
                    InputState::new(window, cx)
                        .placeholder(tr("Name"))
                        .default_value(self.editor.free_key(row))
                });
                let values = cx.new(|cx| {
                    InputState::new(window, cx)
                        .placeholder(tr("Values, separated by commas"))
                        .default_value(self.editor.free_values(row))
                });
                let subscriptions = [
                    cx.subscribe(&key, move |this: &mut Self, input, event, cx| {
                        if matches!(event, InputEvent::Change) {
                            let text = input.read(cx).value();
                            this.editor.pin_mut().set_free_key(row, &text);
                            cx.notify();
                        }
                    }),
                    cx.subscribe(&values, move |this: &mut Self, input, event, cx| {
                        if matches!(event, InputEvent::Change) {
                            let text = input.read(cx).value();
                            this.editor.pin_mut().set_free_values(row, &text);
                            cx.notify();
                        }
                    }),
                ];
                Pair { first: key, second: values, _subscriptions: subscriptions }
            })
            .collect();
        cx.notify();
    }

    fn rebuild_chapters(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.chapters = (0..self.editor.chapter_count())
            .map(|row| {
                let time = cx.new(|cx| {
                    InputState::new(window, cx)
                        .placeholder("0:00.000")
                        .default_value(self.editor.chapter_time(row))
                });
                let title = cx.new(|cx| {
                    InputState::new(window, cx)
                        .placeholder(tr("Chapter title"))
                        .default_value(self.editor.chapter_title(row))
                });
                let subscriptions = [
                    // A time is taken when it is finished, not as it is typed:
                    // half a time is not a time, and the row is put back to
                    // what the model made of it either way.
                    cx.subscribe_in(&time, window, move |this: &mut Self, input, event, window, cx| {
                        if matches!(event, InputEvent::PressEnter { .. } | InputEvent::Blur) {
                            let typed = input.read(cx).value();
                            let stands = this.editor.pin_mut().set_chapter_time(row, &typed);
                            if typed.as_ref() != stands {
                                input.update(cx, |input, cx| input.set_value(stands, window, cx));
                            }
                            cx.notify();
                        }
                    }),
                    cx.subscribe(&title, move |this: &mut Self, input, event, cx| {
                        if matches!(event, InputEvent::Change) {
                            let text = input.read(cx).value();
                            this.editor.pin_mut().set_chapter_title(row, &text);
                            cx.notify();
                        }
                    }),
                ];
                Pair { first: time, second: title, _subscriptions: subscriptions }
            })
            .collect();
        cx.notify();
    }

    fn choose_cover(&mut self, cx: &mut Context<Self>) {
        let chosen = cx.prompt_for_paths(PathPromptOptions {
            files: true,
            directories: false,
            multiple: false,
            prompt: Some(tr("Choose a cover image").into()),
        });
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(paths))) = chosen.await else { return };
            let Some(path) = paths.into_iter().next() else { return };
            let read = cx.background_executor().spawn(async move { std::fs::read(path) }).await;
            let Ok(bytes) = read else { return };
            this.update(cx, |this, cx| {
                this.editor.pin_mut().replace_art(&bytes);
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn field_count(&self) -> usize {
        self.fields.len()
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn changed(&self) -> bool {
        self.editor.changed()
    }

    /// Types `text` into a field, as the keyboard would.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn type_into(&mut self, field: usize, text: &str, window: &mut Window, cx: &mut Context<Self>) {
        let text = text.to_owned();
        self.fields[field].update(cx, |input, cx| input.set_value(text.clone(), window, cx));
        self.editor.pin_mut().set_field(field, &text);
        cx.notify();
    }
}

fn section(title: String) -> gpui_kit::Div {
    div().pt_2().text_sm().font_weight(gpui_kit::FontWeight::SEMIBOLD).child(title)
}

impl Render for TagEditorView {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let muted = theme.muted_foreground;
        let note = |text: String| div().text_xs().text_color(muted).whitespace_normal().child(text);

        let fields = (0..self.fields.len()).map(|field| {
            let label = self.editor.field_label(field);
            let words = self.editor.field_note(field);
            v_flex()
                .gap_0p5()
                .child(
                    h_flex()
                        .gap_2()
                        .child(div().w(px(120.)).flex_shrink_0().text_sm().child(label.clone()))
                        .child(div().flex_1().child(Input::new(&self.fields[field]).small().aria_label(label))),
                )
                .when(!words.is_empty(), |this| this.child(div().pl(px(128.)).child(note(words))))
        });

        let free = self.editor.supports_free_rows().then(|| {
            let rows = self.free.iter().enumerate().map(|(row, pair)| {
                let words = self.editor.free_note(row);
                v_flex()
                    .gap_0p5()
                    .child(
                        h_flex()
                            .gap_2()
                            .child(div().w(px(160.)).flex_shrink_0().child(
                                Input::new(&pair.first).small().aria_label(tr("Name")),
                            ))
                            .child(div().flex_1().child(
                                Input::new(&pair.second).small().aria_label(tr("Values, separated by commas")),
                            ))
                            .child(
                                Button::new(("free-remove", row))
                                    .ghost()
                                    .small()
                                    .icon(IconName::Delete)
                                    .accessibility_label(tr("Remove this tag"))
                                    .tooltip(tr("Remove this tag"))
                                    .on_click(cx.listener(move |this, _, window, cx| {
                                        this.editor.pin_mut().remove_free_row(row);
                                        this.rebuild_free(window, cx);
                                    })),
                            ),
                    )
                    .when(!words.is_empty(), |this| this.child(note(words)))
            });
            v_flex()
                .gap_1p5()
                .child(
                    h_flex()
                        .child(section(tr("Other tags")).flex_1())
                        .child(Button::new("free-add").small().outline().label(tr("Add another tag")).on_click(
                            cx.listener(|this, _, window, cx| {
                                this.editor.pin_mut().add_free_row();
                                this.rebuild_free(window, cx);
                            }),
                        )),
                )
                .children(rows)
        });

        let art = self.editor.supports_art().then(|| {
            v_flex()
                .gap_1p5()
                .child(section(tr("Cover")))
                .child(div().text_sm().whitespace_normal().child(self.editor.art_status()))
                .child(
                    h_flex()
                        .gap_2()
                        .child(
                            Button::new("art-remove")
                                .small()
                                .outline()
                                .label(tr("Remove"))
                                .disabled(!self.editor.art_can_remove())
                                .on_click(cx.listener(|this, _, _, cx| {
                                    this.editor.pin_mut().remove_art();
                                    cx.notify();
                                })),
                        )
                        .when(self.editor.art_can_keep(), |this| {
                            this.child(Button::new("art-keep").small().outline().label(tr("Keep")).on_click(
                                cx.listener(|this, _, _, cx| {
                                    this.editor.pin_mut().keep_art();
                                    cx.notify();
                                }),
                            ))
                        })
                        .child(Button::new("art-replace").small().outline().label(tr("Replace...")).on_click(
                            cx.listener(|this, _, _, cx| this.choose_cover(cx)),
                        )),
                )
        });

        let chapters = self.editor.supports_chapters().then(|| {
            let highlighted = self.editor.highlighted_chapter();
            let rows = self.chapters.iter().enumerate().map(|(row, pair)| {
                let number = row + 1;
                h_flex()
                    .gap_2()
                    .child(
                        div()
                            .w(px(28.))
                            .flex_shrink_0()
                            .text_right()
                            .text_sm()
                            // The chapter the editor was opened from.
                            .when(highlighted == row as i32, |this| {
                                this.font_weight(gpui_kit::FontWeight::BOLD)
                            })
                            .child(number.to_string()),
                    )
                    .child(div().w(px(120.)).flex_shrink_0().child(
                        Input::new(&pair.first)
                            .small()
                            .aria_label(trf("Start of chapter %s", &[&number])),
                    ))
                    .child(div().flex_1().child(
                        Input::new(&pair.second)
                            .small()
                            .aria_label(trf("Title of chapter %s", &[&number])),
                    ))
                    .child(
                        Button::new(("chapter-remove", row))
                            .ghost()
                            .small()
                            .icon(IconName::Delete)
                            .accessibility_label(tr("Remove this chapter"))
                            .tooltip(tr("Remove this chapter"))
                            .on_click(cx.listener(move |this, _, window, cx| {
                                this.editor.pin_mut().remove_chapter(row);
                                this.rebuild_chapters(window, cx);
                            })),
                    )
            });
            v_flex()
                .gap_1p5()
                .child(
                    h_flex()
                        .child(section(tr("Chapters")).flex_1())
                        .child(Button::new("chapter-add").small().outline().label(tr("Add Chapter")).on_click(
                            cx.listener(|this, _, window, cx| {
                                this.editor.pin_mut().add_chapter();
                                this.rebuild_chapters(window, cx);
                            }),
                        )),
                )
                .children(rows)
                .child(note(tr("Each chapter ends where the next one starts, and the last where the file ends.")))
        });

        v_flex()
            .id("tag-editor")
            .role(Role::Group)
            .aria_label(tr("Edit Tags"))
            .w_full()
            .gap_3()
            .child(note(self.editor.heading()))
            .child(
                v_flex()
                    .id("tag-editor-rows")
                    .max_h(px(440.))
                    .overflow_y_scroll()
                    .pr_2()
                    .gap_1p5()
                    .children(fields)
                    .when_some(free, |this, free| this.child(free))
                    .when_some(art, |this, art| this.child(art))
                    .when_some(chapters, |this, chapters| this.child(chapters)),
            )
            .child(
                h_flex()
                    .gap_2()
                    .justify_end()
                    .child(Button::new("tags-cancel").outline().label(tr("Cancel")).on_click(
                        |_, window, cx| window.close_dialog(cx),
                    ))
                    .child(
                        Button::new("tags-save")
                            .primary()
                            .label(tr("Save"))
                            .disabled(!self.editor.changed())
                            .on_click(cx.listener(|this, _, window, cx| {
                                this.editor.pin_mut().save();
                                window.close_dialog(cx);
                            })),
                    ),
            )
    }
}
