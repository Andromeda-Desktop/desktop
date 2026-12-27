//! The places of a page that wait to be filled in, though the file has no form: lines and dots to write on, empty
//! boxes and cells, squares and circles to tick, and where to sign. They are found the way a reader finds them, by
//! what is drawn there and the words beside it.

use crate::doc::{Doc, Page};
use crate::edit::layout::{Layout, read};
use crate::edit::trace::{Shape, at};
use crate::form::{CELLS, Kind, LINES};
use crate::object::{Parser, Token};

type Area = [f64; 4];

/// A place to fill in. Its area is in points from the top left of the page as it shows.
#[derive(Clone, Debug)]
pub struct Blank {
    pub area: Area,
    pub kind: Kind,
    /// [`LINES`] or [`CELLS`].
    pub flags: u32,
    /// How many letters go in, for one of [`CELLS`].
    pub longest: u32,
    /// The words that ask for it.
    pub label: String,
    /// Circles of one question share this number.
    pub group: usize,
    /// It is there for nothing else.
    pub sure: bool,
}

/// Letters of one line without a wide gap between them.
#[derive(Clone, Debug)]
struct Run {
    a: Area,
    text: String,
    /// The baseline.
    y: f64,
    size: f64,
}

/// A sign, or a stretch of the ones people write on.
#[derive(Clone, Debug)]
struct Sign {
    x0: f64,
    x1: f64,
    y: f64,
    size: f64,
    text: String,
    /// A word begins with it.
    starts: bool,
    tick: Option<Kind>,
}

#[derive(Default)]
struct Seen {
    runs: Vec<Run>,
    /// Every letter's box, turned ones too.
    ink: Vec<Area>,
    /// Stretches of low lines or dots.
    leaders: Vec<Run>,
    ticks: Vec<(Kind, Area)>,
    /// from, to, at.
    flat: Vec<[f64; 3]>,
    upright: Vec<[f64; 3]>,
    circles: Vec<Area>,
    /// Dark areas and pictures: nobody writes on them.
    taken: Vec<Area>,
    /// Lines that go neither along nor across: drawings, and marks in a box.
    slanted: Vec<Area>,
    /// Boxes painted in a light colour.
    soft: Vec<Area>,
}

const fn wide(a: Area) -> f64 {
    a[2] - a[0]
}

const fn high(a: Area) -> f64 {
    a[3] - a[1]
}

fn shared(a: Area, b: Area) -> f64 {
    (a[2].min(b[2]) - a[0].max(b[0])).max(0.0) * (a[3].min(b[3]) - a[1].max(b[1])).max(0.0)
}

fn middle(a: Area) -> (f64, f64) {
    (f64::midpoint(a[0], a[2]), f64::midpoint(a[1], a[3]))
}

fn holds(a: Area, (x, y): (f64, f64)) -> bool {
    x > a[0] && x < a[2] && y > a[1] && y < a[3]
}

fn light(rgb: u32) -> f64 {
    let part = |s: u32, w: f64| f64::from(rgb >> s & 0xff) / 255.0 * w;
    part(16, 0.299) + part(8, 0.587) + part(0, 0.114)
}

/// A colour of its own, as the bars of a chart have.
fn strong(rgb: u32) -> bool {
    let part = |s: u32| rgb >> s & 0xff;
    let all = [part(16), part(8), part(0)];
    all.iter().max().unwrap_or(&0) - all.iter().min().unwrap_or(&0) > 128
}

/// The straight sides of a path as it was drawn.
#[derive(Default)]
struct Made {
    /// Along or across the page, as thin boxes.
    sides: Vec<Area>,
    slanted: Vec<Area>,
}

impl Made {
    fn of(layout: &Layout, shape: &Shape) -> Self {
        let mut out = Self::default();
        let data = layout.trace.scopes[shape.scope].data.get(shape.range.clone()).unwrap_or_default();
        let mut parser = Parser::new(data);
        let mut n: Vec<f64> = Vec::new();
        let (mut from, mut now) = ((0.0, 0.0), (0.0, 0.0));
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    n.extend(v.number());
                    continue;
                }
                Token::Op(op) => op,
            };
            match (op.as_slice(), n.as_slice()) {
                (b"m", [.., x, y]) => {
                    from = at(shape.at, *x, *y);
                    now = from;
                }
                (b"l", [.., x, y]) => {
                    let to = at(shape.at, *x, *y);
                    out.side(now, to);
                    now = to;
                }
                (b"c" | b"v" | b"y", [.., x, y]) => now = at(shape.at, *x, *y),
                (b"h" | b"s" | b"b" | b"b*", _) => {
                    out.side(now, from);
                    now = from;
                }
                (b"re", [.., x, y, w, h]) => {
                    let corners = [(*x, *y), (x + w, *y), (x + w, y + h), (*x, y + h)].map(|(x, y)| at(shape.at, x, y));
                    for i in 0..4 {
                        out.side(corners[i], corners[(i + 1) % 4]);
                    }
                }
                _ => {}
            }
            n.clear();
        }
        out
    }

    fn side(&mut self, a: (f64, f64), b: (f64, f64)) {
        let area = [a.0.min(b.0), a.1.min(b.1), a.0.max(b.0), a.1.max(b.1)];
        let (w, h) = (wide(area), high(area));
        if w.min(h) > 1.2 && w.min(h) > 0.03 * w.max(h) {
            self.slanted.push(area);
        } else if w.max(h) > 0.2 {
            self.sides.push(area);
        }
    }
}

/// A letter that is a box or a circle to tick. Fonts of signs store those as other letters.
fn tick_sign(text: &str, font: &str) -> Option<Kind> {
    let c = text.chars().next().filter(|_| text.chars().count() == 1)?;
    match c {
        '☐' | '□' | '▢' | '◻' | '⬜' | '❏' | '❐' | '❑' | '❒' | '⎕' => return Some(Kind::Check),
        '○' | '◯' | '❍' | '⚪' => return Some(Kind::Radio),
        _ => {}
    }
    let code = u32::from(c);
    let code = if (0xf000..0xf100).contains(&code) { code - 0xf000 } else { code };
    let font = font.to_lowercase();
    if font.contains("wingdings") && !font.contains("wingdings2") && !font.contains("wingdings3") && !font.contains("wingdings-") {
        return match code {
            0x6f | 0x70 | 0x71 | 0x72 | 0xa8 => Some(Kind::Check),
            0xa1 => Some(Kind::Radio),
            _ => None,
        };
    }
    if font.contains("wingdings2") {
        return matches!(code, 0x2a | 0xa3).then_some(Kind::Check);
    }
    if font.contains("webdings") {
        return (code == 0x63).then_some(Kind::Check);
    }
    if font.contains("dingbats") {
        return match code {
            0x6f..=0x72 => Some(Kind::Check),
            0x6d => Some(Kind::Radio),
            _ => None,
        };
    }
    None
}

fn low(c: char) -> bool {
    c == '_'
}

fn dot(c: char) -> bool {
    matches!(c, '.' | '\u{2026}' | '\u{b7}' | '\u{2024}' | '\u{2025}')
}

fn dash(c: char) -> bool {
    matches!(c, '-' | '\u{2010}'..='\u{2015}')
}

impl Seen {
    fn of(doc: &Doc, page: &Page, layout: &Layout) -> Self {
        let mut out = Self::default();
        out.letters(doc, page, layout);
        out.lines(page, layout);
        out
    }

    fn letters(&mut self, doc: &Doc, page: &Page, layout: &Layout) {
        let names: Vec<String> = layout.trace.fonts.iter().map(|f| crate::edit::pen::plain_name(doc, &f.resource)).collect();
        let mut signs: Vec<Sign> = Vec::new();
        for block in &layout.blocks {
            for (letter, starts) in block.lines.iter().flat_map(|l| &l.words).flat_map(|w| w.letters.iter().enumerate().map(|(i, l)| (l, i == 0 && !w.close))) {
                let at = |x: f64, y: f64| {
                    let (x, y) = block.place(x, y);
                    page.to_shown(x, y)
                };
                let (from, to) = (at(letter.x0, letter.y), at(letter.x1, letter.y));
                let (a, b) = (at(letter.x0, letter.y - 0.2 * letter.size), at(letter.x1, letter.y + 0.72 * letter.size));
                let area = [a.0.min(b.0), a.1.min(b.1), a.0.max(b.0), a.1.max(b.1)];
                if !letter.text.trim().is_empty() {
                    self.ink.push(area);
                }
                if to.0 < from.0 || (to.1 - from.1).abs() > 0.02 * (to.0 - from.0).abs() + 0.05 {
                    continue; // turned
                }
                let name = letter.glyphs.first().and_then(|g| names.get(layout.trace.glyphs[*g].font)).map_or("", String::as_str);
                signs.push(Sign { x0: from.0, x1: to.0, y: from.1, size: letter.size, text: letter.text.clone(), starts, tick: tick_sign(&letter.text, name) });
            }
        }
        signs.sort_by(|a, b| a.y.total_cmp(&b.y));
        let mut rows: Vec<Vec<Sign>> = Vec::new();
        for s in signs {
            match rows.last_mut() {
                Some(row) if (row[0].y - s.y).abs() < 0.25 * s.size.min(row[0].size) => row.push(s),
                _ => rows.push(vec![s]),
            }
        }
        for mut row in rows {
            row.sort_by(|a, b| a.x0.total_cmp(&b.x0));
            self.row(&row);
        }
        self.contents();
    }

    /// One line of signs, left to right: words, stretches to write on, and boxes to tick.
    fn row(&mut self, row: &[Sign]) {
        let blank = |s: &Sign| s.text.trim().is_empty();
        let mut i = 0;
        let mut run: Option<Run> = None;
        while i < row.len() {
            let s = &row[i];
            if blank(s) {
                i += 1;
                continue;
            }
            let area = [s.x0, s.y - 0.72 * s.size, s.x1, s.y + 0.2 * s.size];
            if let Some(kind) = s.tick {
                self.runs.extend(run.take());
                self.ticks.push((kind, area));
                i += 1;
                continue;
            }
            // "[ ]" and "( )"
            if matches!(s.text.as_str(), "[" | "(")
                && let Some(next) = row[i + 1..].iter().find(|n| !blank(n))
                && matches!((s.text.as_str(), next.text.as_str()), ("[", "]") | ("(", ")"))
                && (0.2 * s.size..2.5 * s.size).contains(&(next.x0 - s.x1))
            {
                self.runs.extend(run.take());
                self.ticks.push((Kind::Check, [s.x0, area[1], next.x1, area[3]]));
                i = row.iter().position(|n| std::ptr::eq(n, next)).unwrap_or(i) + 1;
                continue;
            }
            // Low lines or dots in a row.
            let same = |c: fn(char) -> bool| {
                let mut end = i;
                let (mut last, mut count) = (s.x1, 0);
                for (j, n) in row.iter().enumerate().skip(i) {
                    if blank(n) {
                        continue;
                    }
                    if !n.text.chars().all(c) || n.x0 - last > 1.2 * s.size {
                        break;
                    }
                    count += n.text.chars().map(|c| if c == '\u{2026}' { 3 } else { 1 }).sum::<usize>();
                    last = last.max(n.x1);
                    end = j + 1;
                }
                (end, last, count)
            };
            let found = [(low as fn(char) -> bool, 3), (dot as fn(char) -> bool, 7), (dash as fn(char) -> bool, 7)].into_iter().find_map(|(c, least)| {
                let (end, to, count) = same(c);
                (count >= least && to - s.x0 > 14.0).then_some((end, to))
            });
            if let Some((end, to)) = found {
                self.runs.extend(run.take());
                self.leaders.push(Run { a: [s.x0, area[1], to, area[3]], text: s.text.clone(), y: s.y, size: s.size });
                i = end;
                continue;
            }
            match &mut run {
                Some(r) if s.x0 - r.a[2] < 0.9 * s.size.max(r.size) => {
                    if s.starts || s.x0 - r.a[2] > 0.18 * s.size {
                        r.text.push(' ');
                    }
                    r.text.push_str(&s.text);
                    r.a = [r.a[0], r.a[1].min(area[1]), r.a[2].max(area[2]), r.a[3].max(area[3])];
                    r.size = r.size.max(s.size);
                }
                _ => {
                    self.runs.extend(run.take());
                    run = Some(Run { a: area, text: s.text.clone(), y: s.y, size: s.size });
                }
            }
            i += 1;
        }
        self.runs.extend(run);
    }

    /// The dots of a table of contents lead to a number and wait for nothing.
    fn contents(&mut self) {
        let ends: Vec<bool> = self.leaders.iter().map(|l| {
            let after = self.runs.iter().filter(|r| (r.y - l.y).abs() < 0.3 * l.size && r.a[0] > l.a[2] - 1.0).min_by(|a, b| a.a[0].total_cmp(&b.a[0]));
            let before = self.runs.iter().any(|r| (r.y - l.y).abs() < 0.3 * l.size && r.a[2] < l.a[0] + 2.0);
            before && l.text.chars().all(dot) && after.is_some_and(|r| {
                let t = r.text.trim();
                !t.is_empty() && t.chars().count() <= 9 && t.chars().any(|c| c.is_numeric() || matches!(c, 'i' | 'v' | 'x'))
                    && t.chars().all(|c| c.is_numeric() || matches!(c, 'i' | 'v' | 'x' | '-' | '.' | ' ' | ',' | '$'))
            })
        }).collect();
        if ends.iter().filter(|e| **e).count() >= 2 {
            let mut keep = ends.iter().map(|e| !e);
            self.leaders.retain(|_| keep.next().unwrap_or(true));
        }
    }

    fn lines(&mut self, page: &Page, layout: &Layout) {
        const THIN: f64 = 2.6;
        let whole = page.size();
        for shape in &layout.trace.shapes {
            let visible = shape.stroke.is_some_and(|c| light(c) < 0.97) || shape.fill.is_some_and(|c| light(c) < 0.985);
            if !visible {
                continue;
            }
            if !shape.curved || shape.round {
                let made = Made::of(layout, shape);
                if !made.slanted.is_empty() {
                    let c = page.rect_to_shown(shape.clip);
                    for s in &made.slanted {
                        let p = page.rect_to_shown(*s);
                        let p = [p[0].max(c[0]), p[1].max(c[1]), p[2].min(c[2]), p[3].min(c[3])];
                        if wide(p) > 0.0 && high(p) > 0.0 {
                            self.slanted.push(p);
                        }
                    }
                    continue;
                }
                if shape.fill.is_none() && !made.sides.is_empty() {
                    // Lines, and not the box around them.
                    let c = page.rect_to_shown(shape.clip);
                    for s in &made.sides {
                        let p = page.rect_to_shown(*s);
                        let p = [p[0].max(c[0]), p[1].max(c[1]), p[2].min(c[2]), p[3].min(c[3])];
                        if wide(p) >= high(p) && wide(p) >= 0.0 {
                            self.flat.push([p[0], p[2], f64::midpoint(p[1], p[3])]);
                        } else if high(p) > 0.0 {
                            self.upright.push([p[1], p[3], f64::midpoint(p[0], p[2])]);
                        }
                    }
                    continue;
                }
            }
            for part in &shape.parts {
                let c = shape.clip;
                let cut = [part[0].max(c[0]), part[1].max(c[1]), part[2].min(c[2]), part[3].min(c[3])];
                if cut[2] < cut[0] || cut[3] < cut[1] {
                    continue;
                }
                let p = page.rect_to_shown(cut);
                let (w, h) = (wide(p), high(p));
                let dark = shape.fill.is_some_and(|c| light(c) < 0.55 || strong(c));
                if shape.curved && !shape.round {
                    let circle = (4.5..24.0).contains(&w) && (0.85..1.18).contains(&(w / h.max(0.1)));
                    if circle && shape.stroke.is_some() && !dark && closed(layout, shape) {
                        self.circles.push(p);
                    } else if dark && w > 5.0 && h > 5.0 {
                        self.taken.push(p);
                    }
                    continue;
                }
                if h <= THIN && w >= h {
                    self.flat.push([p[0], p[2], f64::midpoint(p[1], p[3])]);
                } else if w <= THIN {
                    self.upright.push([p[1], p[3], f64::midpoint(p[0], p[2])]);
                } else if w > 0.97 * whole.0 && h > 0.97 * whole.1 {
                    // the paper
                } else {
                    if dark && shape.fill.is_some() {
                        self.taken.push(p);
                    } else if shape.fill.is_some() && shape.stroke.is_none() {
                        self.soft.push(p);
                    }
                    self.flat.extend([[p[0], p[2], p[1]], [p[0], p[2], p[3]]]);
                    self.upright.extend([[p[1], p[3], p[0]], [p[1], p[3], p[2]]]);
                }
            }
        }
        for d in &layout.trace.drawn {
            let p = page.rect_to_shown(d.area);
            if wide(p) < 0.9 * whole.0 || high(p) < 0.9 * whole.1 {
                self.taken.push(p);
            }
        }
        self.flat = joined(std::mem::take(&mut self.flat));
        self.upright = joined(std::mem::take(&mut self.upright));
    }

    /// The smallest boxes that lines close on every side. The outer side of a table may be open: there its lines end
    /// under each other.
    fn cells(&self) -> Vec<Area> {
        const NEAR: f64 = 1.6;
        if self.flat.len() * self.upright.len() > 3_000_000 {
            return Vec::new();
        }
        let real = self.upright.len();
        let mut upright = self.upright.clone();
        if self.flat.len() < 1500 {
            for (i, f) in self.flat.iter().enumerate() {
                for side in [0, 1] {
                    let next = self.flat[i + 1..].iter().find(|o| (o[side] - f[side]).abs() < 2.5 && o[2] - f[2] > 9.0);
                    if let Some(n) = next.filter(|n| n[2] - f[2] < 60.0 && f[1] - f[0] > 14.0 && n[1] - n[0] > 14.0) {
                        let drawn = self.upright.iter().any(|u| (u[2] - f[side]).abs() < 4.0 && u[0] < n[2] - 3.0 && u[1] > f[2] + 3.0);
                        if !drawn {
                            upright.push([f[2], n[2], f64::midpoint(f[side], n[side])]);
                        }
                    }
                }
            }
        }
        let meets = |f: &[f64; 3], u: &[f64; 3]| u[2] > f[0] - NEAR && u[2] < f[1] + NEAR && f[2] > u[0] - NEAR && f[2] < u[1] + NEAR;
        // For each line across, the lines down that meet it, from the left; and the other way round.
        let down: Vec<Vec<usize>> = self.flat.iter().map(|f| {
            let mut v: Vec<usize> = (0..upright.len()).filter(|&j| meets(f, &upright[j])).collect();
            v.sort_by(|&a, &b| upright[a][2].total_cmp(&upright[b][2]));
            v
        }).collect();
        let mut across: Vec<Vec<usize>> = vec![Vec::new(); upright.len()];
        for (i, v) in down.iter().enumerate() {
            for &j in v {
                across[j].push(i);
            }
        }
        for v in &mut across {
            v.sort_by(|&a, &b| self.flat[a][2].total_cmp(&self.flat[b][2]));
        }
        let mut out: Vec<Area> = Vec::new();
        for (i, v) in down.iter().enumerate() {
            for (n, &j) in v.iter().enumerate() {
                let top = self.flat[i][2];
                let left = upright[j][2];
                let below = across[j].iter().filter(|&&l| self.flat[l][2] > top + 3.0 && self.flat[l][2] - top > NEAR);
                let found = below.into_iter().find_map(|&l| {
                    v[n + 1..].iter().find(|&&k| upright[k][2] > left + 3.0 && (j < real || k < real) && meets(&self.flat[l], &upright[k])).map(|&k| [left, top, upright[k][2], self.flat[l][2]])
                });
                out.extend(found);
                if out.len() > 20_000 {
                    return out;
                }
            }
        }
        out.sort_by(|a, b| (wide(*a) * high(*a)).total_cmp(&(wide(*b) * high(*b))));
        let mut kept: Vec<Area> = Vec::new();
        for c in out {
            if !kept.iter().any(|k| (0..4).all(|i| (k[i] - c[i]).abs() < 2.0)) {
                kept.push(c);
            }
        }
        kept
    }
}

/// A path that goes all the way round, and no bent corner.
fn closed(layout: &Layout, shape: &Shape) -> bool {
    let data = &layout.trace.scopes[shape.scope].data;
    let path = data.get(shape.range.clone()).unwrap_or_default();
    path.split(u8::is_ascii_whitespace).filter(|op| matches!(*op, b"c" | b"v" | b"y")).count() >= 3 * shape.parts.len()
}

/// Lines on one line that touch, or follow each other as dashes do, as one.
fn joined(mut lines: Vec<[f64; 3]>) -> Vec<[f64; 3]> {
    lines.retain(|l| l.iter().all(|v| v.is_finite()));
    lines.sort_by(|a, b| a[2].total_cmp(&b[2]).then(a[0].total_cmp(&b[0])));
    // Those of about one height, as one.
    let mut out: Vec<[f64; 3]> = Vec::new();
    let mut i = 0;
    while i < lines.len() {
        let mut end = i + 1;
        while end < lines.len() && lines[end][2] - lines[end - 1][2] < 0.7 && lines[end][2] - lines[i][2] < 2.0 {
            end += 1;
        }
        let mut band = lines[i..end].to_vec();
        band.sort_by(|a, b| a[0].total_cmp(&b[0]));
        let mut last = band[0];
        for l in &band[1..] {
            let small = (l[1] - l[0]).max(0.4).min((last[1] - last[0]).max(0.4)) < 8.0;
            if l[0] <= last[1] + if small { 3.2 } else { 1.2 } {
                last[1] = last[1].max(l[1]);
            } else {
                out.push(last);
                last = *l;
            }
        }
        out.push(last);
        i = end;
    }
    out.retain(|l| l[1] - l[0] >= 4.0);
    out
}

/// Words that ask for a signature.
fn signs(label: &str) -> bool {
    let l = label.to_lowercase();
    const ASKS: [&str; 17] = ["signature", "signed", "sign here", "initials", "हस्ताक्षर", "दस्तखत", "सहीछाप", "सही छाप", "unterschrift", "signatur", "firma", "assinatura", "podpis", "подпись", "imza", "signé", "توقيع"];
    ASKS.iter().any(|a| l.contains(a))
}

fn tidy(text: &str) -> String {
    text.split_whitespace().collect::<Vec<_>>().join(" ").trim_matches(|c: char| matches!(c, ':' | '-' | '–' | '*' | '.' | '_' | '…' | ' ' | '：')).to_owned()
}

/// Every place of `page` that waits to be filled in, in reading order.
#[must_use]
pub fn find(doc: &Doc, page: &Page) -> Vec<Blank> {
    let layout = read(doc, page);
    let seen = Seen::of(doc, page, &layout);
    let mut out: Vec<Blank> = Vec::new();
    let add = |out: &mut Vec<Blank>, area: Area, kind: Kind, flags: u32, longest: u32, sure: bool| {
        let own = (wide(area) * high(area)).max(0.1);
        let over = out.iter().any(|b| shared(b.area, area) > 0.25 * own.min(wide(b.area) * high(b.area)));
        let taken = seen.taken.iter().any(|t| shared(*t, area) > 0.3 * own);
        if !over && !taken {
            out.push(Blank { area, kind, flags, longest, label: String::new(), group: 0, sure });
        }
    };
    let cells = seen.cells();
    let crossed = |a: Area| seen.slanted.iter().any(|s| shared(*s, a) > 0.0 && (holds(a, middle(*s)) || shared(*s, a) > 0.1 * wide(a) * high(a)));
    let empty = |a: Area| !seen.ink.iter().any(|i| holds(a, middle(*i))) && !seen.ticks.iter().any(|t| holds(a, middle(t.1))) && !crossed(a);

    let tick = |a: &Area| (4.5..22.0).contains(&wide(*a)) && (4.5..22.0).contains(&high(*a)) && (0.7..1.45).contains(&(wide(*a) / high(*a)));
    combs(&cells, &empty, |area, count| add(&mut out, area, Kind::Text, CELLS, count, true));
    for c in cells.iter().filter(|c| tick(c) && empty(**c)) {
        if beside(&seen, *c) {
            add(&mut out, *c, Kind::Check, 0, 0, true);
        }
    }
    for (kind, a) in &seen.ticks {
        add(&mut out, *a, *kind, 0, 0, true);
    }
    for c in seen.circles.iter().filter(|c| empty(**c)) {
        if beside(&seen, *c) && seen.circles.iter().any(|o| o != c && ((o[0] - c[0]).abs() < 3.0 || (o[1] - c[1]).abs() < 3.0)) {
            add(&mut out, *c, Kind::Radio, 0, 0, true);
        }
    }
    // Dashes in a table say that there is nothing.
    for l in seen.leaders.iter().filter(|l| !l.text.starts_with(dash) || !cells.iter().any(|c| holds(*c, middle(l.a)))) {
        let top = l.y - 1.05 * l.size.max(9.0);
        add(&mut out, [l.a[0], top, l.a[2], l.y + 0.18 * l.size], Kind::Text, 0, 0, true);
    }
    write_on(&seen, &cells, page.size().0, |area| add(&mut out, area, Kind::Text, 0, 0, true));
    for (area, lines, sure) in in_cells(&seen, &cells, page.size()) {
        add(&mut out, area, Kind::Text, if lines { LINES } else { 0 }, 0, sure);
    }
    name(&seen, &cells, &mut out);
    in_rows(&mut out);
    group(&mut out);
    out
}

/// As a page is read: row by row, each from the left.
fn in_rows(all: &mut [Blank]) {
    all.sort_by(|a, b| a.area[3].total_cmp(&b.area[3]));
    let mut from = 0;
    while from < all.len() {
        let first = all[from].area;
        let same = |b: &Blank| b.area[3] - first[3] < 0.5 * high(first).min(high(b.area)).max(2.0);
        let to = from + 1 + all[from + 1..].iter().take_while(|b| same(b)).count();
        all[from..to].sort_by(|a, b| a.area[0].total_cmp(&b.area[0]));
        from = to;
    }
}

/// What a page says about a place at `area`: the words that ask for it.
#[must_use]
pub fn label_at(doc: &Doc, page: &Page, area: Area, kind: Kind) -> String {
    let layout = read(doc, page);
    let seen = Seen::of(doc, page, &layout);
    let mut one = [Blank { area, kind, flags: 0, longest: 0, label: String::new(), group: 0, sure: false }];
    name(&seen, &seen.cells(), &mut one);
    std::mem::take(&mut one[0].label)
}

/// Does the page itself have something at `a` to write on or in: a line under it, or a box round it?
#[must_use]
pub fn has_lines(doc: &Doc, page: &Page, a: Area) -> bool {
    let layout = read(doc, page);
    let seen = Seen::of(doc, page, &layout);
    let under = |l: &[f64; 3]| (-4.0..7.0).contains(&(l[2] - a[3])) && l[1].min(a[2]) - l[0].max(a[0]) > 0.6 * wide(a);
    let round = |c: &Area| shared(*c, a) > 0.8 * wide(a) * high(a) && high(*c) < 3.0 * high(a);
    seen.flat.iter().any(under)
        || seen.leaders.iter().any(|l| under(&[l.a[0], l.a[2], l.y]))
        || seen.cells().iter().any(round)
        || seen.circles.iter().any(round)
        || seen.ticks.iter().any(|t| shared(t.1, a) > 0.3 * wide(a) * high(a))
}

/// Whether these are the places of a form, and not the empty cells of some table or drawing.
#[must_use]
pub fn asks(found: &[Blank]) -> bool {
    let sure = found.iter().filter(|b| b.sure).count();
    sure > 0 && sure * 5 >= found.len()
}

/// Something is written right beside it.
fn beside(seen: &Seen, a: Area) -> bool {
    let y = middle(a).1;
    seen.runs.iter().any(|r| r.a[1] - 3.0 < y && r.a[3] + 3.0 > y && ((-1.0..3.0 * r.size).contains(&(r.a[0] - a[2])) || (-1.0..3.0 * r.size).contains(&(a[0] - r.a[2]))))
}

/// Rows of small boxes that touch: one for each letter.
fn combs(cells: &[Area], empty: &dyn Fn(Area) -> bool, mut found: impl FnMut(Area, u32)) {
    let mut small: Vec<Area> = cells.iter().copied().filter(|c| (7.0..32.0).contains(&wide(*c)) && (9.0..36.0).contains(&high(*c)) && high(*c) > 0.6 * wide(*c) && empty(*c)).collect();
    small.sort_by(|a, b| if (a[1] - b[1]).abs() < 1.5 { a[0].total_cmp(&b[0]) } else { a[1].total_cmp(&b[1]) });
    let mut i = 0;
    while i < small.len() {
        let mut end = i + 1;
        while end < small.len() && (small[end][1] - small[i][1]).abs() < 1.5 && (small[end][3] - small[i][3]).abs() < 1.5
            && (small[end][0] - small[end - 1][2]).abs() < 2.0 && (wide(small[end]) - wide(small[i])).abs() < 0.2 * wide(small[i])
        {
            end += 1;
        }
        let same = |c: &&Area| (c[0] - small[i][0]).abs() < 1.5 && (c[2] - small[i][2]).abs() < 1.5;
        let paper = end - i >= 4 && cells.iter().filter(same).count() >= 4; // squared, to write on anywhere
        let stacked = cells.iter().any(|c| (c[0] - small[i][0]).abs() < 1.5 && ((c[1] - small[i][3]).abs() < 1.5 || (c[3] - small[i][1]).abs() < 1.5));
        if !paper && end - i >= if stacked { 6 } else { 2 } {
            found([small[i][0], small[i][1], small[end - 1][2], small[i][3]], u32::try_from(end - i).unwrap_or(0));
        }
        i = end;
    }
}

/// Lines to write on: words ask for them, before, after or under them, and nothing stands on them.
fn write_on(seen: &Seen, cells: &[Area], across: f64, mut found: impl FnMut(Area)) {
    let edge = |l: &[f64; 3]| cells.iter().any(|c| ((c[1] - l[2]).abs() < 1.6 || (c[3] - l[2]).abs() < 1.6) && c[0] < l[1] && c[2] > l[0]);
    let free: Vec<[f64; 3]> = seen.flat.iter().filter(|l| l[1] - l[0] >= 22.0 && !edge(l)).copied().collect();
    let stacked = |l: &[f64; 3]| free.iter().any(|o| (12.0..42.0).contains(&(o[2] - l[2]).abs()) && (o[0] - l[0]).abs() < 4.0 && (o[1] - l[1]).abs() < 4.0);
    let mut asked: Vec<[f64; 3]> = Vec::new();
    let mut maybe: Vec<([f64; 3], Area)> = Vec::new();
    for l in &free {
        let near = |r: &&Run| r.a[2] > l[0] + 1.0 && r.a[0] < l[1] - 1.0 && r.y > l[2] - 0.75 * r.size.max(10.0) && r.y < l[2] + 0.15 * r.size;
        let mut from = l[0];
        let mut stands = false;
        for r in seen.runs.iter().filter(near) {
            // The words that ask can stand on the start of the line.
            if r.a[0] < l[0] + 12.0 && r.a[2] < l[0] + 0.6 * (l[1] - l[0]) && (r.a[0] < l[0] - 3.0 || r.text.trim_end().ends_with([':', '：'])) {
                from = from.max(r.a[2] + 2.0);
            } else {
                stands = true;
            }
        }
        if stands || l[1] - from < 18.0 {
            continue;
        }
        let before = seen.runs.iter().filter(|r| r.text.chars().any(char::is_alphanumeric) && (r.y - l[2]).abs() < 0.6 * r.size && r.a[2] <= from + 3.0 && from - r.a[2] < 3.5 * r.size).max_by(|a, b| a.a[2].total_cmp(&b.a[2]));
        let after = seen.runs.iter().any(|r| (r.y - l[2]).abs() < 0.6 * r.size && (-1.0..2.0 * r.size).contains(&(r.a[0] - l[1])));
        let under = l[1] - l[0] < 0.6 * across && seen.runs.iter().any(|r| {
            let gap = r.a[1] - l[2];
            // Words that go on in the next line are a footnote, or what a picture shows.
            let more = seen.runs.iter().any(|o| (o.a[0] - r.a[0]).abs() < 3.0 && (0.7..1.7).contains(&((o.y - r.y) / r.size)));
            !more && r.text.chars().filter(|c| c.is_alphabetic()).count() > 1 &&
            (-1.5..0.9 * r.size).contains(&gap) && r.a[0] > l[0] - 4.0 && r.a[2] < l[1] + 4.0 && wide(r.a) < 0.75 * (l[1] - l[0]) + 4.0 && r.text.chars().count() < 60
        });
        // As much room as there is up to the words above.
        let above = seen.runs.iter().filter(|r| r.a[3] < l[2] && r.a[2] > from && r.a[0] < l[1]).map(|r| r.a[3] - 0.1 * r.size)
            .chain(free.iter().filter(|o| o[2] < l[2] - 3.0 && o[1] > from && o[0] < l[1]).map(|o| o[2]))
            .fold(f64::MIN, f64::max);
        let area = [from, (l[2] - 16.0).max(above + 0.5).min(l[2] - 9.0), l[1], l[2]];
        if before.is_some() || after || under {
            asked.push(*l);
            found(area);
        } else if stacked(l) {
            maybe.push((*l, area));
        }
    }
    // Lines under one that is asked for go on from it.
    maybe.sort_by(|a, b| a.0[2].total_cmp(&b.0[2]));
    let lone = maybe.len() >= 3;
    for (l, area) in maybe {
        if lone || asked.iter().any(|o| (l[2] - o[2]) > 0.0 && l[2] - o[2] < 42.0 && (o[1] - l[1]).abs() < 6.0) {
            asked.push(l);
            found(area);
        }
    }
}

/// Boxes and cells with room to write in, and whether that is more than one line.
/// The third says that it surely waits: its whole column does.
fn in_cells(seen: &Seen, cells: &[Area], whole: (f64, f64)) -> Vec<(Area, bool, bool)> {
    struct Cell {
        area: Area,
        runs: Vec<usize>,
        full: bool,
    }
    let mut all: Vec<Cell> = Vec::new();
    for c in cells {
        if wide(*c) < 14.0 || high(*c) < 9.0 || high(*c) > 0.6 * whole.1 {
            continue;
        }
        let inner = cells.iter().any(|o| o != c && holds(*c, middle(*o)) && wide(*o) * high(*o) < 0.95 * wide(*c) * high(*c));
        if inner {
            continue;
        }
        let runs: Vec<usize> = (0..seen.runs.len()).filter(|&i| holds(*c, middle(seen.runs[i].a))).collect();
        let full = seen.ticks.iter().any(|t| holds(*c, middle(t.1))) || seen.leaders.iter().any(|t| holds(*c, middle(t.a)))
            || seen.circles.iter().any(|t| holds(*c, middle(*t)))
            || seen.flat.iter().any(|l| l[1] - l[0] > 14.0 && l[2] > c[1] + 3.0 && l[2] < c[3] - 3.0 && l[0] > c[0] - 2.0 && l[1] < c[2] + 2.0)
            || seen.slanted.iter().any(|s| shared(*s, *c) > 0.0 && wide(*s) * high(*s) > 0.1 * wide(*c) * high(*c).min(30.0))
            || (runs.is_empty() && seen.ink.iter().any(|i| holds(*c, middle(*i))));
        all.push(Cell { area: *c, runs, full });
    }
    // Where some empty cells are shaded and most are not, the shaded ones are not for writing.
    let shaded = |c: &Cell| seen.soft.iter().any(|s| shared(*s, c.area) > 0.8 * wide(c.area) * high(c.area) && wide(*s) * high(*s) < 0.4 * whole.0 * whole.1);
    let bare = |c: &Cell| c.runs.is_empty() && !c.full;
    let (dim, plain) = all.iter().filter(|c| bare(c)).fold((0, 0), |s, c| if shaded(c) { (s.0 + 1, s.1) } else { (s.0, s.1 + 1) });
    if dim > 0 && plain >= 3 * dim {
        let mut keep: Vec<bool> = all.iter().map(|c| !(bare(c) && shaded(c))).collect();
        for (c, keep) in all.iter_mut().zip(keep.drain(..)) {
            c.full |= !keep;
        }
    }
    let bare = |c: &Cell| c.runs.is_empty() && !c.full;
    let mut out = Vec::new();
    for (i, c) in all.iter().enumerate() {
        if c.full {
            continue;
        }
        let a = c.area;
        let inset = [a[0] + 1.0, a[1] + 1.0, a[2] - 1.0, a[3] - 1.0];
        let row = |o: &&Cell| o.area[3].min(a[3]) - o.area[1].max(a[1]) > 0.6 * high(a).min(high(o.area));
        let column = |o: &&Cell| o.area[2].min(a[2]) - o.area[0].max(a[0]) > 0.6 * wide(a).min(wide(o.area));
        if c.runs.is_empty() {
            // In a table of figures a cell can be empty and wait for nothing: there most are full.
            let others = |f: &dyn Fn(&&Cell) -> bool| {
                let (n, empty) = all.iter().enumerate().filter(|(j, o)| *j != i && f(o)).fold((0, 0), |s, (_, o)| (s.0 + 1, s.1 + usize::from(bare(o))));
                (n, empty)
            };
            let (rows, row_bare) = others(&row);
            let (columns, column_bare) = others(&column);
            let kept = (rows > 3 || columns > 3) && row_bare * 3 < rows && column_bare * 3 < columns;
            let words = (rows > row_bare || columns > column_bare) || seen.runs.iter().any(|r| shared([a[0] - 220.0, a[1] - 26.0, a[2] + 60.0, a[3] + 16.0], r.a) > 0.0);
            // The column that numbers the rows.
            let first = !all.iter().any(|o| row(&o) && o.area[2] < a[0] + 3.0);
            let numbers = first && wide(a) < 48.0 && columns > column_bare
                && all.iter().filter(column).filter(|o| (wide(o.area) - wide(a)).abs() < 4.0).flat_map(|o| &o.runs).all(|&i| seen.runs[i].text.chars().count() <= 5);
            let waits = columns > 0 && column_bare * 10 >= columns * 7 && all.iter().any(|o| row(&o) && !o.runs.is_empty());
            // An empty row between two others only keeps them apart.
            let gap = rows == 0 && high(a) < 20.0
                && [a[1] - 2.0, a[3] + 2.0].iter().all(|y| all.iter().any(|o| holds(o.area, (middle(a).0, *y)) && !bare(o)));
            if !kept && !numbers && !gap && words {
                out.push((inset, high(a) > 34.0, waits));
            }
            continue;
        }
        if all.iter().any(|o| row(&o) && bare(o)) {
            continue; // the empty ones beside it are for writing
        }
        if all.iter().any(|o| (o.area[1] - a[3]).abs() < 3.0 && column(&o) && (bare(o) || wide(o.area) < 0.8 * wide(a))) {
            continue; // it heads the ones below it
        }
        let runs = c.runs.iter().map(|&i| &seen.runs[i]);
        // A row is as high as its longest cell needs.
        let low = all.iter().filter(|o| (o.area[1] - a[1]).abs() < 2.0 && (o.area[3] - a[3]).abs() < 2.0).flat_map(|o| &o.runs).map(|&i| seen.runs[i].a[3]).fold(f64::MIN, f64::max);
        let bottom = runs.clone().map(|r| r.a[3]).fold(f64::MIN, f64::max);
        let right = runs.clone().map(|r| r.a[2]).fold(f64::MIN, f64::max);
        let left = runs.clone().map(|r| r.a[0]).fold(f64::MAX, f64::min);
        let top = runs.clone().map(|r| r.a[1]).fold(f64::MAX, f64::min);
        let long: usize = runs.clone().map(|r| r.text.chars().count()).sum();
        let asks = runs.clone().any(|r| r.text.trim_end().ends_with([':', '?', '：']));
        let size = runs.map(|r| r.size).fold(0.0, f64::max);
        if low - bottom < 0.6 * size && a[3] - bottom >= 11.0 && top - a[1] < 0.6 * size + 3.0 && a[3] - bottom > 1.4 * (top - a[1]) + 6.0 && left - a[0] < 0.25 * wide(a) + 8.0 && long < 160 {
            out.push(([inset[0], bottom + 0.5, inset[2], inset[3]], a[3] - bottom > 34.0, false));
        } else if asks && a[2] - right >= 40.0 && a[2] - right > 0.3 * wide(a) && left - a[0] < 12.0 && high(a) < 48.0 {
            out.push(([right + 2.0, inset[1], inset[2], inset[3]], false, false));
        }
    }
    out
}

/// Gives every place the words that ask for it.
fn name(seen: &Seen, cells: &[Area], out: &mut [Blank]) {
    let areas: Vec<Area> = out.iter().map(|b| b.area).collect();
    // Nothing but cells of one column from `head` down to `a`.
    let above = |a: Area, head: Area| {
        let column = |c: &&Area| (c[0] - a[0]).abs() < 4.0 && (c[2] - a[2]).abs() < 4.0;
        let mut top = a[1];
        for _ in 0..60 {
            let Some(next) = cells.iter().filter(column).find(|c| (c[3] - top).abs() < 5.0 && c[1] < top - 5.0) else { return false };
            if holds(*next, middle(head)) {
                return true;
            }
            top = next[1];
        }
        false
    };
    for (i, b) in out.iter_mut().enumerate() {
        let a = b.area;
        let mid = middle(a).1;
        let tick = matches!(b.kind, Kind::Check | Kind::Radio);
        let mut best: Option<(f64, &Run)> = None;
        let closed = cells.iter().any(|c| shared(*c, a) > 0.9 * wide(a) * high(a));
        for r in &seen.runs {
            if !r.text.chars().any(char::is_alphanumeric) {
                continue;
            }
            let level = r.a[1] < mid + 0.35 * high(a).min(24.0) && r.a[3] > mid - 0.35 * high(a).min(24.0);
            let over = r.a[2] > a[0] && r.a[0] < a[2];
            let cost = if tick && level && r.a[0] >= a[2] - 2.0 {
                r.a[0] - a[2]
            } else if level && r.a[2] <= a[0] + 3.0 {
                let between = areas.iter().enumerate().any(|(j, o)| j != i && o[0] > r.a[2] - 3.0 && o[2] < a[0] + 3.0 && o[1] < mid && o[3] > mid);
                (a[0] - r.a[2]).max(0.0) * 0.5 + if between { 60.0 } else { 0.0 } + if tick { 30.0 } else { 0.0 }
            } else if closed && over && r.a[3] < a[1] - 24.0 && r.a[3] > a[1] - 500.0 && above(a, r.a) {
                // The head of its column.
                40.0 + (a[1] - r.a[3]) * 0.05
            } else if over && r.a[3] <= a[1] + 0.4 * r.size {
                (a[1] - r.a[3]).max(0.0) * 1.6 + (r.a[0] - a[0]).abs() * 0.15 + 6.0
            } else if !closed && over && r.a[1] >= a[3] - 3.0 {
                (r.a[1] - a[3]).max(0.0) * 3.0 + 9.0
            } else {
                continue;
            };
            if cost < 90.0 && best.is_none_or(|(c, _)| cost < c) {
                best = Some((cost, r));
            }
        }
        b.sure |= best.is_some_and(|(_, r)| r.text.trim_end().ends_with([':', '：', '?']));
        b.label = best.map(|(_, r)| tidy(&r.text)).unwrap_or_default();
        if b.kind == Kind::Text && b.flags & CELLS == 0 && wide(a) > 50.0 && signs(&b.label) {
            b.kind = Kind::Signature;
            b.flags = 0;
        }
    }
}

/// Circles that stand in a row or right under each other answer one question.
fn group(out: &mut [Blank]) {
    let mut next = 0;
    for i in 0..out.len() {
        if out[i].kind != Kind::Radio {
            continue;
        }
        let a = out[i].area;
        let with = (0..i).rev().filter(|&j| out[j].kind == Kind::Radio).find(|&j| {
            let o = out[j].area;
            let row = (middle(o).1 - middle(a).1).abs() < 4.0 && a[0] - o[2] < 220.0;
            let column = (o[0] - a[0]).abs() < 4.0 && a[1] - o[3] < 2.2 * high(a);
            row || column
        });
        out[i].group = with.map_or_else(|| { next += 1; next }, |j| out[j].group);
    }
}
