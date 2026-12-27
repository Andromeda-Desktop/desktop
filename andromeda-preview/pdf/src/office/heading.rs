//! Headings: short lines that stand out from the text around them, by their size, their weight or their colour.

use crate::office::page::{Look, Para, Piece, Sheet};
use std::collections::HashMap;

/// What makes headings of one level look alike.
type Kind = (i64, bool, bool, u32, String);

#[allow(clippy::cast_possible_truncation)]
fn kind(l: &Look, capitals: bool) -> Kind {
    ((l.size * 2.0).round() as i64, l.bold, capitals, l.rgb, l.family.clone())
}

/// How its letters look, when all of them look the same.
fn even(p: &Para) -> Option<&Look> {
    let mut held = p.runs.iter().filter(|r| r.text.chars().any(char::is_alphanumeric));
    let first = &held.next()?.look;
    held.all(|r| r.look.bold == first.bold && r.look.rgb == first.rgb && r.look.family == first.family && (r.look.size - first.size).abs() < 0.3).then_some(first)
}

fn candidate(p: &Para, body: &Look) -> Option<Kind> {
    if p.lines.len() > 3 || !p.stops.is_empty() || p.breaks.len() + 1 < p.lines.len() {
        return None;
    }
    let text = p.text();
    let text = text.trim();
    let count = text.chars().count();
    let letters = text.chars().filter(|c| c.is_alphabetic()).count();
    let last = text.chars().last()?;
    if !(3..=160).contains(&count) || letters * 2 < count || matches!(last, '.' | ',' | ';' | '।') && p.lines.len() > 1 || matches!(last, ',' | ';') {
        return None;
    }
    let look = even(p)?;
    let capitals = text.chars().any(char::is_uppercase) && !text.chars().any(char::is_lowercase);
    let larger = look.size > 1.12 * body.size;
    // Bold words alone may also be a sentence that matters, or the middle of one.
    let sentence = text.chars().find(|c| c.is_alphanumeric()).is_some_and(char::is_lowercase) || matches!(last, '.' | '।') && count > 40 || count > 110;
    let heavier = look.bold && !body.bold && look.size > 0.93 * body.size && !sentence;
    (larger || heavier).then(|| kind(look, capitals))
}

/// Says of each paragraph of running text whether it is a heading, and how deep.
pub fn headings(sheets: &mut [Sheet], body: &Look) {
    let mut found: HashMap<Kind, (usize, usize)> = HashMap::new();
    let mut all = 0;
    for sheet in sheets.iter() {
        for c in sheet.bands.iter().flat_map(|b| &b.columns) {
            for (i, p) in c.pieces.iter().enumerate() {
                let Piece::Para(p) = p else { continue };
                let count = p.text().chars().count();
                all += count;
                // One that nothing follows heads nothing.
                if i + 1 == c.pieces.len() && c.pieces.len() > 1 {
                    continue;
                }
                if let Some(k) = candidate(p, body) {
                    let at = found.entry(k).or_default();
                    *at = (at.0 + 1, at.1 + count);
                }
            }
        }
    }
    // What most of the text looks like heads nothing.
    found.retain(|_, (_, letters)| *letters * 4 < all.max(1));
    let mut order: Vec<Kind> = found.into_keys().collect();
    order.sort_by(|a, b| b.0.cmp(&a.0).then(b.1.cmp(&a.1)).then(b.2.cmp(&a.2)).then(a.3.cmp(&b.3)).then(a.4.cmp(&b.4)));
    // Sizes that differ by less than half a point, with the rest alike, are one level.
    let mut levels: HashMap<Kind, u8> = HashMap::new();
    let mut level = 0;
    let mut before: Option<Kind> = None;
    for k in order {
        if before.as_ref().is_none_or(|b| b.0 - k.0 > 1 || (b.1, b.2) != (k.1, k.2)) {
            level += 1;
        }
        if level > 6 {
            break;
        }
        levels.insert(k.clone(), level);
        before = Some(k);
    }
    for sheet in sheets {
        for c in sheet.bands.iter_mut().flat_map(|b| &mut b.columns) {
            let count = c.pieces.len();
            for (i, p) in c.pieces.iter_mut().enumerate() {
                let Piece::Para(p) = p else { continue };
                if i + 1 < count || count == 1 {
                    p.heading = candidate(p, body).and_then(|k| levels.get(&k).copied()).unwrap_or(0);
                }
            }
        }
    }
}
