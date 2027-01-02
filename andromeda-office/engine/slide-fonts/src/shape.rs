//! OpenType shaping with HarfRust.
//!
//! [`shape_range`] shapes one item of a paragraph (one face, one direction, one script) with the
//! rest of the paragraph as pre/post context, so Arabic letters at an item boundary (a colour
//! change inside a word, a bold letter) still take their joining forms. Glyphs come back in
//! visual order, exactly as the shaper produced them: right-to-left items are not reversed.

use std::ops::Range;

use harfrust::{Buffer, Direction, Feature, Language, Script, ShapeOptions, ShaperFont, Tag};
use skrifa::MetadataProvider;
use skrifa::instance::Size;

use crate::FontFace;
use crate::script::ScriptTag;

/// One shaped glyph, in font units.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ShapedGlyph {
    pub gid: u32,
    /// Byte offset (in the shaped string) of the cluster this glyph belongs to.
    pub cluster: usize,
    pub x_advance: i32,
    pub x_offset: i32,
    pub y_offset: i32,
}

/// How to shape an item.
#[derive(Clone, Copy, Debug, Default)]
pub struct ShapeParams<'a> {
    pub features: &'a [Feature],
    /// Right-to-left (odd bidi level). Mirrored characters (brackets) take their mirrored glyphs.
    pub rtl: bool,
    /// ISO 15924 script (`*b"Arab"`); `None` lets the shaper guess from the text.
    pub script: Option<ScriptTag>,
    /// BCP 47 language (`"ar"`, `"ar-MA"`); `None` = the script's default.
    pub language: Option<&'a str>,
}

/// Most bytes of text given to the shaper at once. The shaper lets one call grow its buffers to
/// 256 glyphs per character (a font's substitutions decide how many), so a long item is shaped in
/// pieces of this size, each with the rest of the paragraph as context.
const MAX_SHAPE_CHUNK: usize = 1024;
/// Most glyphs kept per character of a piece: a piece the font expands further is laid out one
/// glyph per character from the cmap instead.
const MAX_GLYPHS_PER_CHAR: usize = 32;

/// Shape `para[range]` with `face`, the rest of `para` as context. Glyphs are in visual order
/// (left to right) and clusters are byte offsets into `para`. `map` substitutes characters (All
/// Caps) without moving clusters. An empty or out-of-bounds range shapes nothing.
pub fn shape_range(face: &FontFace, para: &str, range: Range<usize>, params: &ShapeParams, map: impl Fn(char) -> char) -> Vec<ShapedGlyph> {
    let (Some(_), Some(text), Some(_)) = (para.get(..range.start), para.get(range.clone()), para.get(range.end..)) else {
        return Vec::new();
    };
    let chunks = chunks(text, MAX_SHAPE_CHUNK);
    let mut pieces: Vec<Vec<ShapedGlyph>> = Vec::with_capacity(chunks.len());
    let font = ShaperFont::new(&face.face.get().hb);
    // Pieces of one item share the script the whole item would be guessed to have.
    let item_script = (chunks.len() > 1 && params.script.is_none())
        .then(|| {
            let mut probe = Buffer::new();
            for c in text.chars() {
                probe.push(map(c) as u32, 0);
            }
            probe.guess_segment_properties();
            probe.script()
        })
        .flatten();
    for c in &chunks {
        let r = (range.start + c.start)..(range.start + c.end);
        let (Some(pre), Some(piece), Some(post)) = (para.get(..r.start), para.get(r.clone()), para.get(r.end..)) else { continue };
        let mut buf = Buffer::new();
        for (i, c) in piece.char_indices() {
            buf.push(map(c) as u32, (r.start + i) as u32);
        }
        // After the text: adding to a buffer clears what follows it.
        buf.set_pre_context(pre);
        buf.set_post_context(post);
        buf.guess_segment_properties();
        if let Some(s) = params.script.and_then(|t| Script::from_iso15924_tag(Tag::new(&t))).or(item_script) {
            buf.set_script(Some(s));
        }
        if let Some(l) =
            params.language.or_else(|| params.script.and_then(crate::script::default_language)).and_then(|l| l.parse::<Language>().ok())
        {
            buf.set_language(Some(l));
        }
        buf.set_direction(if params.rtl { Direction::RightToLeft } else { Direction::LeftToRight });
        let budget = piece.chars().count().saturating_mul(MAX_GLYPHS_PER_CHAR);
        let done = harfrust::shape(&font, &mut buf, ShapeOptions::new().features(params.features)).is_ok() && buf.allocation_successful();
        if !done || buf.glyph_infos().len() > budget {
            // Font-controlled expansion past anything real text needs: keep it bounded.
            pieces.push(cmap_glyphs(face, para, r, params.rtl, &map));
            continue;
        }
        pieces.push(
            buf.glyph_infos()
                .iter()
                .zip(buf.glyph_positions())
                .map(|(info, pos)| ShapedGlyph {
                    gid: info.glyph_id,
                    cluster: info.cluster as usize,
                    x_advance: pos.x_advance,
                    x_offset: pos.x_offset,
                    y_offset: pos.y_offset,
                })
                .collect(),
        );
    }
    // Each piece is in visual order; right to left, the later pieces come first.
    if params.rtl {
        pieces.reverse();
    }
    let mut out = Vec::with_capacity(pieces.iter().map(Vec::len).sum());
    for p in pieces {
        out.extend(p);
    }
    stand_in(face, para, range.end, &mut out, &map);
    out
}

/// Gives the glyphs of a face that stands in for another the widths of that other one.
fn stand_in(face: &FontFace, para: &str, end: usize, glyphs: &mut [ShapedGlyph], map: &impl Fn(char) -> char) {
    let Some(office) = face.office else { return };
    let mut starts: Vec<usize> = glyphs.iter().map(|g| g.cluster).collect();
    starts.sort_unstable();
    starts.dedup();
    let mut i = 0;
    while i < glyphs.len() {
        let cluster = glyphs[i].cluster;
        let n = glyphs[i..].iter().take_while(|g| g.cluster == cluster).count();
        let next = starts.get(starts.partition_point(|s| *s <= cluster)).copied().unwrap_or(end);
        let text: String = para.get(cluster..next).unwrap_or_default().chars().map(map).collect();
        let own: i32 = glyphs[i..i + n].iter().map(|g| g.x_advance).sum();
        for g in &mut glyphs[i..i + n] {
            g.x_advance = (f64::from(g.x_advance) * face.stretch).round() as i32;
            g.x_offset = (f64::from(g.x_offset) * face.stretch).round() as i32;
        }
        if own > 0
            && let Some(w) = office.width(&text)
        {
            let drawn: i32 = glyphs[i..i + n].iter().map(|g| g.x_advance).sum();
            let more = (f64::from(w) * face.upem).round() as i32 - drawn;
            // A letter wider or narrower than its place stands in the middle of it.
            for g in &mut glyphs[i..i + n] {
                g.x_offset += more / 2;
            }
            glyphs[i + n - 1].x_advance += more;
        }
        i += n;
    }
}

/// One glyph per character of `para[range]` from the cmap, in visual order.
fn cmap_glyphs(face: &FontFace, para: &str, range: Range<usize>, rtl: bool, map: &impl Fn(char) -> char) -> Vec<ShapedGlyph> {
    let (Some(text), Some(f)) = (para.get(range.clone()), face.skrifa()) else { return Vec::new() };
    let cmap = f.charmap();
    let gm = f.glyph_metrics(Size::unscaled(), face.location());
    let mut out = Vec::with_capacity(text.len());
    for (i, c) in text.char_indices() {
        let g = cmap.map(map(c)).unwrap_or_default();
        let adv = gm.advance_width(g).unwrap_or(face.upem as f32 * 0.5);
        out.push(ShapedGlyph { gid: g.to_u32(), cluster: range.start + i, x_advance: adv.round() as i32, x_offset: 0, y_offset: 0 });
    }
    if rtl {
        out.reverse();
    }
    out
}

/// `text` cut into byte ranges of at most `max` bytes (or one character, if longer), at the last
/// space of a piece where there is one, else before a character that starts a cluster (not a
/// combining mark or joiner, not after a joiner). Text that fits is one piece.
fn chunks(text: &str, max: usize) -> Vec<Range<usize>> {
    use unicode_bidi::BidiClass::{BN, NSM};
    let mut out = Vec::new();
    let mut start = 0;
    while text.len() - start > max {
        let window = text.get(start..).unwrap_or_default();
        let mut space = None;
        let mut boundary = None;
        let mut any = None;
        let mut prev: Option<char> = None;
        for (i, c) in window.char_indices() {
            if i > max {
                break;
            }
            if i > 0 {
                any = Some(i);
                let joined = prev.is_some_and(|p| matches!(unicode_bidi::bidi_class(p), BN));
                if !joined && !matches!(unicode_bidi::bidi_class(c), NSM | BN) {
                    boundary = Some(i);
                    if prev.is_some_and(char::is_whitespace) {
                        space = Some(i);
                    }
                }
            }
            prev = Some(c);
        }
        // A piece always moves forward by at least one character.
        let first = window.chars().next().map_or(window.len(), char::len_utf8);
        let cut = space.filter(|&i| i >= max / 2).or(boundary).or(any).unwrap_or(first).max(first);
        out.push(start..start + cut);
        start += cut;
    }
    if start < text.len() || out.is_empty() {
        out.push(start..text.len());
    }
    out
}

