//! Puts changes into a page's contents: only the operators that must change do, each in its own place, so that the
//! order, the clips and the marks of the document's structure stay as they were.

use crate::doc::{Doc, packed};
use crate::edit::trace::{Area, Glyph, Show, Trace, at, back, boxed, common, joined};
use crate::fonts::Font;
use crate::object::{Dict, Id, Obj, Parser, Token};
use crate::placed::{Matrix, times};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::ops::Range;
use std::rc::Rc;

/// A letter to draw: where its square of one em goes, and how far its font moves on, in ems.
#[derive(Clone, Debug)]
pub struct Put {
    pub code: u32,
    pub m: Matrix,
    pub wide: f64,
}

/// A font to draw with.
#[derive(Clone)]
pub enum Pen {
    /// One the page has, by its place in [`Trace::fonts`].
    Page(usize),
    /// Another object of the document.
    Object(Obj, Rc<Font>),
}

/// New letters, drawn where the operator `show` draws and inked like its own, but for a colour of their own.
pub struct Set {
    pub show: usize,
    pub pen: Pen,
    pub puts: Vec<Put>,
    pub rgb: Option<u32>,
    /// A pen around the letters makes them bold, or none does; not said when it is as the operator has it.
    pub thick: Option<f64>,
    /// What they say, when their codes don't tell it one by one.
    pub says: Option<String>,
}

/// A line or box behind or under words, in the place and colour of the shape it was.
pub struct Bars {
    pub shape: usize,
    pub areas: Vec<Area>,
}

/// Space put into a page: what is past a line across `turn` goes `by` further, between `from` and `to` along it.
#[derive(Clone, Copy, Debug)]
pub struct Gap {
    pub turn: (f64, f64),
    pub from: f64,
    pub to: f64,
    pub past: f64,
    pub by: f64,
}

/// A picture with a new place: the matrix from a square of one to the page, and the object that is drawn there now.
pub struct Laid {
    pub index: usize,
    pub to: Matrix,
    pub id: Option<Id>,
}

#[derive(Default)]
pub struct Changes {
    pub moved: HashMap<usize, (f64, f64)>,
    pub gone: HashSet<usize>,
    pub sets: Vec<Set>,
    /// Shapes whose points go with a gap.
    pub stretched: Vec<(usize, Gap)>,
    pub bars: Vec<Bars>,
    /// Pictures with a matrix that goes after their own; none takes them out.
    pub pictures: Vec<(usize, Option<Matrix>)>,
    /// Pictures that go elsewhere, or have another one in their place.
    pub laid: Vec<Laid>,
    /// Pictures that come on top of the page: the object and the matrix from a square of one.
    pub added: Vec<(Id, Matrix)>,
    /// New lines under words: the operator whose text they go behind, the box, the colour.
    pub lines: Vec<(usize, Area, u32)>,
}

impl Changes {
    /// The part of the page they show in, as far as things stood there before or stand there now.
    pub(crate) fn reach(&self, t: &Trace) -> Area {
        let mut out = [f64::MAX, f64::MAX, f64::MIN, f64::MIN];
        let mut add = |a: Area| out = joined(out, a);
        let glyph = |g: &Glyph| {
            let (x, y, em) = (g.m[4], g.m[5], g.size());
            [x - 0.5 * em, y - 0.5 * em, x + g.wide.abs().max(em), y + em]
        };
        let shift = |a: Area, (x, y): (f64, f64)| [a[0] + x, a[1] + y, a[2] + x, a[3] + y];
        for (g, by) in &self.moved {
            let was = glyph(&t.glyphs[*g]);
            add(joined(was, shift(was, *by)));
        }
        self.gone.iter().for_each(|g| add(glyph(&t.glyphs[*g])));
        for (shape, gap) in &self.stretched {
            let was = t.shapes[*shape].area;
            add(joined(was, shift(was, (0.0, -gap.by))));
        }
        for bars in &self.bars {
            add(t.shapes[bars.shape].area);
            bars.areas.iter().for_each(|a| add(*a));
        }
        for (i, m) in &self.pictures {
            let was = t.drawn[*i].area;
            add(m.map_or(was, |m| joined(was, boxed(m, was))));
        }
        self.lines.iter().for_each(|(_, a, _)| add(*a));
        out
    }
}

/// Numbers in page contents, with the digits that small ones need.
fn number(v: f64, out: &mut Vec<u8>) {
    let v = if v.is_finite() { v } else { 0.0 };
    let digits = if v.abs() >= 100.0 { 3 } else if v.abs() >= 1.0 { 5 } else { 8 };
    let text = format!("{v:.digits$}");
    let short = if text.contains('.') { text.trim_end_matches('0').trim_end_matches('.') } else { &text };
    out.extend_from_slice(if short.is_empty() || short == "-0" { b"0" } else { short.as_bytes() });
    out.push(b' ');
}

fn matrix(m: Matrix, op: &str, out: &mut Vec<u8>) {
    m.iter().for_each(|v| number(*v, out));
    out.extend_from_slice(op.as_bytes());
    out.push(b' ');
}

/// How much larger things get.
fn scale(m: Matrix) -> f64 {
    (m[0] * m[3] - m[1] * m[2]).abs().sqrt()
}

/// Puts a pen `around` points wide around the letters that follow, or none.
fn thicken(around: f64, rgb: u32, at: Matrix, out: &mut Vec<u8>) {
    if around > 0.0 && scale(at) > 0.0 {
        out.extend_from_slice(b"2 Tr ");
        color(rgb, "RG", out);
        number(around / scale(at), out);
        out.extend_from_slice(b"w ");
    } else {
        out.extend_from_slice(b"0 Tr ");
    }
}

fn number_of(mode: i64, out: &mut Vec<u8>) {
    out.extend_from_slice(mode.to_string().as_bytes());
    out.extend_from_slice(b" Tr ");
}

fn color(rgb: u32, op: &str, out: &mut Vec<u8>) {
    for shift in [16, 8, 0] {
        number(f64::from(rgb >> shift & 0xff) / 255.0, out);
    }
    out.extend_from_slice(op.as_bytes());
    out.push(b' ');
}

/// What is to happen to one scope's bytes.
#[derive(Default)]
struct Patch {
    /// In front of what starts at a place, and behind what ends there.
    before: BTreeMap<usize, Vec<u8>>,
    after: BTreeMap<usize, Vec<u8>>,
    swaps: BTreeMap<usize, (usize, Vec<u8>)>,
    /// New entries of the resources, by kind and name.
    added: Vec<(&'static str, String, Obj)>,
}

impl Patch {
    fn wrap(&mut self, range: &Range<usize>, m: Matrix) {
        let mut open = b"q ".to_vec();
        matrix(m, "cm", &mut open);
        self.before.entry(range.start).or_default().splice(0..0, open);
        self.after.entry(range.end).or_default().extend_from_slice(b" Q ");
    }

    fn swap(&mut self, range: &Range<usize>, bytes: Vec<u8>) {
        self.swaps.insert(range.start, (range.end, bytes));
    }

    fn name(&mut self, kind: &'static str, value: &Obj, taken: &Dict) -> String {
        if let Some((_, name, _)) = self.added.iter().find(|(k, _, v)| *k == kind && v == value) {
            return name.clone();
        }
        let name = (1..).map(|n| format!("An{n}")).find(|n| !taken.has(n) && !self.added.iter().any(|a| a.0 == kind && a.1 == *n)).unwrap_or_default();
        self.added.push((kind, name.clone(), value.clone()));
        name
    }

    fn any(&self) -> bool {
        !(self.before.is_empty() && self.after.is_empty() && self.swaps.is_empty())
    }

    fn apply(&self, data: &[u8]) -> Vec<u8> {
        let mut out = Vec::with_capacity(data.len() + 1024);
        let mut places: Vec<usize> = self.before.keys().chain(self.after.keys()).chain(self.swaps.keys()).copied().collect();
        places.sort_unstable();
        places.dedup();
        let mut from = 0;
        for place in places {
            if place < from {
                continue;
            }
            out.extend_from_slice(&data[from..place.min(data.len())]);
            from = place.min(data.len());
            for more in [self.after.get(&place), self.before.get(&place)].into_iter().flatten() {
                out.push(b' ');
                out.extend_from_slice(more);
            }
            if let Some((end, bytes)) = self.swaps.get(&place) {
                out.push(b' ');
                out.extend_from_slice(bytes);
                out.push(b' ');
                from = (*end).min(data.len());
                // What ends with it comes right behind it, in the next round.
            }
        }
        out.extend_from_slice(&data[from..]);
        out
    }
}

/// Makes the changes to `page`, as part of the document's edit under way.
///
/// # Errors
/// What can't be done, in words for a log.
pub fn write(doc: &mut Doc, trace: &Trace, changes: &Changes) -> Result<(), String> {
    let mut writer = Writer { trace, changes, patches: (0..trace.scopes.len()).map(|_| Patch::default()).collect(), carried: HashSet::new() };
    writer.levels();
    writer.text()?;
    writer.shapes();
    writer.pictures();
    writer.finish(doc)
}

/// Letters that leave their operator: font, places, a colour of their own, what they say.
type Lifted = (Pen, Vec<Put>, Option<u32>, Option<f64>, Option<String>);

struct Writer<'a> {
    trace: &'a Trace,
    changes: &'a Changes,
    patches: Vec<Patch>,
    /// The levels that move as one.
    carried: HashSet<usize>,
}

/// Holds one string and gap after the other of a line of letters.
struct Row {
    out: Vec<u8>,
    held: Vec<u8>,
}

impl Row {
    fn gap(&mut self, v: f64) {
        self.close();
        number(v, &mut self.out);
    }

    fn close(&mut self) {
        if !self.held.is_empty() {
            Obj::Str(std::mem::take(&mut self.held)).write(&mut self.out);
            self.out.push(b' ');
        }
    }
}

impl Writer<'_> {
    /// Finds what moves whole with all that is in it: that is moved from outside, its clip too.
    fn levels(&mut self) {
        let t = self.trace;
        // For each level what is in it, and one move that all of it makes.
        #[derive(Clone, Copy, PartialEq)]
        enum All {
            Nothing,
            Moves((f64, f64)),
            Not,
        }
        let mut all = vec![All::Nothing; t.levels.len()];
        let mut add = |level: usize, by: Option<(f64, f64)>| {
            let mut level = Some(level);
            while let Some(l) = level {
                all[l] = match (all[l], by) {
                    (All::Nothing, Some(by)) => All::Moves(by),
                    (All::Moves(a), Some(b)) if (a.0 - b.0).abs() < 1e-6 && (a.1 - b.1).abs() < 1e-6 => All::Moves(a),
                    _ => All::Not,
                };
                level = t.levels[l].above;
            }
        };
        let set: HashSet<usize> = self.changes.sets.iter().map(|s| s.show).chain(self.changes.lines.iter().map(|l| l.0)).collect();
        for (i, g) in t.glyphs.iter().enumerate() {
            // Spaces draw nothing, wherever they stand.
            if !self.changes.moved.contains_key(&i) && t.fonts[g.font].font.says(g.code).is_some_and(|s| s.trim().is_empty()) {
                continue;
            }
            let still = self.changes.gone.contains(&i) || set.contains(&g.show);
            add(t.shows[g.show].level, if still { None } else { self.changes.moved.get(&i).copied() });
        }
        let shifts: HashMap<usize, Gap> = self.changes.stretched.iter().copied().collect();
        let barred: HashSet<usize> = self.changes.bars.iter().map(|b| b.shape).collect();
        for (i, s) in t.shapes.iter().enumerate() {
            let by = shifts.get(&i).filter(|g| !barred.contains(&i) && s.parts.iter().all(|p| {
                let a = boxed([g.turn.0, -g.turn.1, g.turn.1, g.turn.0, 0.0, 0.0], *p);
                a[3] < g.past && a[0] >= g.from - 1.0 && a[2] <= g.to + 1.0
            }));
            add(s.level, by.map(|g| (g.turn.1 * g.by, -g.turn.0 * g.by)));
        }
        let shown: HashMap<usize, Option<Matrix>> = self.changes.pictures.iter().copied().collect();
        for (i, d) in t.drawn.iter().enumerate() {
            let by = shown.get(&i).copied().flatten().filter(|m| m[0] == 1.0 && m[1] == 0.0 && m[2] == 0.0 && m[3] == 1.0);
            let own = self.changes.laid.iter().any(|s| s.index == i);
            add(d.level, by.filter(|_| !own).map(|m| (m[4], m[5])));
        }
        for (l, one) in all.iter().enumerate().skip(1) {
            let All::Moves(by) = *one else { continue };
            let above = t.levels[l].above.unwrap_or(0);
            if self.carried.contains(&above) {
                self.carried.insert(l); // with the one around it
                continue;
            }
            let level = &t.levels[l];
            let Some(out) = back(level.at) else { continue };
            // The clip around it must have room for where it goes.
            let inner = t.glyphs.iter().filter(|g| t.within(t.shows[g.show].level, l)).map(|g| boxed(g.m, [0.0, 0.0, 0.3, 0.5]))
                .chain(t.shapes.iter().filter(|s| t.within(s.level, l)).map(|s| s.area)).reduce(joined);
            let clip = level.clip;
            if inner.is_some_and(|a| a[0] + by.0 < clip[0] - 1.0 || a[1] + by.1 < clip[1] - 1.0 || a[2] + by.0 > clip[2] + 1.0 || a[3] + by.1 > clip[3] + 1.0) {
                continue;
            }
            self.carried.insert(l);
            self.patches[level.scope].wrap(&level.range, times(times(level.at, [1.0, 0.0, 0.0, 1.0, by.0, by.1]), out));
        }
    }

    fn carried(&self, level: usize) -> bool {
        self.carried.contains(&level)
    }

    /// The state of `show` between a letter's square and its text space.
    fn square(show: &Show) -> Matrix {
        [show.size * show.across, 0.0, 0.0, show.size, 0.0, show.rise]
    }

    fn font(&mut self, scope: usize, pen: &Pen) -> String {
        let resource = match pen {
            Pen::Page(i) => &self.trace.fonts[*i].resource,
            Pen::Object(o, _) => o,
        };
        let taken = self.fonts(scope);
        // The page may know it by a name already.
        if let Some((name, _)) = taken.0.iter().find(|(_, v)| v == resource && v.id().is_some()) {
            return String::from_utf8_lossy(name).into_owned();
        }
        self.patches[scope].name("Font", resource, &taken)
    }

    fn fonts(&self, scope: usize) -> Dict {
        self.trace.scopes[scope].resources.get("Font").and_then(Obj::dict).cloned().unwrap_or_default()
    }

    /// The operators that draw `puts` in the state of `show`: a place, then as much as follows on its line.
    fn draw(show: &Show, font: &Font, puts: &[Put], out: &mut Vec<u8>) -> Result<(), String> {
        let (Some(square), Some(page)) = (back(Self::square(show)), back(show.at)) else { return Err("text without a size".into()) };
        let unit = show.size * show.across / 1000.0;
        let place = |p: &Put| times(times(square, p.m), page);
        let mut i = 0;
        while i < puts.len() {
            let start = place(&puts[i]);
            matrix(start, "Tm", out);
            let mut row = Row { out: b"[".to_vec(), held: Vec::new() };
            let first = back(start).ok_or("text without a size")?;
            let mut pen = 0.0;
            let mut j = i;
            while j < puts.len() {
                let here = times(place(&puts[j]), first);
                let level = (here[0] - 1.0).abs() < 1e-3 && here[1].abs() < 1e-3 && here[2].abs() < 1e-3 && (here[3] - 1.0).abs() < 1e-3;
                if !level || here[5].abs() > 1e-3 * show.size.abs() {
                    break;
                }
                let gap = here[4] - pen;
                if (gap / unit).abs() > 0.05 {
                    row.gap(-gap / unit);
                    pen += gap;
                }
                row.held.extend(font.bytes(puts[j].code));
                pen += (puts[j].wide * show.size + show.letter + if font.spaces(puts[j].code) { show.word } else { 0.0 }) * show.across;
                j += 1;
            }
            row.close();
            out.extend_from_slice(&row.out);
            out.extend_from_slice(b"] TJ ");
            i = j.max(i + 1);
        }
        Ok(())
    }

    /// Whether what goes there is inside the clip.
    fn seen(clip: &Area, puts: &[Put]) -> bool {
        let slack = 0.6;
        let all = puts.iter().map(|p| boxed(p.m, [0.0, -0.05, p.wide.max(0.05), 0.55])).reduce(joined);
        all.is_none_or(|a| a[0] >= clip[0] - slack && a[1] >= clip[1] - slack && a[2] <= clip[2] + slack && a[3] <= clip[3] + slack)
    }

    #[allow(clippy::too_many_lines)] // one operator, from what stays to what is new
    fn text(&mut self) -> Result<(), String> {
        let (t, changes) = (self.trace, self.changes);
        let mut by_show: BTreeMap<usize, Vec<usize>> = BTreeMap::new();
        for (i, g) in t.glyphs.iter().enumerate() {
            if changes.gone.contains(&i) || changes.moved.contains_key(&i) {
                by_show.entry(g.show).or_default();
            }
        }
        let mut sets: HashMap<usize, Vec<&Set>> = HashMap::new();
        for s in &changes.sets {
            by_show.entry(s.show).or_default();
            sets.entry(s.show).or_default().push(s);
        }
        for (i, g) in t.glyphs.iter().enumerate() {
            if let Some(held) = by_show.get_mut(&g.show) {
                held.push(i);
            }
        }
        let mut untold: HashSet<usize> = HashSet::new();
        for (index, glyphs) in by_show {
            let show = &t.shows[index];
            if self.carried(show.level) {
                continue;
            }
            let font = Rc::clone(&t.fonts[show.font].font);
            let put = |i: &usize| {
                let g = &t.glyphs[*i];
                let (dx, dy) = changes.moved.get(i).copied().unwrap_or_default();
                Put { code: g.code, m: times(g.m, [1.0, 0.0, 0.0, 1.0, dx, dy]), wide: font.wide(g.code) }
            };
            for i in glyphs.iter().filter(|i| changes.gone.contains(i)) {
                untold.extend(t.told(&t.glyphs[*i]));
            }
            let staying: Vec<Put> = glyphs.iter().filter(|i| !changes.gone.contains(i) && !changes.moved.contains_key(i)).map(put).collect();
            // In runs that go the same way, each with its own letters in order.
            let mut going: Vec<Vec<Put>> = Vec::new();
            let mut last: Option<(f64, f64)> = None;
            for i in glyphs.iter().filter(|i| !changes.gone.contains(i)) {
                let by = changes.moved.get(i).copied();
                if by.is_some() && by != last {
                    going.push(Vec::new());
                }
                if by.is_some() {
                    going.last_mut().into_iter().for_each(|r| r.push(put(i)));
                }
                last = by;
            }
            let mut out = Vec::new();
            match show.op.as_slice() {
                b"\"" => {
                    number(show.word, &mut out);
                    out.extend_from_slice(b"Tw ");
                    number(show.letter, &mut out);
                    out.extend_from_slice(b"Tc T* ");
                }
                b"'" => out.extend_from_slice(b"T* "),
                _ => {}
            }
            Self::draw(show, &font, &staying, &mut out)?;
            let mut lifted: Vec<Lifted> = Vec::new();
            for run in going {
                if Self::seen(&show.clip, &run) {
                    Self::draw(show, &font, &run, &mut out)?;
                } else {
                    lifted.push((Pen::Page(show.font), run, None, None, None));
                }
            }
            let mut inked = false;
            let mut named = false;
            let mut penned = false;
            for set in sets.get(&index).into_iter().flatten() {
                if !Self::seen(&show.clip, &set.puts) {
                    lifted.push((set.pen.clone(), set.puts.clone(), set.rgb, set.thick, set.says.clone()));
                    continue;
                }
                if let Some(says) = &set.says {
                    Self::told(says, &mut out);
                }
                let own = matches!(set.pen, Pen::Page(f) if f == show.font);
                if !own || named {
                    let name = if own { String::from_utf8_lossy(&show.name).into_owned() } else { self.font(show.scope, &set.pen) };
                    Obj::from(name.as_str()).write(&mut out);
                    out.push(b' ');
                    number(show.size, &mut out);
                    out.extend_from_slice(b"Tf ");
                    named = !own;
                }
                if set.rgb.is_some() || inked {
                    match set.rgb {
                        Some(rgb) => color(rgb, "rg", &mut out),
                        None => {
                            out.extend_from_slice(&show.ink.fill);
                            out.push(b' ');
                        }
                    }
                    inked = set.rgb.is_some();
                }
                if set.thick.is_some() || (set.rgb.is_some() && show.thick()) || penned {
                    let around = set.thick.unwrap_or(if show.thick() { show.pen * scale(show.at) } else { 0.0 });
                    if set.thick.is_none() && show.mode != 2 {
                        number_of(show.mode, &mut out);
                    } else {
                        thicken(around, set.rgb.unwrap_or(show.ink.rgb), show.at, &mut out);
                    }
                    penned = true;
                }
                let with = match &set.pen {
                    Pen::Page(f) => Rc::clone(&t.fonts[*f].font),
                    Pen::Object(_, f) => Rc::clone(f),
                };
                Self::draw(show, &with, &set.puts, &mut out)?;
                if set.says.is_some() {
                    out.extend_from_slice(b"EMC ");
                }
            }
            if named {
                Obj::Name(show.name.clone()).write(&mut out);
                out.push(b' ');
                number(show.size, &mut out);
                out.extend_from_slice(b"Tf ");
            }
            if inked {
                out.extend_from_slice(&show.ink.fill);
                out.push(b' ');
            }
            if penned {
                number_of(show.mode, &mut out);
                color(show.stroke, "RG", &mut out);
                number(show.pen, &mut out);
                out.extend_from_slice(b"w ");
            }
            // Where the next operator starts from.
            matrix(show.line, "Tm", &mut out);
            if let Some(line) = back(show.line) {
                let on = times(show.after, line)[4];
                let unit = show.size * show.across / 1000.0;
                if on.abs() > 1e-6 && unit != 0.0 {
                    out.push(b'[');
                    number(-on / unit, &mut out);
                    out.extend_from_slice(b"] TJ");
                }
            }
            self.patches[show.scope].swap(&show.range, out);
            for lifted in lifted {
                self.lift(show, &lifted)?;
            }
        }
        // A tag whose letters are no longer all there says something else.
        for tag in untold {
            let tag = &t.tags[tag];
            self.patches[tag.scope].swap(&tag.range, b"/Span BMC".to_vec());
        }
        for (index, area, rgb) in &changes.lines {
            let show = &t.shows[*index];
            let Some(m) = back(show.at) else { continue };
            let mut out = b"q ".to_vec();
            color(*rgb, "rg", &mut out);
            for v in rect(m, *area) {
                number(v, &mut out);
            }
            out.extend_from_slice(b"re f Q ");
            self.patches[show.scope].before.entry(show.begin).or_default().extend(out);
        }
        Ok(())
    }

    fn told(says: &str, out: &mut Vec<u8>) {
        out.extend_from_slice(b"/Span ");
        Obj::Dict(Dict::new().with("ActualText", Obj::text(says))).write(out);
        out.extend_from_slice(b" BDC ");
    }

    /// Draws behind the level whose clip would cut the letters.
    fn lift(&mut self, show: &Show, (pen, puts, rgb, thick, says): &Lifted) -> Result<(), String> {
        let t = self.trace;
        let mut level = show.level;
        while !Self::seen(&t.levels[level].clip, puts) || level == 0 {
            level = t.levels[level].above.ok_or("nowhere to draw the text")?;
        }
        let place = &t.levels[level];
        let same = place.scope == show.scope;
        let mut out = b" q BT ".to_vec();
        for state in show.ink.states.iter().filter(|_| same) {
            Obj::Name(state.clone()).write(&mut out);
            out.extend_from_slice(b" gs ");
        }
        match rgb {
            Some(rgb) => color(*rgb, "rg", &mut out),
            None if same => {
                out.extend_from_slice(&show.ink.fill);
                out.push(b' ');
            }
            None => color(show.ink.rgb, "rg", &mut out),
        }
        if let Some(says) = says {
            Self::told(says, &mut out);
        }
        let name = self.font(place.scope, pen);
        Obj::from(name.as_str()).write(&mut out);
        out.extend_from_slice(b" 1 Tf 0 Tc 0 Tw 100 Tz 0 Ts ");
        let around = thick.unwrap_or(if show.thick() { show.pen * scale(show.at) } else { 0.0 });
        thicken(around, rgb.unwrap_or(show.ink.rgb), place.at, &mut out);
        let font = match pen {
            Pen::Page(f) => Rc::clone(&t.fonts[*f].font),
            Pen::Object(_, f) => Rc::clone(f),
        };
        let plain = Show { size: 1.0, across: 1.0, letter: 0.0, word: 0.0, rise: 0.0, at: place.at, ..show.clone() };
        Self::draw(&plain, &font, puts, &mut out)?;
        if says.is_some() {
            out.extend_from_slice(b"EMC ");
        }
        out.extend_from_slice(b"ET Q ");
        self.patches[place.scope].after.entry(place.range.end).or_default().extend(out);
        Ok(())
    }

    fn shapes(&mut self) {
        let t = self.trace;
        let mut barred = HashMap::new();
        for b in &self.changes.bars {
            let s = &t.shapes[b.shape];
            let Some(m) = back(s.at) else { continue };
            // A line under words that left the clip around it is drawn behind that.
            let cut = |clip: &Area, a: &Area| a[0] < clip[0] - 1.0 || a[1] < clip[1] - 1.0 || a[2] > clip[2] + 1.0 || a[3] > clip[3] + 1.0;
            let ink = s.fill.or(s.stroke).filter(|_| !s.soft);
            let (away, areas): (Vec<Area>, Vec<Area>) = b.areas.iter().partition(|a| ink.is_some() && (a[2] - a[0]).min(a[3] - a[1]) < 2.0 && cut(&s.clip, a));
            for area in away {
                let mut level = s.level;
                while let Some(above) = t.levels[level].above.filter(|_| cut(&t.levels[level].clip, &area)) {
                    level = above;
                }
                let place = &t.levels[level];
                let (Some(m), Some(rgb)) = (back(place.at), ink) else { continue };
                let mut out = b" q ".to_vec();
                color(rgb, "rg", &mut out);
                for v in rect(m, area) {
                    number(v, &mut out);
                }
                out.extend_from_slice(b"re f Q ");
                self.patches[place.scope].after.entry(place.range.end).or_default().extend(out);
            }
            let mut out = Vec::new();
            for area in &areas {
                if s.soft {
                    round(m, *area, &mut out);
                    continue;
                }
                for v in rect(m, *area) {
                    number(v, &mut out);
                }
                out.extend_from_slice(b"re ");
            }
            // In the colour it had: a line drawn with a pen becomes a thin box in the pen's colour.
            if areas.is_empty() {
                out.extend_from_slice(b"n");
            } else if let (None, Some(stroke)) = (s.fill, s.stroke) {
                let mut inked = b"q ".to_vec();
                color(stroke, "rg", &mut inked);
                inked.extend(out);
                inked.extend_from_slice(b"f Q");
                out = inked;
            } else {
                out.extend_from_slice(b"f");
            }
            self.patches[s.scope].swap(&s.range, out);
            barred.insert(b.shape, ());
        }
        let mut gaps: BTreeMap<usize, Vec<Gap>> = BTreeMap::new();
        for (i, gap) in &self.changes.stretched {
            gaps.entry(*i).or_default().push(*gap);
        }
        for (i, gaps) in gaps {
            let s = &t.shapes[i];
            if barred.contains_key(&i) || self.carried(s.level) {
                continue;
            }
            let Some(out) = back(s.at) else { continue };
            let shifted = |x: f64, y: f64| {
                let p = at(s.at, x, y);
                let mut to = p;
                for g in &gaps {
                    let (along, across) = (p.0 * g.turn.0 + p.1 * g.turn.1, p.1 * g.turn.0 - p.0 * g.turn.1);
                    if across < g.past && along > g.from - 1.0 && along < g.to + 1.0 {
                        to = (to.0 + g.turn.1 * g.by, to.1 - g.turn.0 * g.by);
                    }
                }
                at(out, to.0, to.1)
            };
            let bytes = points(&t.scopes[s.scope].data[s.range.clone()], shifted);
            self.patches[s.scope].swap(&s.range, bytes);
        }
    }

    fn pictures(&mut self) {
        let t = self.trace;
        for (i, m) in &self.changes.pictures {
            let d = &t.drawn[*i];
            if self.carried(d.level) {
                continue;
            }
            match m {
                None => self.patches[d.scope].swap(&d.range, Vec::new()),
                Some(m) => {
                    let Some(out) = back(d.at) else { continue };
                    let inner = times(times(d.at, *m), out);
                    self.patches[d.scope].wrap(&d.range, inner);
                }
            }
        }
        for (id, m) in &self.changes.added {
            self.on_top(*id, *m);
        }
        for laid in &self.changes.laid {
            self.lay(laid);
        }
    }

    /// The operators that draw an object with a matrix.
    fn draw_object(&mut self, scope: usize, id: Id, m: Matrix) -> Vec<u8> {
        let taken = self.trace.scopes[scope].resources.get("XObject").and_then(Obj::dict).cloned().unwrap_or_default();
        let name = self.patches[scope].name("XObject", &Obj::Ref(id), &taken);
        let mut out = b"q ".to_vec();
        matrix(m, "cm", &mut out);
        Obj::from(name.as_str()).write(&mut out);
        out.extend_from_slice(b" Do Q");
        out
    }

    fn lay(&mut self, laid: &Laid) {
        let t = self.trace;
        let d = &t.drawn[laid.index];
        let fits = |clip: &Area| {
            let a = common(boxed(laid.to, [0.0, 0.0, 1.0, 1.0]), t.page.area);
            a[0] > clip[0] - 0.5 && a[1] > clip[1] - 0.5 && a[2] < clip[2] + 0.5 && a[3] < clip[3] + 0.5
        };
        if let (Some(id), Some(out), true) = (laid.id, back(d.at), fits(&d.clip)) {
            let bytes = self.draw_object(d.scope, id, times(laid.to, out));
            self.patches[d.scope].swap(&d.range, bytes);
            return;
        }
        let Some(from) = back(d.at) else { return };
        let by = times(from, laid.to);
        if laid.id.is_none() {
            // The widest level that holds nothing else goes as a whole: its clip cuts the picture as before.
            let mut own = None;
            let mut level = d.level;
            while let Some(above) = t.levels[level].above {
                let other = t.drawn.iter().enumerate().any(|(i, o)| i != laid.index && t.within(o.level, level))
                    || t.shapes.iter().any(|s| t.within(s.level, level))
                    || t.shows.iter().any(|s| t.within(s.level, level));
                if other {
                    break;
                }
                own = Some(level);
                level = above;
            }
            if let Some(level) = own.map(|l| &t.levels[l]).filter(|l| fits(&l.clip))
                && let Some(out) = back(level.at)
            {
                self.patches[level.scope].wrap(&level.range, times(times(level.at, by), out));
                return;
            }
            if fits(&d.clip) {
                self.patches[d.scope].wrap(&d.range, times(times(d.at, by), from));
                return;
            }
        }
        // Something around it would cut it: it goes on top of the page.
        let Some(id) = laid.id.or(d.id) else { return };
        self.patches[d.scope].swap(&d.range, Vec::new());
        self.on_top(id, laid.to);
    }

    /// Draws a picture over all of the page.
    fn on_top(&mut self, id: Id, m: Matrix) {
        let bytes = self.draw_object(0, id, m);
        let end = self.trace.scopes[0].data.len();
        self.patches[0].before.entry(0).or_default().splice(0..0, b"q ".iter().copied());
        let last = self.patches[0].after.entry(end).or_default();
        last.extend_from_slice(b" Q ");
        last.extend(bytes);
    }

    /// Makes the new contents, from the innermost form out.
    fn finish(mut self, doc: &mut Doc) -> Result<(), String> {
        let t = self.trace;
        for index in (0..t.scopes.len()).rev() {
            let patch = std::mem::take(&mut self.patches[index]);
            if !patch.any() {
                continue;
            }
            let scope = &t.scopes[index];
            let data = patch.apply(&scope.data);
            let mut resources = scope.resources.clone();
            for (kind, name, value) in &patch.added {
                let mut held = doc.dict_at(&resources, kind);
                held.set(name, value.clone());
                resources.set(kind, held);
            }
            if let Some((form, above)) = scope.form {
                let mut dict = doc.get(form).dict().cloned().ok_or("a form without a dictionary")?;
                for key in ["Length", "Filter", "DecodeParms", "DL"] {
                    dict.remove(key);
                }
                dict.set("Resources", resources);
                let id = doc.add(packed(dict, data));
                let taken = doc.dict_at(&t.scopes[above].resources, "XObject");
                let name = self.patches[above].name("XObject", &Obj::Ref(id), &taken);
                let mut out = Vec::new();
                Obj::from(name.as_str()).write(&mut out);
                out.extend_from_slice(b" Do");
                self.patches[above].swap(&t.levels[scope.level].range, out);
            } else {
                let id = doc.add_stream(Dict::new(), data);
                doc.change(t.page.id, |page| {
                    page.set("Contents", id);
                    page.set("Resources", resources);
                });
            }
        }
        Ok(())
    }
}

/// A box of the page in a space, as "re" takes it.
fn rect(m: Matrix, area: Area) -> [f64; 4] {
    let a = boxed(m, area);
    [a[0], a[1], a[2] - a[0], a[3] - a[1]]
}

/// The path operators of `data` with each point where `shifted` puts it.
fn points(data: &[u8], shifted: impl Fn(f64, f64) -> (f64, f64)) -> Vec<u8> {
    let mut out = Vec::new();
    let mut held: Vec<Obj> = Vec::new();
    let mut parser = Parser::new(data);
    while let Some(token) = parser.token() {
        let op = match token {
            Token::Value(v) => {
                held.push(v);
                continue;
            }
            Token::Op(op) => op,
        };
        let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
        match (op.as_slice(), n.as_slice()) {
            (b"m" | b"l" | b"c" | b"v" | b"y", _) => {
                for p in n.chunks_exact(2) {
                    let (x, y) = shifted(p[0], p[1]);
                    number(x, &mut out);
                    number(y, &mut out);
                }
            }
            (b"re", [x, y, w, h]) => {
                let corners = [(*x, *y), (x + w, *y), (x + w, y + h), (*x, y + h)].map(|(x, y)| shifted(x, y));
                let [a, b, c, d] = corners;
                if (a.1 - b.1).abs() < 1e-6 && (b.0 - c.0).abs() < 1e-6 && (a.0 - d.0).abs() < 1e-6 && (c.1 - d.1).abs() < 1e-6 {
                    for v in [a.0, a.1, c.0 - a.0, c.1 - a.1] {
                        number(v, &mut out);
                    }
                } else {
                    for (p, op) in corners.iter().zip([&b"m "[..], b"l ", b"l ", b"l "]) {
                        number(p.0, &mut out);
                        number(p.1, &mut out);
                        out.extend_from_slice(op);
                    }
                    out.extend_from_slice(b"h ");
                    held.clear();
                    continue;
                }
            }
            _ => {
                for v in &held {
                    v.write(&mut out);
                    out.push(b' ');
                }
            }
        }
        out.extend_from_slice(&op);
        out.push(b' ');
        held.clear();
    }
    out
}

/// How much of `inner` is in `outer`.
#[must_use]
pub fn share(inner: Area, outer: Area) -> f64 {
    let c = common(inner, outer);
    let size = |a: Area| (a[2] - a[0]).max(0.0) * (a[3] - a[1]).max(0.0);
    if size(inner) > 0.0 { size(c) / size(inner) } else { 0.0 }
}

/// A box with round corners, as `m` takes it into the space of the content.
fn round(m: Matrix, a: Area, out: &mut Vec<u8>) {
    /// How far the handles of a curve stand off its corner.
    const HANDLE: f64 = 0.448;
    let r = 0.2 * (a[2] - a[0]).min(a[3] - a[1]);
    let mut put = |points: &[(f64, f64)], sign: &[u8]| {
        for (x, y) in points {
            let p = at(m, *x, *y);
            number(p.0, out);
            number(p.1, out);
        }
        out.extend_from_slice(sign);
    };
    put(&[(a[0] + r, a[1])], b"m ");
    // Each side, and the corner at its end.
    for ((x, y), (dx, dy), (ex, ey)) in [((a[2], a[1]), (1.0, 0.0), (0.0, 1.0)), ((a[2], a[3]), (0.0, 1.0), (-1.0, 0.0)), ((a[0], a[3]), (-1.0, 0.0), (0.0, -1.0)), ((a[0], a[1]), (0.0, -1.0), (1.0, 0.0))] {
        let near = |k: f64| (x - k * r * dx, y - k * r * dy);
        let past = |k: f64| (x + k * r * ex, y + k * r * ey);
        put(&[near(1.0)], b"l ");
        put(&[near(HANDLE), past(HANDLE), past(1.0)], b"c ");
    }
    put(&[], b"h ");
}
