//! Follows what a page draws, in two ways: first to see where everything stands, then to write it down again without
//! what a [`Plan`] takes out.

use super::line::Edge;
use super::shape::{self, Sub};
use crate::doc::{Doc, packed};
use crate::fonts::Font;
use crate::object::{Dict, Id, Obj, Parser, Token, write_real};
use crate::placed::{Matrix, times};
use crate::qpdf::Decode;
use std::collections::{BTreeSet, HashMap};
use std::rc::Rc;

pub(super) const SAME: Matrix = [1.0, 0.0, 0.0, 1.0, 0.0, 0.0];
/// Operators followed on one page: a hostile file can nest forms without end.
const MOST: usize = 5_000_000;

pub(super) fn inverse(m: Matrix) -> Option<Matrix> {
    let d = m[0] * m[3] - m[1] * m[2];
    if !d.is_finite() || d.abs() < 1e-12 {
        return None;
    }
    let (a, b, c, e) = (m[3] / d, -m[1] / d, -m[2] / d, m[0] / d);
    Some([a, b, c, e, -(m[4] * a + m[5] * c), -(m[4] * b + m[5] * e)])
}

pub(super) fn on(m: Matrix, (x, y): (f64, f64)) -> (f64, f64) {
    (m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5])
}

/// The box round a rectangle after `m`.
pub(super) fn boxed(m: Matrix, r: [f64; 4]) -> [f64; 4] {
    round([(r[0], r[1]), (r[2], r[1]), (r[0], r[3]), (r[2], r[3])].into_iter().map(|p| on(m, p)))
}

pub(super) fn round(points: impl Iterator<Item = (f64, f64)>) -> [f64; 4] {
    points.fold([f64::MAX, f64::MAX, f64::MIN, f64::MIN], |b, (x, y)| [b[0].min(x), b[1].min(y), b[2].max(x), b[3].max(y)])
}

pub(super) fn meet(a: [f64; 4], b: [f64; 4]) -> bool {
    a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3]
}

/// A letter where it stands, in the page's own space.
#[derive(Clone, Debug)]
pub(super) struct Glyph {
    pub font: usize,
    pub code: u32,
    /// Its em on the page.
    pub at: Matrix,
    /// How high it is to its em.
    pub tall: f64,
    /// Its own width in ems, without what the line adds.
    pub wide: f64,
    pub down: bool,
    /// It is drawn: not the unseen words over a scan.
    pub ink: bool,
    /// Later things on the page have higher ones.
    pub order: usize,
}

/// A picture on the page.
#[derive(Clone, Copy, Debug)]
pub(super) struct Shown {
    pub at: Matrix,
    pub order: usize,
}

/// What happens to a letter.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(super) enum Fate {
    #[default]
    Stay,
    Gone,
    /// Moved this far on the page, and as much narrower.
    Move { by: (f64, f64), narrow: f64 },
}

/// A line that was set again: what lay along it goes with its letters.
#[derive(Clone, Debug)]
pub(super) struct Shift {
    /// Along the line, and up from it; a unit long.
    pub along: (f64, f64),
    pub up: (f64, f64),
    /// From below the letters to above them, along `up`.
    pub band: (f64, f64),
    /// Places along the line before and after, in order.
    pub stops: Vec<(f64, f64)>,
}

impl Shift {
    pub fn inside(&self, (x, y): (f64, f64), slack: f64) -> bool {
        let (a, b) = (x * self.along.0 + y * self.along.1, x * self.up.0 + y * self.up.1);
        let (Some(first), Some(last)) = (self.stops.first(), self.stops.last()) else { return false };
        (self.band.0..=self.band.1).contains(&b) && a >= first.0 - slack && a <= last.0 + slack
    }

    pub fn high(&self) -> f64 {
        self.band.1 - self.band.0
    }

    /// Where a point that lay along the line goes.
    pub fn moved(&self, (x, y): (f64, f64)) -> (f64, f64) {
        let a = x * self.along.0 + y * self.along.1;
        let i = self.stops.partition_point(|s| s.0 < a).clamp(1, self.stops.len().max(2) - 1);
        let (Some(from), Some(to)) = (self.stops.get(i - 1), self.stops.get(i)) else { return (x, y) };
        let by = if a <= from.0 {
            from.1 - from.0
        } else if a >= to.0 {
            to.1 - to.0
        } else {
            from.1 + (a - from.0) / (to.0 - from.0) * (to.1 - from.1) - a
        };
        (x + self.along.0 * by, y + self.along.1 * by)
    }
}

/// What goes from a page, and what moves.
#[derive(Default)]
pub(super) struct Plan {
    /// By the letters' order on the page.
    pub fates: Vec<Fate>,
    pub shifts: Vec<Shift>,
    /// Where drawn shapes go, and small pictures.
    pub clear: Vec<[f64; 4]>,
    /// Where pictures are made black, by the pictures' order on the page.
    pub black: HashMap<usize, Vec<[f64; 4]>>,
}

/// Makes a picture black in these places of the page, on which the matrix puts its unit square: the new one. `None`: it
/// cannot be opened.
pub(super) type Blacken<'a> = dyn FnMut(&mut Doc, &Obj, &Dict, Matrix, &[[f64; 4]]) -> Option<Id> + 'a;

#[derive(Default)]
pub(super) struct Out {
    pub fonts: Vec<Rc<Font>>,
    pub font_ids: Vec<Option<Id>>,
    pub glyphs: Vec<Glyph>,
    pub pictures: Vec<Shown>,
    pub edges: Vec<Edge>,
    /// Tags of the page's structure that lost a letter.
    pub tags: BTreeSet<i64>,
    /// Objects a copy without the words stands in for.
    pub replaced: BTreeSet<Id>,
    /// Pictures changed, and those that had to go as a whole.
    pub blackened: usize,
    pub dropped: usize,
}

#[derive(Clone)]
struct State {
    at: Matrix,
    font: Option<usize>,
    size: f64,
    letter: f64,
    word: f64,
    across: f64,
    lead: f64,
    rise: f64,
    mode: i64,
    /// The letter and word spacing the new contents have set.
    sent: (f64, f64),
}

pub(super) struct Follow<'a, 'b> {
    pub doc: &'a mut Doc,
    pub out: Out,
    /// Without one, it only looks.
    pub plan: Option<&'a Plan>,
    pub blacken: &'a mut Blacken<'b>,
    known: HashMap<Id, usize>,
    forms: HashMap<Id, Rc<Vec<u8>>>,
    left: usize,
    order: usize,
    letters: usize,
    names: usize,
}

/// Contents written again: their operators, what they need, and whether anything went.
pub(super) struct Written {
    pub data: Vec<u8>,
    pub resources: Dict,
    pub changed: bool,
}

/// A part of the contents with a tag of its own.
struct Tagged {
    /// Where its opening stands in the new contents, and one without the words it says.
    from: usize,
    to: usize,
    silent: Option<Vec<u8>>,
    tag: Option<i64>,
    lost: bool,
}

fn put(out: &mut Vec<u8>, values: &[f64], op: &str) {
    for v in values {
        write_real(*v, out);
        out.push(b' ');
    }
    out.extend_from_slice(op.as_bytes());
    out.push(b'\n');
}

fn put_string(out: &mut Vec<u8>, bytes: &[u8]) {
    Obj::Str(bytes.to_vec()).write(out);
}

/// Words a tag can hold for programs that read aloud or copy.
pub(super) const SPOKEN: [&str; 4] = ["ActualText", "Alt", "E", "T"];

impl<'a, 'b> Follow<'a, 'b> {
    pub fn new(doc: &'a mut Doc, plan: Option<&'a Plan>, blacken: &'a mut Blacken<'b>) -> Self {
        Self {
            doc, out: Out::default(), plan, blacken, known: HashMap::new(), forms: HashMap::new(), left: MOST, order: 0, letters: 0, names: 0,
        }
    }

    pub fn page(&mut self, data: &[u8], resources: &Dict) -> Written {
        let state = State {
            at: SAME, font: None, size: 1.0, letter: 0.0, word: 0.0, across: 1.0, lead: 0.0, rise: 0.0, mode: 0, sent: (0.0, 0.0),
        };
        self.contents(data, resources, state, 0)
    }

    fn font(&mut self, resources: &Dict, name: &str) -> Option<usize> {
        let fonts = self.doc.dict_at(resources, "Font");
        let given = fonts.get(name)?;
        if let Some(known) = given.id().and_then(|id| self.known.get(&id)) {
            return Some(*known);
        }
        let font = Rc::new(Font::read(self.doc, self.doc.resolve(given).dict()?));
        self.out.fonts.push(font);
        self.out.font_ids.push(given.id());
        let index = self.out.fonts.len() - 1;
        if let Some(id) = given.id() {
            self.known.insert(id, index);
        }
        Some(index)
    }

    fn fate(&self, letter: usize) -> Fate {
        self.plan.and_then(|p| p.fates.get(letter)).copied().unwrap_or_default()
    }

    /// The parts of one showing of text. `dirty`: the new contents do not stand where the old ones do.
    fn show(&mut self, parts: &[Obj], now: &mut State, text: &mut Matrix, out: &mut Vec<u8>, dirty: &mut bool) -> bool {
        let Some(index) = now.font else { return false };
        let font = self.out.fonts[index].clone();
        let from = self.letters;
        self.order += 1;
        let start = *text;
        // Each letter: its bytes, its own matrix and its advance without the spacing of the line.
        let mut all: Vec<(Vec<u8>, Matrix, f64)> = Vec::new();
        for part in parts {
            if let Some(v) = part.number() {
                let by = -v / 1000.0 * now.size;
                let (x, y) = if font.down { (0.0, by) } else { (by * now.across, 0.0) };
                *text = times([1.0, 0.0, 0.0, 1.0, x, y], *text);
                continue;
            }
            let Some(bytes) = part.string() else { continue };
            let mut at = 0;
            for (code, long) in font.parts(bytes) {
                let wide = font.wide(code);
                let extra = now.letter + if font.spaces(code) { now.word } else { 0.0 };
                let (tx, ty) = if font.down { (0.0, extra - now.size) } else { ((wide * now.size + extra) * now.across, 0.0) };
                if self.plan.is_none() {
                    let em = times([now.size * now.across, 0.0, 0.0, now.size, 0.0, now.rise], times(*text, now.at));
                    self.out.glyphs.push(Glyph {
                        font: index, code, at: em, tall: font.em, wide, down: font.down, ink: now.mode != 3 && now.mode != 7, order: self.order,
                    });
                } else {
                    all.push((bytes[at..at + long].to_vec(), *text, wide * now.size * now.across));
                }
                at += long;
                self.letters += 1;
                *text = times([1.0, 0.0, 0.0, 1.0, tx, ty], *text);
            }
        }
        if self.plan.is_none() {
            return false;
        }
        if (from..self.letters).all(|i| self.fate(i) == Fate::Stay) {
            if now.sent != (now.letter, now.word) {
                put(out, &[now.letter], "Tc");
                put(out, &[now.word], "Tw");
                now.sent = (now.letter, now.word);
            }
            if *dirty {
                put(out, &start, "Tm");
                *dirty = false;
            }
            Obj::Array(parts.iter().filter(|p| p.number().is_some() || p.string().is_some()).cloned().collect()).write(out);
            out.extend_from_slice(b"TJ\n");
            return false;
        }
        *dirty = true;
        // The spacing of a line that lost words tells how long they were.
        if now.sent != (0.0, 0.0) {
            out.extend_from_slice(b"0 Tc\n0 Tw\n");
            now.sent = (0.0, 0.0);
        }
        let back = inverse([now.at[0], now.at[1], now.at[2], now.at[3], 0.0, 0.0]);
        let mut lost = false;
        // The run under way: where it began, how far it came, and its parts.
        let mut run: Option<(Matrix, f64)> = None;
        let mut parts: Vec<u8> = Vec::new();
        let close = |run: &mut Option<(Matrix, f64)>, parts: &mut Vec<u8>, out: &mut Vec<u8>| {
            if let Some((at, _)) = run.take() {
                put(out, &at, "Tm");
                out.push(b'[');
                out.append(parts);
                out.extend_from_slice(b"]TJ\n");
            }
        };
        for (i, (bytes, at, wide)) in all.into_iter().enumerate() {
            let at = match self.fate(from + i) {
                Fate::Gone => {
                    lost = true;
                    continue;
                }
                Fate::Stay => at,
                Fate::Move { by, narrow } => {
                    let Some(back) = back else { continue };
                    let by = on(back, by);
                    let mut at = times([narrow, 0.0, 0.0, 1.0, 0.0, 0.0], at);
                    at[4] += by.0;
                    at[5] += by.1;
                    at
                }
            };
            if let Some((begun, far)) = &mut run
                && !font.down
                && now.size * now.across != 0.0
                && (0..4).all(|k| (begun[k] - at[k]).abs() < 1e-9)
                && let Some(from) = inverse(*begun)
            {
                let (x, y) = on(from, (at[4], at[5]));
                if y.abs() < 1e-4 * now.size.abs().max(1e-3) {
                    let gap = (*far - x) / (now.size * now.across) * 1000.0;
                    if gap.abs() >= 0.05 {
                        #[allow(clippy::cast_possible_truncation)]
                        let gap = (gap * 10.0).round() / 10.0;
                        write_real(gap, &mut parts);
                        *far -= gap / 1000.0 * now.size * now.across;
                    }
                    put_string(&mut parts, &bytes);
                    *far += wide;
                    continue;
                }
            }
            close(&mut run, &mut parts, out);
            run = Some((at, wide));
            put_string(&mut parts, &bytes);
        }
        close(&mut run, &mut parts, out);
        lost
    }

    /// An opening tag without the words it says; `None` when it says none. And its number.
    fn silent(&self, held: &[Obj], resources: &Dict) -> (Option<Vec<u8>>, Option<i64>) {
        let [Obj::Name(tag), .., what] = held else { return (None, None) };
        let what = match what {
            Obj::Name(name) => self.doc.dict_at(&self.doc.dict_at(resources, "Properties"), &String::from_utf8_lossy(name)),
            Obj::Dict(d) => d.clone(),
            _ => return (None, None),
        };
        let number = self.doc.at(&what, "MCID").int();
        if !SPOKEN.iter().any(|k| what.has(k)) {
            return (None, number);
        }
        let mut out = Vec::new();
        Obj::Name(tag.clone()).write(&mut out);
        let left = number.map_or_else(Dict::new, |n| Dict::new().with("MCID", n));
        Obj::Dict(left).write(&mut out);
        out.extend_from_slice(b"BDC\n");
        (Some(out), number)
    }

    #[allow(clippy::too_many_lines)]
    fn contents(&mut self, data: &[u8], given: &Dict, mut now: State, depth: usize) -> Written {
        let writing = self.plan.is_some();
        let objects = self.doc.dict_at(given, "XObject");
        let mut new_objects = objects.clone();
        let mut new_states = self.doc.dict_at(given, "ExtGState");
        let mut out: Vec<u8> = Vec::with_capacity(if writing { data.len() + 256 } else { 0 });
        let mut changed = false;
        let mut parser = Parser::new(data);
        let mut held: Vec<Obj> = Vec::new();
        let mut kept: Vec<State> = Vec::new();
        let (mut text, mut line) = (SAME, SAME);
        // Whether the new contents have yet to be told where the text stands.
        let mut dirty = true;
        let mut tags: Vec<Tagged> = Vec::new();
        // The drawn shape under way: its parts, and whether it becomes a border for what comes after.
        let mut subs: Vec<Sub> = Vec::new();
        let mut clip: Option<&'static str> = None;
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    held.push(v);
                    continue;
                }
                Token::Op(op) => op,
            };
            if self.left == 0 {
                break;
            }
            self.left -= 1;
            let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
            let mut same = true;
            match (op.as_slice(), n.as_slice()) {
                (b"q", _) if kept.len() < 512 => kept.push(now.clone()),
                (b"Q", _) => {
                    if let Some(before) = kept.pop() {
                        now = before;
                    } else {
                        same = false;
                    }
                }
                (b"cm", _) => {
                    if let Ok(m) = Matrix::try_from(n) {
                        now.at = times(m, now.at);
                    }
                }
                (b"BT", _) => {
                    (text, line) = (SAME, SAME);
                    dirty = false;
                }
                (b"Tf", [.., size]) => {
                    now.size = *size;
                    if let Some(name) = held.first().and_then(Obj::name) {
                        now.font = self.font(given, &String::from_utf8_lossy(name));
                    }
                }
                (b"gs", _) => {
                    let states = self.doc.dict_at(given, "ExtGState");
                    let state = held.first().and_then(Obj::name).map(|n| self.doc.dict_at(&states, &String::from_utf8_lossy(n)));
                    if let Some([Obj::Ref(font), size]) = state.as_ref().map(|s| self.doc.at(s, "Font")).as_ref().and_then(Obj::array) {
                        let own = Dict::new().with("Font", Dict::new().with("F", Obj::Ref(*font)));
                        now.font = self.font(&own, "F");
                        now.size = size.number().unwrap_or(now.size);
                    }
                    // What shows through can be cut out by a form of its own, words and all.
                    let mask = state.as_ref().map(|s| self.doc.dict_at(s, "SMask")).unwrap_or_default();
                    if let (Some(id), Some(mut state)) = (mask.get("G").and_then(Obj::id), state) {
                        let dict = self.doc.get(id).dict().cloned().unwrap_or_default();
                        if let Some(new) = self.form(id, &dict, &now, given, depth + 1) {
                            state.set("SMask", mask.with("G", Obj::Ref(new)));
                            let name = self.name(&states);
                            new_states.set(&name, state);
                            Obj::Name(name.into_bytes()).write(&mut out);
                            out.extend_from_slice(b" gs\n");
                            (changed, same) = (true, false);
                        }
                    }
                }
                (b"Tc", [v]) => (now.letter, same) = (*v, false),
                (b"Tw", [v]) => (now.word, same) = (*v, false),
                (b"Tz", [v]) => now.across = v / 100.0,
                (b"TL", [v]) => (now.lead, same) = (*v, false),
                (b"Ts", [v]) => now.rise = *v,
                #[allow(clippy::cast_possible_truncation)]
                (b"Tr", [v]) => now.mode = *v as i64,
                (b"Tm", _) => {
                    if let Ok(m) = Matrix::try_from(n) {
                        (text, line) = (m, m);
                    }
                    (dirty, same) = (true, false);
                }
                (b"Td" | b"TD", [x, y]) => {
                    if op == b"TD" {
                        now.lead = -y;
                    }
                    line = times([1.0, 0.0, 0.0, 1.0, *x, *y], line);
                    text = line;
                    (dirty, same) = (true, false);
                }
                (b"T*", _) => {
                    line = times([1.0, 0.0, 0.0, 1.0, 0.0, -now.lead], line);
                    text = line;
                    (dirty, same) = (true, false);
                }
                (b"Tj" | b"'" | b"\"" | b"TJ", _) => {
                    if op == b"'" || op == b"\"" {
                        if let [word, letter, ..] = n.as_slice() {
                            (now.word, now.letter) = (*word, *letter);
                        }
                        line = times([1.0, 0.0, 0.0, 1.0, 0.0, -now.lead], line);
                        text = line;
                        dirty = true;
                    }
                    let parts: Vec<Obj> = match held.pop() {
                        Some(Obj::Array(all)) => all,
                        Some(one) => vec![one],
                        None => Vec::new(),
                    };
                    let before = self.letters;
                    if self.show(&parts, &mut now, &mut text, &mut out, &mut dirty) {
                        for tag in &mut tags {
                            tag.lost = true;
                        }
                    }
                    changed |= writing && (before..self.letters).any(|i| self.fate(i) != Fate::Stay);
                    same = false;
                }
                (b"BMC" | b"BDC", _) => {
                    let (silent, tag) = if op == b"BDC" && writing { self.silent(&held, given) } else { (None, None) };
                    tags.push(Tagged { from: out.len(), to: 0, silent, tag, lost: false });
                }
                (b"EMC", _) => {
                    if let Some(tag) = tags.pop()
                        && tag.lost
                    {
                        self.out.tags.extend(tag.tag.filter(|_| depth == 0));
                        if let Some(silent) = tag.silent {
                            out.splice(tag.from..tag.to, silent);
                        }
                    }
                }
                (b"m" | b"l" | b"c" | b"v" | b"y" | b"h" | b"re", _) => {
                    shape::take(&mut subs, &op, &n);
                    same = false;
                }
                (b"W" | b"W*", _) => (clip, same) = (Some(if op == b"W" { "W" } else { "W*" }), false),
                (b"S" | b"s" | b"f" | b"F" | b"f*" | b"B" | b"B*" | b"b" | b"b*" | b"n", _) => {
                    self.order += 1;
                    if let Some(plan) = self.plan {
                        changed |= shape::rewrite(&mut subs, now.at, plan);
                        if subs.is_empty() {
                            if clip.is_some() {
                                // Nothing is left to see through it.
                                out.extend_from_slice(b"0 0 0 0 re\n");
                            }
                        } else {
                            shape::write(&subs, &mut out);
                        }
                        if let Some(clip) = clip {
                            out.extend_from_slice(clip.as_bytes());
                            out.push(b'\n');
                        }
                        out.extend_from_slice(if subs.is_empty() { b"n" } else { &op });
                        out.push(b'\n');
                    } else if op != b"n" {
                        shape::edges(&subs, now.at, &mut self.out.edges);
                    }
                    subs.clear();
                    clip = None;
                    same = false;
                }
                (b"sh", _) => self.order += 1,
                (b"Do", _) => {
                    let name = held.last().and_then(Obj::name).map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
                    let object = objects.get(&name).cloned().unwrap_or(Obj::Null);
                    let dict = self.doc.resolve(&object).dict().cloned().unwrap_or_default();
                    if dict.is("Subtype", "Image") {
                        if let Some(new) = self.picture(&object, &dict, given, now.at) {
                            (changed, same) = (true, false);
                            if let Some(id) = new {
                                let name = self.name(&objects);
                                new_objects.set(&name, Obj::Ref(id));
                                Obj::Name(name.into_bytes()).write(&mut out);
                                out.extend_from_slice(b" Do\n");
                            }
                        }
                    } else if dict.is("Subtype", "Form")
                        && let Some(id) = object.id()
                    {
                        if writing && now.sent != (now.letter, now.word) {
                            put(&mut out, &[now.letter], "Tc");
                            put(&mut out, &[now.word], "Tw");
                            now.sent = (now.letter, now.word);
                        }
                        if let Some(new) = self.form(id, &dict, &now, given, depth + 1) {
                            let name = self.name(&objects);
                            new_objects.set(&name, Obj::Ref(new));
                            Obj::Name(name.into_bytes()).write(&mut out);
                            out.extend_from_slice(b" Do\n");
                            (changed, same) = (true, false);
                            for tag in &mut tags {
                                tag.lost = true;
                            }
                        }
                    }
                }
                (b"BI", _) => {}
                (b"ID", _) => {
                    // A picture inside the contents: over its bytes to the end mark.
                    let from = parser.at() + 1;
                    let end = data.get(from..).and_then(|rest| {
                        rest.windows(4).position(|w| w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric())
                    });
                    let end = end.map_or_else(|| data.len().saturating_sub(3).max(from.min(data.len())), |e| from + e);
                    parser.seek((end + 3).min(data.len()));
                    let bytes = data.get(from..end).unwrap_or_default();
                    let dict = inline(&held);
                    let object = Obj::Stream(crate::object::Stream { dict: dict.clone(), data: Some(std::sync::Arc::new(bytes.to_vec())) });
                    same = false;
                    if let Some(new) = self.picture(&object, &dict, given, now.at) {
                        changed = true;
                        if let Some(id) = new {
                            let name = self.name(&objects);
                            new_objects.set(&name, Obj::Ref(id));
                            Obj::Name(name.into_bytes()).write(&mut out);
                            out.extend_from_slice(b" Do\n");
                        }
                    } else if writing {
                        out.extend_from_slice(b"BI ");
                        for v in &held {
                            v.write(&mut out);
                            out.push(b' ');
                        }
                        out.extend_from_slice(b"ID ");
                        out.extend_from_slice(bytes);
                        out.extend_from_slice(b"\nEI\n");
                    }
                }
                _ => {}
            }
            if writing && same && op != b"BI" {
                for v in &held {
                    v.write(&mut out);
                    out.push(b' ');
                }
                out.extend_from_slice(&op);
                out.push(b'\n');
                if let (b"BDC", Some(tag)) = (op.as_slice(), tags.last_mut()) {
                    tag.to = out.len();
                }
            }
            held.clear();
        }
        for _ in kept {
            out.extend_from_slice(b"Q\n");
        }
        let mut resources = given.clone();
        if changed {
            resources.set("XObject", new_objects);
            resources.set("ExtGState", new_states);
        }
        Written { data: out, resources, changed }
    }

    fn name(&mut self, taken: &Dict) -> String {
        loop {
            self.names += 1;
            let name = format!("Ah{}", self.names);
            if !taken.has(&name) {
                return name;
            }
        }
    }

    /// `None`: it stays. `Some(None)`: it goes. Else the one to draw in its place.
    fn picture(&mut self, object: &Obj, dict: &Dict, resources: &Dict, at: Matrix) -> Option<Option<Id>> {
        self.order += 1;
        let index = self.out.pictures.len();
        self.out.pictures.push(Shown { at, order: self.order });
        let plan = self.plan?;
        let area = boxed(at, [0.0, 0.0, 1.0, 1.0]);
        if plan.clear.iter().any(|c| shape::covers(*c, area)) {
            self.out.replaced.extend(object.id());
            return Some(None);
        }
        let black = plan.black.get(&index)?;
        let places: Vec<[f64; 4]> = black.iter().copied().filter(|b| meet(*b, area)).collect();
        if places.is_empty() {
            return None;
        }
        // A picture inside the contents can name a colour space of the page.
        let mut dict = dict.clone();
        if let Some(Obj::Name(name)) = dict.get("ColorSpace").cloned()
            && let Some(space) = self.doc.dict_at(resources, "ColorSpace").get(&String::from_utf8_lossy(&name))
        {
            dict.set("ColorSpace", space.clone());
        }
        self.out.replaced.extend(object.id());
        let new = (self.blacken)(self.doc, object, &dict, at, &places);
        if new.is_some() { self.out.blackened += 1 } else { self.out.dropped += 1 }
        Some(new)
    }

    fn form(&mut self, id: Id, dict: &Dict, now: &State, above: &Dict, depth: usize) -> Option<Id> {
        if depth > 12 {
            return None;
        }
        let own = Matrix::try_from(self.doc.numbers_at(dict, "Matrix")).unwrap_or(SAME);
        let resources = if dict.has("Resources") { self.doc.dict_at(dict, "Resources") } else { above.clone() };
        if !self.forms.contains_key(&id) {
            let data = self.doc.data(id, Decode::General).unwrap_or_default();
            self.forms.insert(id, Rc::new(data));
        }
        let data = self.forms[&id].clone();
        let written = self.contents(&data, &resources, State { at: times(own, now.at), ..now.clone() }, depth);
        if !written.changed {
            return None;
        }
        self.out.replaced.insert(id);
        let mut dict = dict.clone();
        for key in ["Filter", "DecodeParms", "Length", "PieceInfo", "Metadata", "LastModified", "StructParents", "StructParent"] {
            dict.remove(key);
        }
        dict.set("Resources", written.resources);
        Some(self.doc.add(packed(dict, written.data)))
    }
}

/// The long names of what a picture inside the contents says of itself.
fn inline(held: &[Obj]) -> Dict {
    let long = |v: &[u8]| -> Vec<u8> {
        match v {
            b"BPC" => b"BitsPerComponent".to_vec(),
            b"CS" => b"ColorSpace".to_vec(),
            b"D" => b"Decode".to_vec(),
            b"DP" => b"DecodeParms".to_vec(),
            b"F" => b"Filter".to_vec(),
            b"H" => b"Height".to_vec(),
            b"IM" => b"ImageMask".to_vec(),
            b"I" => b"Interpolate".to_vec(),
            b"W" => b"Width".to_vec(),
            other => other.to_vec(),
        }
    };
    let value = |v: &[u8]| -> Vec<u8> {
        match v {
            b"G" => b"DeviceGray".to_vec(),
            b"RGB" => b"DeviceRGB".to_vec(),
            b"CMYK" => b"DeviceCMYK".to_vec(),
            b"I" => b"Indexed".to_vec(),
            b"AHx" => b"ASCIIHexDecode".to_vec(),
            b"A85" => b"ASCII85Decode".to_vec(),
            b"LZW" => b"LZWDecode".to_vec(),
            b"Fl" => b"FlateDecode".to_vec(),
            b"RL" => b"RunLengthDecode".to_vec(),
            b"CCF" => b"CCITTFaxDecode".to_vec(),
            b"DCT" => b"DCTDecode".to_vec(),
            other => other.to_vec(),
        }
    };
    let mut out = Dict::new().with("Type", "XObject").with("Subtype", "Image");
    for pair in held.chunks_exact(2) {
        let Some(key) = pair[0].name() else { continue };
        let key = String::from_utf8_lossy(&long(key)).into_owned();
        let v = match &pair[1] {
            Obj::Name(n) if key == "ColorSpace" || key == "Filter" => Obj::Name(value(n)),
            Obj::Array(all) if key == "ColorSpace" || key == "Filter" => {
                Obj::Array(all.iter().map(|v| v.name().map_or_else(|| v.clone(), |n| Obj::Name(value(n)))).collect())
            }
            other => other.clone(),
        };
        out.set(&key, v);
    }
    out
}
