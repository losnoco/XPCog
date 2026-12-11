//! The panes around the playlist: Info and Lyrics beside it, the tools below.

pub mod equalizer;
pub mod file_tree;
pub mod info;
pub mod lyrics;
pub mod speed;
pub mod tools;

/// Which of the two is in the side pane. One at a time, as tabs of one place.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SidePage {
    Info,
    Lyrics,
}
