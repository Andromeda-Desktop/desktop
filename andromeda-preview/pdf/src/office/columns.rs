//! Figures that stand in columns are apart, also where the page has no more than a space between them: what reads like
//! one line of text is a row, and each figure has a cell of its own.

use crate::edit::layout::{Align, Block, Kind, Line, Word};

/// A number as tables have them, with its sign, currency or note.
#[must_use]
pub fn figure(text: &str) -> bool {
    let core = text.trim_matches(|c: char| matches!(c, '(' | ')' | '[' | ']' | '$' | '€' | '£' | '¥' | '₹' | '%' | '*' | '+' | '-' | '\u{2212}' | '\u{2013}' | '\u{2014}' | '†' | '‡' | '<' | '>' | '~'));
    let digit = |c: char| c.is_ascii_digit() || ('०'..='९').contains(&c);
    core.chars().any(digit) && core.chars().all(|c| digit(c) || matches!(c, '.' | ',' | '\'' | '\u{2019}' | '/' | ':' | '-' | '\u{2013}'))
}

/// Says that there is none: "-", "n.a.".
fn none(text: &str) -> bool {
    matches!(text, "-" | "\u{2013}" | "\u{2014}" | "\u{2212}" | "--" | "\u{2026}" | "..." | "n.a." | "n/a" | "N/A" | "NA" | "*" | "**" | "$" | "Rs." | "x" | "X")
}

fn dots(text: &str) -> bool {
    text.chars().filter(|c| matches!(c, '.' | '\u{2026}' | '\u{b7}')).count() > 2 && text.ends_with(['.', '\u{2026}', '\u{b7}'])
}

/// Words of a line that are one part: from, to, and whether it is a figure.
fn parts(line: &Line) -> Vec<(usize, usize, bool)> {
    let texts: Vec<String> = line.words.iter().map(Word::text).collect();
    let mut out: Vec<(usize, usize, bool)> = Vec::new();
    let gap = |i: usize| (line.words[i].x0() - line.words[i - 1].x1()) / line.size.max(1.0);
    let plain = |t: &str, n: std::ops::RangeInclusive<usize>| n.contains(&t.chars().count()) && t.chars().all(|c| c.is_ascii_digit());
    for (i, t) in texts.iter().enumerate() {
        if i > 0 && line.words[i].close && gap(i) < 0.15 && let Some(last) = out.last_mut() {
            // One word in two pieces.
            last.1 = i + 1;
            last.2 = figure(&texts[last.0..=i].concat());
            continue;
        }
        let is = figure(t) || none(t);
        if i > 0 && let Some(last) = out.last_mut() {
            // "1 234 567" is one number, "$ 12" and "12 %" too.
            let head = t.split(['.', ',']).next().unwrap_or_default();
            let grown = last.2 && plain(texts[i - 1].trim_start_matches(['-', '(', '\u{2212}']), 1..=3) && plain(head, 3..=3) && t.len() < 8 && gap(i) < 0.4;
            let signed = matches!(texts[i - 1].as_str(), "$" | "€" | "£" | "₹" | "Rs." | "(" | "-" | "\u{2212}") && figure(t) && last.1 - last.0 == 1 && gap(i) < 0.8 || matches!(t.as_str(), "%" | ")") && last.2;
            if grown || signed || !is && !last.2 {
                last.1 = i + 1;
                last.2 |= is;
                continue;
            }
        }
        out.push((i, i + 1, is));
    }
    out
}

fn part(block: &Block, line: &Line, from: usize, to: usize, first: bool) -> Block {
    let words = line.words[from..to].to_vec();
    let x0 = words.iter().map(Word::x0).fold(f64::MAX, f64::min);
    let x1 = words.iter().map(Word::x1).fold(f64::MIN, f64::max);
    Block {
        kind: Kind::Line,
        turn: block.turn,
        lines: vec![Line { words, x0, x1, y: line.y, size: line.size }],
        marker: if first { block.marker.clone() } else { Vec::new() },
        sign: if first { block.sign.clone() } else { String::new() },
        align: Align::Left,
        left: x0,
        right: x1,
        lead: 0.0,
        back: false,
        cell: block.cell,
        again: false,
    }
}

/// Takes the lines apart whose figures stand under and over those of other lines.
#[must_use]
pub fn apart(blocks: Vec<Block>) -> Vec<Block> {
    // Where figures end, and in which line.
    let mut ends: Vec<(f64, f64)> = Vec::new();
    for line in blocks.iter().filter(|b| !b.back).flat_map(|b| &b.lines) {
        ends.extend(parts(line).iter().filter(|p| p.2).map(|p| (line.words[p.1 - 1].x1(), line.y)));
    }
    if ends.len() < 4 {
        return blocks;
    }
    ends.sort_by(|a, b| a.0.total_cmp(&b.0));
    let held = |x: f64, y: f64| {
        let from = ends.partition_point(|e| e.0 < x - 1.2);
        ends[from..].iter().take_while(|e| e.0 <= x + 1.2).filter(|e| (e.1 - y).abs() > 2.0).count() > 1
    };
    let mut out = Vec::with_capacity(blocks.len());
    for block in blocks {
        if block.back {
            out.push(block);
            continue;
        }
        let mut all: Vec<Vec<(usize, usize)>> = Vec::new();
        let mut cut = false;
        // Lines of nothing but figures in a column are no paragraph.
        let mut figures = block.lines.len() > 1;
        for line in &block.lines {
            let parts = parts(line);
            let good: Vec<bool> = parts.iter().map(|p| p.2 && held(line.words[p.1 - 1].x1(), line.y)).collect();
            figures &= good.iter().all(|g| *g);
            let count = good.iter().filter(|g| **g).count();
            let mut cells: Vec<(usize, usize)> = Vec::new();
            for (i, p) in parts.iter().enumerate() {
                let split = i > 0 && count > 1 && good[i] && {
                    let before = &line.words[p.0 - 1];
                    let gap = (line.words[p.0].x0() - before.x1()) / line.size.max(1.0);
                    good[i - 1] || dots(&before.text()) || gap > 0.55
                } || i > 0 && count > 1 && good[i - 1] && !p.2 && (line.words[p.0].x0() - line.words[p.0 - 1].x1()) / line.size.max(1.0) > 0.8;
                match cells.last_mut() {
                    Some(last) if !split => last.1 = p.1,
                    _ => cells.push((p.0, p.1)),
                }
            }
            cut |= cells.len() > 1;
            all.push(cells);
        }
        if !cut && !figures {
            out.push(block);
            continue;
        }
        for (l, (line, cells)) in block.lines.iter().zip(all).enumerate() {
            for (c, (from, to)) in cells.into_iter().enumerate() {
                out.push(part(&block, line, from, to, l == 0 && c == 0));
            }
        }
    }
    out
}
