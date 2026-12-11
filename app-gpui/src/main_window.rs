//! The main window.

use gpui_kit::component::label::Label;
use gpui_kit::{
    Context, Entity, IntoElement, ParentElement as _, Render, Styled as _, Window, div,
};

use crate::player::Player;

pub struct MainWindow {
    player: Entity<Player>,
}

impl MainWindow {
    pub fn new(player: Entity<Player>, _window: &mut Window, cx: &mut Context<Self>) -> Self {
        cx.observe(&player, |_, _, cx| cx.notify()).detach();
        Self { player }
    }
}

impl Render for MainWindow {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let player = self.player.read(cx);
        let title =
            if player.now.display.is_empty() { "XPCog".to_owned() } else { player.now.display.clone() };
        div()
            .size_full()
            .flex()
            .flex_col()
            .gap_2()
            .p_4()
            .child(Label::new(title))
            .child(Label::new(player.status.clone()))
    }
}
