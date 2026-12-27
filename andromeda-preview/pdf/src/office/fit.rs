//! Where the lines of a paragraph will break in Word, worked out from the widths of the letters, and the smallest change
//! to the space between letters that makes them break where they do on the page.

use crate::edit::layout::Align;
use crate::office::face::Named;
use crate::office::page::{Para, nepali};
use crate::office::shape;
use crate::office::xml::twips;

/// A letter with its width in points, and what may happen after it.
struct Step {
    wide: f64,
    letter: bool,
    blank: bool,
    /// A line may end after it; and then it shows this much more.
    ends: Option<f64>,
    must: bool,
}

const SHRINK: f64 = 0.25;

/// How a paragraph is to be set.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Fit {
    /// How wide its letters are drawn, in hundredths: joined ones take no space between them.
    pub wide: i64,
    /// More space between letters, in twentieths of a point.
    pub apart: i64,
    /// More room at the end of its lines, in points.
    pub room: f64,
}

impl Default for Fit {
    fn default() -> Self {
        Self { wide: 100, apart: 0, room: 0.0 }
    }
}

/// The size that an Office file can say: halves of a point.
#[must_use]
pub fn halves(size: f64) -> f64 {
    (size * 2.0).round().max(2.0) / 2.0
}

fn steps(p: &Para, faces: &[Named]) -> Option<Vec<Step>> {
    let mut out: Vec<Step> = Vec::new();
    for r in &p.runs {
        let face = faces.get(r.look.face)?;
        let size = halves(r.look.size) * if r.look.raised == 0 { 1.0 } else { 0.58 };
        #[allow(clippy::cast_precision_loss)]
        let apart = twips(r.look.apart) as f64 / 20.0;
        let all: Vec<char> = r.text.chars().collect();
        // Words of joined letters are measured whole; their first letter has all of the width.
        let mut until = 0;
        let mut far = false;
        for (i, c) in all.iter().copied().enumerate() {
            if c == '\t' {
                return None;
            }
            if nepali(c) {
                far = true;
                let mut wide = 0.0;
                if i >= until {
                    until = i + all[i..].iter().take_while(|c| nepali(**c)).count();
                    wide = shape::wide(&all[i..until].iter().collect::<String>(), r.look.nepali_or(), r.look.bold) * size;
                }
                out.push(Step { wide, letter: true, blank: false, ends: None, must: false });
                continue;
            }
            if far && matches!(c, ' ' | '\u{a0}' | ',' | '.' | '-' | '(' | ')' | '\u{2013}' | ':' | '"' | '\u{201c}' | '\u{201d}' | '\u{2018}' | '\u{2019}') {
                let wide = shape::wide(&c.to_string(), r.look.nepali_or(), r.look.bold) * size;
                out.push(Step { wide, letter: true, blank: c == ' ', ends: matches!(c, ' ' | '-' | '\u{2013}').then_some(0.0), must: false });
                continue;
            }
            far = false;
            let mut step = Step { wide: 0.0, letter: true, blank: c == ' ', ends: None, must: c == '\n' };
            if c == '\u{ad}' {
                step.letter = false;
                step.ends = Some(face.width('-')? * size + apart);
            } else if c == '\n' {
                step.letter = false;
                step.ends = Some(0.0);
            } else {
                step.wide = face.width(c)? * size + apart;
                step.ends = matches!(c, ' ' | '-' | '\u{2013}' | '\u{2014}').then_some(0.0);
            }
            out.push(step);
        }
    }
    Some(out)
}

/// Where the lines after the first one start, each word on the first line that has room for it when its spaces shrink by
/// a part of themselves.
fn breaks(steps: &[Step], first: f64, room: f64, more: f64, shrink: f64, grown: f64) -> Vec<usize> {
    let mut out = Vec::new();
    let (mut now, mut left, mut spaces) = (0.0, room - first, 0.0);
    // The last place a line could end, and how long it is up to there.
    let mut last: Option<(usize, f64)> = None;
    let mut i = 0;
    while i < steps.len() {
        let s = &steps[i];
        let wide = if s.letter { grown * s.wide + more } else { 0.0 };
        now += wide;
        if s.blank {
            spaces += wide;
        }
        // A space at the end needs no room.
        if !s.blank && now - shrink * spaces > left + 0.01
            && let Some((at, _)) = last
        {
            out.push(at);
            i = at;
            (now, left, last, spaces) = (0.0, room, None, 0.0);
            continue;
        }
        if s.must {
            out.push(i + 1);
            (now, left, last, spaces) = (0.0, room, None, 0.0);
        } else if let Some(shown) = s.ends
            && (s.blank || now + shown - shrink * spaces <= left + 0.01)
        {
            last = Some((i + 1, now));
        }
        i += 1;
    }
    if out.last() == Some(&steps.len()) {
        out.pop();
    }
    out
}

/// The change that makes a paragraph's lines break as they did. `room` is how wide its lines may be, and `most` how wide
/// they can be at all, in a cell.
#[must_use]
pub fn fit(p: &Para, faces: &[Named], room: f64, most: f64) -> Fit {
    let none = Fit::default();
    let Some(steps) = steps(p, faces).filter(|s| s.len() < 20_000) else { return none };
    let fit = lines(p, &steps, room);
    // A line alone stays one, and no word is parted: closer letters where a cell has no room for them.
    let widths = |s: &Step| if s.letter { s.wide * fit.wide as f64 / 100.0 + fit.apart as f64 / 20.0 } else { 0.0 };
    let (mut longest, mut now, mut count, mut held) = (0.0, 0.0, 0_u32, 0_u32);
    for s in &steps {
        if !s.blank || p.lines.len() == 1 {
            now += widths(s);
            held += u32::from(s.letter);
        }
        if now > longest {
            (longest, count) = (now, held);
        }
        if s.must || p.lines.len() > 1 && s.ends.is_some() {
            (now, held) = (0.0, 0);
        }
    }
    if p.back || longest <= most || most < 4.0 || count == 0 {
        return fit;
    }
    let far = p.runs.iter().any(|r| r.text.chars().any(nepali));
    #[allow(clippy::cast_possible_truncation)]
    let wide = ((most / longest * fit.wide as f64).floor() as i64).clamp(70, 100);
    #[allow(clippy::cast_possible_truncation)]
    let less = ((longest - most) / f64::from(count) * 20.0).ceil() as i64;
    if far || less as f64 / 20.0 > 0.06 * p.size { Fit { wide, ..fit } } else { Fit { apart: fit.apart - less, ..fit } }
}

/// Where a few lines would take up words of the next one, which began a line of its own on the page.
#[must_use]
pub fn held(p: &Para, faces: &[Named], room: f64, fit: Fit) -> Vec<usize> {
    if p.back || p.align == Align::Both || !(2..=3).contains(&p.lines.len()) || p.breaks.len() + 1 != p.lines.len() {
        return Vec::new();
    }
    let Some(mut steps) = steps(p, faces) else { return Vec::new() };
    let first = if matches!(p.align, Align::Center | Align::Right) { 0.0 } else { p.first - p.x0 };
    let mut out = Vec::new();
    for at in &p.breaks {
        #[allow(clippy::cast_precision_loss)]
        let got = breaks(&steps, first, room + fit.room, fit.apart as f64 / 20.0, 0.0, fit.wide as f64 / 100.0);
        if !got.contains(at) && got.iter().all(|g| g < at || *g > at + 1) && steps.get(at.wrapping_sub(1)).is_some_and(|s| s.blank) {
            steps[at - 1] = Step { wide: 0.0, letter: false, blank: false, ends: Some(0.0), must: true };
            out.push(*at - 1);
        }
    }
    out
}

fn lines(p: &Para, steps: &[Step], room: f64) -> Fit {
    let none = Fit::default();
    let far = p.runs.iter().any(|r| r.text.chars().any(nepali));
    if far && p.lines.len() == 1 && !p.back {
        // One line stays as long as it was.
        let now: f64 = steps.iter().map(|s| s.wide).sum();
        #[allow(clippy::cast_possible_truncation)]
        let wide = ((p.lines[0].1 - p.lines[0].0) / now.max(0.1) * 100.0).floor() as i64;
        return Fit { wide: if (99..=101).contains(&wide) { 100 } else { wide.clamp(80, 112) }, ..none };
    }
    if p.back || p.lines.len() < 2 || p.breaks.len() + 1 != p.lines.len() {
        return none;
    }
    let first = if matches!(p.align, Align::Center | Align::Right) { 0.0 } else { p.first - p.x0 };
    let rooms: &[f64] = if p.align == Align::Both { &[0.0, 1.0, 2.0] } else { &[0.0, 1.0, 2.0, 4.0, 7.0] };
    // Word since 2013 brings a word up when closer spaces make room for it, in text that is set to a width.
    let shrink = if p.align == Align::Both { SHRINK } else { 0.0 };
    let mut best: Option<((usize, i64), Fit)> = None;
    let ways: Vec<(i64, i64)> = if far { (0..=16).flat_map(|n| [(0, 100 - n), (0, 100 + n)]).skip(1).collect() } else { [0_i64, -1, 1, -2, 2, -3, 3, -4, 4, -5, 5, -6, 6, -8, 8].iter().map(|m| (*m, 100)).collect() };
    for (more, wide) in ways {
        for (n, extra) in rooms.iter().enumerate() {
            #[allow(clippy::cast_precision_loss)]
            let got = breaks(steps, first, room + extra, more as f64 / 20.0, shrink, wide as f64 / 100.0);
            // First as many lines as there were, then the same ones.
            let lines = got.len().abs_diff(p.breaks.len());
            let off = p.breaks.iter().zip(&got).filter(|(a, b)| a != b).count();
            let cost = (lines * 1000 + off * 10, (more.abs() + (wide - 100).abs()) * 3 + i64::try_from(n).unwrap_or(0));
            if best.as_ref().is_none_or(|b| cost < b.0) {
                best = Some((cost, Fit { wide, apart: more, room: *extra }));
            }
            if cost.0 == 0 && more == 0 && wide == 100 {
                return Fit { wide, apart: more, room: *extra };
            }
        }
    }
    best.map_or(none, |b| b.1)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn all(text: &str) -> Vec<Step> {
        text.chars().map(|c| Step { wide: 1.0, letter: c != '\n', blank: c == ' ', ends: matches!(c, ' ' | '-' | '\n').then_some(0.0), must: c == '\n' }).collect()
    }

    #[test]
    fn lines_break_where_there_is_no_more_room() {
        assert_eq!(breaks(&all("aa bb cc"), 0.0, 5.0, 0.0, 0.0, 1.0), [6]);
        assert_eq!(breaks(&all("aa bb cc"), 1.0, 5.0, 0.0, 0.0, 1.0), [3]);
        assert_eq!(breaks(&all("aa-bb"), 0.0, 4.0, 0.0, 0.0, 1.0), [3]);
        assert_eq!(breaks(&all("aa\nbb"), 0.0, 9.0, 0.0, 0.0, 1.0), [3]);
        // A word longer than a line has nowhere to break.
        assert_eq!(breaks(&all("aaaaaaaa bb"), 0.0, 4.0, 0.0, 0.0, 1.0), [9]);
        // Closer spaces too, where they may shrink.
        assert_eq!(breaks(&all("aa bb cc"), 0.0, 4.8, 0.0, 0.0, 1.0), [3, 6]);
        assert_eq!(breaks(&all("aa bb cc"), 0.0, 4.8, 0.0, 0.2, 1.0), [6]);
        // Closer letters bring a word up.
        assert_eq!(breaks(&all("aa bb cc"), 0.0, 7.9, 0.0, 0.0, 1.0), [6]);
        assert!(breaks(&all("aa bb cc"), 0.0, 7.9, -0.05, 0.0, 1.0).is_empty());
    }
}
