//! The fonts of slides: which face a cluster of letters is drawn with, and shaping one item of a paragraph.
//! `script.rs`, `shape.rs` and the order of fallback come from DeckCraft; the fonts themselves are the Word engine's.

mod face;
mod fallback;
pub mod script;
mod shape;

pub use face::{FaceRef, FontDb, FontFace};
pub use fallback::{covers_cluster, is_emoji_cluster, ligature_carets};
pub use harfrust::Feature;
pub use kurbo::BezPath;
pub use script::{FontSlot, ScriptTag};
pub use shape::{ShapeParams, ShapedGlyph, shape_range};
pub use wordcraft_fonts::feature;

/// The default theme's font.
pub const DEFAULT_FAMILY: &str = "Inter";

/// A piece of text in one face, left to right letters first to last, as the shaper sees it alone.
pub fn shape(face: &FontFace, text: &str, features: &[Feature], map: impl Fn(char) -> char) -> Vec<ShapedGlyph> {
    let rtl = text.chars().find(|c| c.is_alphabetic()).is_some_and(wordcraft_fonts::is_rtl);
    shape_range(face, text, 0..text.len(), &ShapeParams { features, rtl, ..ShapeParams::default() }, map)
}

/// Glyph id of the first of `chars` the face has (0 = .notdef).
pub fn first_glyph(face: &FontFace, chars: &[char]) -> u32 {
    chars.iter().map(|c| face.glyph_for(*c)).find(|g| *g != 0).unwrap_or(0)
}
