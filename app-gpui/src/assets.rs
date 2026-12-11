//! The pictures the interface draws.
//!
//! The component library embeds only the icons its own components use. The
//! ones this player adds — the transport, mostly — are named here, once, and
//! only those are linked in: the whole catalogue is eighteen hundred files.

use std::borrow::Cow;

use gpui_kit::assets::icon_assets;
use gpui_kit::{AssetSource, Result, SharedString};

pub use gpui_kit::assets::IconName as Glyph;

icon_assets!(
    PlayerIcons,
    [
        Pencil,
        SkipBack,
        SkipForward,
        Volume2,
        VolumeX,
        ListMusic,
        ListPlus,
        Music,
        Shuffle,
        Repeat,
        Repeat1,
        AudioLines,
        SlidersHorizontal,
        Gauge,
        FolderTree,
        Pin,
        PictureInPicture2,
        X
    ]
);

pub struct Assets;

impl AssetSource for Assets {
    fn load(&self, path: &str) -> Result<Option<Cow<'static, [u8]>>> {
        if let Some(bytes) = PlayerIcons.load(path)? {
            return Ok(Some(bytes));
        }
        gpui_kit::assets::Assets.load(path)
    }

    fn list(&self, path: &str) -> Result<Vec<SharedString>> {
        let mut paths = gpui_kit::assets::Assets.list(path)?;
        paths.extend(PlayerIcons.list(path)?);
        paths.sort();
        paths.dedup();
        Ok(paths)
    }
}

#[cfg(test)]
mod tests {
    use gpui_kit::AssetSource as _;
    use gpui_kit::assets::IconNamed as _;

    use super::{Assets, Glyph};

    /// An icon that is named in the interface but not listed above draws as
    /// nothing at all, with no error anywhere. This is the error.
    #[test]
    fn every_icon_the_interface_names_is_embedded() {
        for glyph in [
            Glyph::Play,
            Glyph::Pause,
            Glyph::Square,
            Glyph::SkipBack,
            Glyph::SkipForward,
            Glyph::Plus,
            Glyph::Volume2,
            Glyph::VolumeX,
        ] {
            let path = glyph.path();
            assert!(
                Assets.load(&path).unwrap().is_some(),
                "{path} is not embedded: add it to PlayerIcons"
            );
        }
    }
}
