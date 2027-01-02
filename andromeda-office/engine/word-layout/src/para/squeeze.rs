//! Full width punctuation that gives up its blank half: squeezed to keep one more word on a line
//! (`w:characterSpacingControl`), or hung past the margin. All of it measured in Word.

use super::lines::{Breaker, Scan};
use super::model::ClKind;
use super::{Align, ParaLayout};

/// A full width mark is squeezed to half its em at most, every one on a line by as much.
const MOST: f32 = 0.5;
/// From Word 2013 layout on a word is pulled up only where this share of the line is free before
/// it; less where the word is East Asian, and less again on a line of East Asian text alone.
const FREE: f32 = 0.012;
const FREE_ASIAN_WORD: f32 = 0.011;

/// On which side of its em a mark is blank.
#[derive(Clone, Copy, PartialEq)]
enum Blank {
    Right,
    Left,
    Both,
}

struct Mark {
    k: usize,
    blank: Blank,
    dot: bool,
    size: f32,
    taken: f32,
}

/// What squeezing a paragraph's marks takes.
pub(super) struct Squeeze {
    marks: Vec<Mark>,
    /// Squeeze the marks on a line to pull one more word up.
    pull: bool,
    /// Before Word 2013 layout: the word's own closing mark gives too.
    own: bool,
    /// A justified line's closing mark may hang past the margin.
    hang: bool,
}

fn closes(c: char) -> bool {
    "、。，．：；！？）］｝」』】〕〉》〙〗".contains(c)
}

fn opens(c: char) -> bool {
    "（［｛「『【〔〈《〘〖".contains(c)
}

fn is_mark(c: char) -> bool {
    closes(c) || opens(c) || c == '・'
}

/// A closing mark right before another full width mark, in kerned text: it keeps its ink's half
/// only, whether the line is tight or not.
pub(super) fn kern_marks(pl: &mut ParaLayout, text: &str) {
    if !text.chars().any(closes) {
        return;
    }
    let char_at = |at: usize| text.get(at..).and_then(|t| t.chars().next());
    let next: Vec<Option<char>> = pl.clusters.iter().skip(1).map(|c| char_at(c.start)).chain([None]).collect();
    for (c, next) in pl.clusters.iter_mut().zip(next) {
        let Some(st) = pl.styles.get(c.style as usize) else { continue };
        if c.kind == ClKind::Text && st.rc.kerned() && c.adv >= st.size * 0.9 && char_at(c.start).is_some_and(closes) && next.is_some_and(is_mark) {
            c.adv -= st.size * MOST;
        }
    }
}

/// The language of the document's East Asian text, when it is Chinese, Japanese or Korean.
pub(super) fn asian_language(doc: &wordcraft_doc::Document) -> Option<String> {
    doc.styles.resolve_lang_ea().filter(|l| ["zh", "ja", "ko"].iter().any(|k| l.starts_with(k)))
}

/// Before Word 2010 layout, in a document whose language isn't East Asian, a line doesn't end
/// beside an East Asian character but after a space.
pub(super) fn break_at_spaces(clusters: &mut [super::Cluster], doc: &wordcraft_doc::Document, text: &str) {
    if !doc.settings.asian_space_breaks || !text.chars().any(crate::kinsoku::is_east_asian) || asian_language(doc).is_some() {
        return;
    }
    for c in clusters.iter_mut().filter(|c| c.break_after) {
        let before = text.get(..c.end).and_then(|t| t.chars().next_back());
        let after = text.get(c.end..).and_then(|t| t.chars().next());
        let spaced = [before, after].iter().any(|c| c.is_none_or(|c| c.is_whitespace() || c.is_control()));
        c.break_after = spaced || ![before, after].iter().flatten().any(|c| crate::kinsoku::is_east_asian(*c));
    }
}

impl Squeeze {
    pub(super) fn new(pl: &ParaLayout, doc: &wordcraft_doc::Document, text: &str) -> Squeeze {
        let old = doc.settings.effective_compat_mode() < wordcraft_doc::COMPAT_MODE_CURRENT;
        let justified = pl.rp.align == Align::Justify || pl.rp.align == Align::Distribute;
        let language = asian_language(doc);
        let asian = language.is_some();
        let pull = doc.settings.compress_punctuation && (old || justified);
        let hang = !old && asian && pl.rp.align == Align::Justify;
        let mut marks = Vec::new();
        if (pull || hang) && text.chars().any(is_mark) {
            let taiwan = language.is_some_and(|l| l == "zh-TW");
            for (k, c) in pl.clusters.iter().enumerate() {
                let (Some(ch), Some(st)) = (text.get(c.start..c.end).and_then(|t| t.chars().next()), pl.styles.get(c.style as usize)) else { continue };
                // One that has given its half already has no more to give.
                if c.kind != ClKind::Text || !is_mark(ch) || c.adv < st.size * 0.9 {
                    continue;
                }
                let blank = if ch == '・' || (taiwan && matches!(ch, '，' | '、')) {
                    Blank::Both
                } else if opens(ch) {
                    Blank::Left
                } else {
                    Blank::Right
                };
                marks.push(Mark { k, blank, dot: ch == '・', size: st.size, taken: 0.0 });
            }
        }
        Squeeze { marks, pull, own: old, hang }
    }
}

/// The word that doesn't fit: its first and last clusters, the spaces after it left out.
fn word(scan: &Scan, pl: &ParaLayout, n: usize) -> Option<(usize, usize)> {
    let first = scan.last_break.map(|b| b + 1)?;
    let mut last = None;
    for k in first..n.min(first + 200) {
        let c = pl.clusters.get(k)?;
        match c.kind {
            ClKind::Text => last = Some(k),
            ClKind::Marker => {}
            ClKind::Space => break,
            ClKind::LineBreak | ClKind::PageBreak | ClKind::ColumnBreak => break,
            _ => return None,
        }
        if c.break_after {
            break;
        }
    }
    last.filter(|l| *l >= scan.j).map(|l| (first, l))
}

/// Tries to keep the word that doesn't fit on the line, by squeezing the marks before it or
/// hanging the one it ends with. True when it stays: its clusters fit from here on.
pub(super) fn keep_word(scan: &mut Scan, bk: &mut Breaker, pl: &mut ParaLayout, text: &str) -> bool {
    if bk.squeeze.marks.is_empty() {
        return false;
    }
    let Some((first, last)) = word(scan, pl, bk.n) else { return false };
    let (c0, edge) = (scan.c0, scan.right_edge);
    let Some(&from) = (first > c0).then(|| scan.xs.get(first - c0).unwrap_or(&scan.x)) else { return false };
    let rest: f32 = pl.clusters.get(scan.j..=last).map_or(0.0, |cs| cs.iter().map(|c| c.adv).sum());
    let over = scan.x + rest - pl.auto_space_after(last) - edge;
    // Where the text before the word ends, the room between the two left out.
    let before = (c0..first).rev().find_map(|k| pl.clusters.get(k).filter(|c| matches!(c.kind, ClKind::Text | ClKind::Object(_))).map(|_| k));
    let Some(end) = before.and_then(|k| Some(scan.xs.get(k - c0)? + pl.clusters.get(k)?.adv - pl.auto_space_after(k))) else { return false };
    let asian = |k: usize| {
        let c = pl.clusters.get(k).and_then(|c| text.get(c.start..c.end)).and_then(|t| t.chars().next());
        c.is_none_or(|c| crate::kinsoku::is_east_asian(c) || c.is_whitespace())
    };
    // The marks on the line that can give, an opening one that starts it left out.
    let on_line: Vec<usize> = bk.squeeze.marks.iter().enumerate().filter(|(_, m)| m.k >= c0 && m.k < first && (m.k > c0 || m.blank == Blank::Right)).map(|(i, _)| i).collect();
    let size = pl.clusters.get(last).and_then(|c| pl.styles.get(c.style as usize)).map_or(10.0, |s| s.size);
    let own = bk.squeeze.marks.iter().position(|m| m.k == last && m.blank == Blank::Right);
    let free_enough = if bk.squeeze.own {
        ((edge - from) * 20.0).round() >= (size * 0.5 * 20.0).round()
    } else {
        let marks = bk.squeeze.marks.iter().filter(|m| m.k >= c0 && m.k < first);
        let real = marks.clone().any(|m| !m.dot);
        let share = match (real && (first..=last).all(asian), (c0..first).all(asian)) {
            (true, true) => 0.0013 + 0.02 / (marks.count() as f32).max(1.0),
            (true, false) => FREE_ASIAN_WORD,
            _ => FREE,
        };
        edge - end >= share * (edge - scan.left)
    };
    let pull = bk.squeeze.pull && free_enough;
    if pull && give(scan, bk, pl, &on_line, over, own.filter(|_| bk.squeeze.own)) {
        scan.kept_to = last + 1;
        return true;
    }
    let Some(own) = own.filter(|_| bk.squeeze.hang) else { return false };
    let Some(ch) = pl.clusters.get(last).and_then(|c| text.get(c.start..c.end)).and_then(|t| t.chars().next()) else { return false };
    let wide = pl.clusters.get(last).map_or(0.0, |c| c.adv);
    if matches!(ch, '：' | '；' | '！' | '？') || wide <= 0.0 {
        return false;
    }
    // With half its width inside it keeps its ink there; with less it starts at the margin. The
    // marks before it give what is missing for the one or the other.
    let cut = if over <= wide / 2.0 + 0.001 || (pull && give(scan, bk, pl, &on_line, over - wide / 2.0, None)) {
        wide / 2.0
    } else if over <= wide + 0.001 || (pull && give(scan, bk, pl, &on_line, over - wide, None)) {
        wide
    } else {
        return false;
    };
    if let Some(m) = bk.squeeze.marks.get_mut(own) {
        m.taken += cut;
    }
    if let Some(c) = pl.clusters.get_mut(last) {
        c.adv -= cut;
    }
    scan.kept_to = last + 1;
    true
}

/// Takes `over` off the marks `on_line`, as much from each (and from the word's `own`, not yet on
/// the line): false, with nothing changed, when one would have to give more than half its em.
fn give(scan: &mut Scan, bk: &mut Breaker, pl: &mut ParaLayout, on_line: &[usize], over: f32, own: Option<usize>) -> bool {
    let all: Vec<usize> = on_line.iter().copied().chain(own).collect();
    let marks = &mut bk.squeeze.marks;
    let taken: f32 = all.iter().filter_map(|i| marks.get(*i)).map(|m| m.taken).sum();
    let level = (taken + over) / all.len().max(1) as f32;
    if all.is_empty() || over <= 0.0 || all.iter().filter_map(|i| marks.get(*i)).any(|m| level > m.size * MOST + 0.01) {
        return false;
    }
    for i in all {
        let Some(m) = marks.get_mut(i) else { continue };
        let cut = (level - m.taken).max(0.0);
        m.taken += cut;
        let Some(c) = pl.clusters.get_mut(m.k) else { continue };
        c.adv -= cut;
        // Its blank left goes: the sign moves over by that much.
        let lead = match m.blank {
            Blank::Right => 0.0,
            Blank::Left => cut,
            Blank::Both => cut / 2.0,
        };
        for g in pl.glyphs.get_mut(c.g0 as usize..c.g1 as usize).into_iter().flatten() {
            g.dx -= lead;
        }
        if m.k < scan.j {
            scan.xs.iter_mut().skip(m.k + 1 - scan.c0).for_each(|x| *x -= cut);
            scan.x -= cut;
        }
    }
    true
}
