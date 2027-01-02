//! Font fallback per grapheme cluster, and ligature caret positions.

use std::sync::Arc;

use skrifa::raw::TableProvider;

use crate::{FontDb, FontFace};

/// Characters that never decide a face: they're drawn by whatever face the cluster gets.
fn ignorable(c: char) -> bool {
    c.is_whitespace()
        || c.is_control()
        || matches!(c as u32, 0x200B..=0x200F | 0x202A..=0x202E | 0x2060..=0x2069 | 0xFE00..=0xFE0F | 0xFEFF | 0xE0100..=0xE01EF)
}

/// Is the cluster an emoji drawn in colour: a pictograph that defaults to emoji presentation
/// (Unicode's Emoji_Presentation, including BMP ones such as ⭐ ✅ ☔ ⌚ ⏩), or a sequence with an
/// emoji presentation selector (U+FE0F), a zero-width joiner between pictographs, a skin tone
/// modifier or regional indicators (flags)? Keycaps ("1️⃣") are not: PowerPoint draws them as text
/// (an outlined key), as it draws ♥ ✔ ☎ ⬆ ▶ without a selector.
pub fn is_emoji_cluster(cluster: &[char]) -> bool {
    if cluster.contains(&'\u{FE0E}') || cluster.contains(&'\u{20E3}') {
        return false;
    }
    let pictographic = |c: char| matches!(c as u32, 0x1F000..=0x1FAFF | 0x2600..=0x27BF | 0x2B00..=0x2BFF | 0x2190..=0x21FF | 0x2300..=0x23FF);
    let default_emoji = |c: char| {
        matches!(
            c as u32,
            0x1F300..=0x1F64F
                | 0x1F680..=0x1F6FF
                | 0x1F900..=0x1F9FF
                | 0x1FA70..=0x1FAFF
                | 0x1F1E6..=0x1F1FF
                | 0x1F004
                | 0x1F0CF
                | 0x1F18E
                | 0x1F191..=0x1F19A
                | 0x1F201
                | 0x1F21A
                | 0x1F22F
                | 0x1F232..=0x1F236
                | 0x1F238..=0x1F23A
                | 0x1F250..=0x1F251
                | 0x231A..=0x231B
                | 0x23E9..=0x23EC
                | 0x23F0
                | 0x23F3
                | 0x25FD..=0x25FE
                | 0x2614..=0x2615
                | 0x2648..=0x2653
                | 0x267F
                | 0x2693
                | 0x26A1
                | 0x26AA..=0x26AB
                | 0x26BD..=0x26BE
                | 0x26C4..=0x26C5
                | 0x26CE
                | 0x26D4
                | 0x26EA
                | 0x26F2..=0x26F3
                | 0x26F5
                | 0x26FA
                | 0x26FD
                | 0x2705
                | 0x270A..=0x270B
                | 0x2728
                | 0x274C
                | 0x274E
                | 0x2753..=0x2755
                | 0x2757
                | 0x2795..=0x2797
                | 0x27B0
                | 0x27BF
                | 0x2B1B..=0x2B1C
                | 0x2B50
                | 0x2B55
        )
    };
    cluster.iter().any(|&c| default_emoji(c))
        || (cluster.contains(&'\u{FE0F}') && cluster.iter().any(|&c| pictographic(c)))
        || (cluster.contains(&'\u{200D}') && cluster.iter().any(|&c| pictographic(c)))
}

/// Does `face` draw every character of the cluster?
pub fn covers_cluster(face: &FontFace, cluster: &[char]) -> bool {
    cluster.iter().all(|c| ignorable(*c) || face.covers(*c))
}

impl FontDb {
    /// The face for one grapheme cluster: the first of `chain` that draws all of it, else the one the Word engine falls
    /// back to, else `chain[0]`.
    pub fn cascade(&self, cluster: &[char], chain: &[Arc<FontFace>], style: &str) -> Arc<FontFace> {
        let (bold, italic) = (style.contains("Bold"), style.contains("Italic"));
        let other = || {
            let seen: Vec<char> = cluster.iter().copied().filter(|c| !ignorable(*c)).collect();
            let exclude = chain.first().map_or(u32::MAX, |f| f.plain());
            let base = wordcraft_fonts::FontDb::global();
            let found = base.fallback_for_run(&seen, exclude, bold, italic).or_else(|| base.fallback_styled(*seen.first()?, exclude, bold, italic))?;
            Some(self.wrap(&found))
        };
        // Emoji take a colour face (with its ZWJ sequences, skin tones and flags) before the document's fonts, as
        // PowerPoint draws them, even when a text font has a plain glyph.
        if is_emoji_cluster(cluster) {
            if let Some(f) = chain.iter().find(|f| f.is_color() && covers_cluster(f, cluster)) {
                return f.clone();
            }
            if let Some(f) = other().filter(|f| f.is_color()) {
                return f;
            }
        }
        if let Some(f) = chain.iter().find(|f| covers_cluster(f, cluster)) {
            return f.clone();
        }
        let first = || chain.first().cloned().unwrap_or_else(|| self.face(crate::DEFAULT_FAMILY, style));
        if cluster.iter().all(|c| ignorable(*c)) {
            return first();
        }
        other().unwrap_or_else(first)
    }
}

/// Most caret records read for one ligature glyph.
const MAX_LIGATURE_CARETS: usize = 64;

/// Caret positions inside a ligature glyph from GDEF `LigCaretList`, in font units from the
/// glyph's origin (sorted ascending). Empty when the font has none for `gid`.
pub fn ligature_carets(face: &FontFace, gid: u32) -> Vec<i32> {
    let Some(font) = face.skrifa() else { return Vec::new() };
    let Ok(gdef) = font.gdef() else { return Vec::new() };
    let Some(Ok(list)) = gdef.lig_caret_list() else { return Vec::new() };
    let Ok(cov) = list.coverage() else { return Vec::new() };
    let Some(idx) = cov.get(skrifa::GlyphId::new(gid)) else { return Vec::new() };
    let Ok(lig) = list.lig_glyphs().get(idx as usize) else { return Vec::new() };
    // The limit applies to the records read, not to the carets kept: a font can list thousands of
    // records it then has to be read through for every ligature laid out.
    let mut out: Vec<i32> = lig
        .caret_values()
        .iter()
        .take(MAX_LIGATURE_CARETS)
        .filter_map(|cv| cv.ok())
        .filter_map(|cv| match cv {
            skrifa::raw::tables::gdef::CaretValue::Format1(f) => Some(f.coordinate() as i32),
            skrifa::raw::tables::gdef::CaretValue::Format3(f) => Some(f.coordinate() as i32),
            // Format 2 is a contour point index; outlines aren't consulted here.
            skrifa::raw::tables::gdef::CaretValue::Format2(_) => None,
        })
        .collect();
    out.sort_unstable();
    out
}

