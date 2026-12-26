//! A page as its contents make it: every letter, shape and picture with the bytes that draw it, so that a change can go
//! to just those bytes and leave the rest of the page as it is.

use crate::doc::{Doc, Page};
use crate::fonts::Font;
use crate::object::{Dict, Id, Obj, Parser, Token, decode_text};
use crate::placed::{Matrix, contents, inherited, times};
use crate::qpdf::Decode;
use std::collections::HashMap;
use std::ops::Range;
use std::rc::Rc;

/// x0, y0, x1, y1 in the page's own space, y up.
pub type Area = [f64; 4];

pub const SAME: Matrix = [1.0, 0.0, 0.0, 1.0, 0.0, 0.0];
/// More on one page is nothing a person edits.
const MOST: usize = 200_000;

/// Contents that draw: the page's own or those of a form in it.
pub struct Scope {
    pub data: Rc<Vec<u8>>,
    pub resources: Dict,
    /// The form, and the scope that draws it; none for the page.
    pub form: Option<(Id, usize)>,
    /// The level that holds all of it.
    pub level: usize,
}

/// What stands between a "q" and its "Q", or a whole form: it can be moved as one, and its clip ends with it.
#[derive(Clone, Debug)]
pub struct Level {
    /// The scope that `range` is in, for a form the one that draws it.
    pub scope: usize,
    pub range: Range<usize>,
    pub above: Option<usize>,
    /// The matrix and the clip around it.
    pub at: Matrix,
    pub clip: Area,
}

/// How the letters of one operator are inked.
#[derive(Clone, Debug, PartialEq)]
pub struct Ink {
    /// The operators that set the fill.
    pub fill: Vec<u8>,
    pub rgb: u32,
    /// Names of the graphics states in effect, in order.
    pub states: Vec<Vec<u8>>,
}

/// An operator that shows letters.
#[derive(Clone, Debug)]
pub struct Show {
    pub scope: usize,
    /// Its operands and itself.
    pub range: Range<usize>,
    /// Where its text object begins.
    pub begin: usize,
    pub level: usize,
    pub op: Vec<u8>,
    pub font: usize,
    /// The font's name in the resources.
    pub name: Vec<u8>,
    pub size: f64,
    pub across: f64,
    pub letter: f64,
    pub word: f64,
    pub rise: f64,
    pub mode: i64,
    /// The colour and width of its pen, which goes around the letters in some modes.
    pub stroke: u32,
    pub pen: f64,
    pub ink: Rc<Ink>,
    /// Where it starts and where the next one does; its line's own start.
    pub text: Matrix,
    pub after: Matrix,
    pub line: Matrix,
    pub at: Matrix,
    pub clip: Area,
}

#[derive(Clone, Debug)]
pub struct Glyph {
    pub show: usize,
    /// Which operand of the array, and which code in it.
    pub part: usize,
    pub nth: usize,
    pub code: u32,
    pub font: usize,
    /// From a square of one em on the baseline to the page.
    pub m: Matrix,
    /// From where its operator starts to it, in text space.
    pub along: f64,
    /// How far the font moves on, along its line on the page.
    pub wide: f64,
    /// How far the operator moves on, in its text space.
    pub step: f64,
    /// Which of [`Trace::tags`] it is in.
    pub tag: Option<usize>,
    /// The size its letters look to have: a font that is drawn has squares of its own.
    pub em: f64,
}

impl Glyph {
    #[must_use]
    pub const fn size(&self) -> f64 {
        self.em
    }

    /// How far its letters lean, for each em up.
    #[must_use]
    pub fn lean(&self) -> f64 {
        let m = self.m;
        let long = m[0] * m[0] + m[1] * m[1];
        if long > 0.0 { (m[0] * m[2] + m[1] * m[3]) / long } else { 0.0 }
    }
}

/// A part of the contents that the file says something about: its place in the document's structure, or its text.
#[derive(Clone, Debug)]
pub struct Tag {
    pub scope: usize,
    pub range: Range<usize>,
    pub number: Option<i64>,
    /// What its letters say, for a reader that copies them.
    pub says: Option<String>,
    pub above: Option<usize>,
    /// It is what the page repeats or decorates with.
    pub artifact: bool,
}

/// Something drawn with a path.
#[derive(Clone, Debug)]
pub struct Shape {
    pub scope: usize,
    pub range: Range<usize>,
    pub level: usize,
    pub at: Matrix,
    /// The box of each of its parts, wide as its pen where it is a line.
    pub parts: Vec<Area>,
    pub area: Area,
    pub fill: Option<u32>,
    pub stroke: Option<u32>,
    /// Nothing of it shows outside of this.
    pub clip: Area,
    pub curved: bool,
    /// A box with round corners.
    pub round: bool,
    /// Such boxes, one or more.
    pub soft: bool,
}

/// A picture, or a shading.
#[derive(Clone, Debug)]
pub struct Drawn {
    pub scope: usize,
    pub range: Range<usize>,
    pub level: usize,
    pub at: Matrix,
    pub area: Area,
    pub clip: Area,
    /// The picture's object; none for one inside the contents.
    pub id: Option<Id>,
    /// It is a picture and not a shading.
    pub picture: bool,
    /// Nothing under it shows through.
    pub solid: bool,
    /// So many of [`Trace::shows`] came before it.
    pub after: usize,
}

pub struct Trace {
    pub page: Page,
    pub fonts: Vec<Used>,
    pub scopes: Vec<Scope>,
    pub levels: Vec<Level>,
    pub shows: Vec<Show>,
    pub glyphs: Vec<Glyph>,
    pub shapes: Vec<Shape>,
    pub drawn: Vec<Drawn>,
    pub tags: Vec<Tag>,
    /// The boxes of a form's fields.
    pub fields: Vec<Area>,
}

/// A font the page uses, and what a resource list needs to use it too.
#[derive(Clone)]
pub struct Used {
    pub font: Rc<Font>,
    pub resource: Obj,
    /// What a size of 1 looks like next to other fonts.
    pub scale: f64,
}

impl Used {
    #[must_use]
    pub fn new(doc: &Doc, font: Rc<Font>, resource: Obj) -> Self {
        let drawn = doc.resolve(&resource).dict().is_some_and(|d| d.is("Subtype", "Type3"));
        let scale = if drawn { scale(&font) } else { 1.0 };
        Self { font, resource, scale }
    }
}

/// How much wider the letters of a font are than usual ones.
fn scale(font: &Font) -> f64 {
    let usual = Font::standard(&font.face);
    let (mut own, mut other) = (0.0, 0.0);
    for (c, wide) in font.told().iter().filter(|(c, _)| c.is_ascii_alphanumeric()) {
        own += wide;
        other += usual.width(*c).unwrap_or(0.5);
    }
    if other > 1.0 { (own / other).clamp(1e-3, 1e3) } else { 1.0 }
}

#[derive(Clone)]
struct State {
    at: Matrix,
    clip: Area,
    font: Option<usize>,
    name: Vec<u8>,
    size: f64,
    letter: f64,
    word: f64,
    across: f64,
    lead: f64,
    rise: f64,
    mode: i64,
    ink: Rc<Ink>,
    /// The operator that chose the space of the fill, and its name.
    space: (Vec<u8>, Vec<u8>),
    strokes: Vec<u8>,
    stroke: u32,
    pen: f64,
}

struct Walk<'a> {
    doc: &'a Doc,
    out: Trace,
    known: HashMap<Id, usize>,
    forms: HashMap<Id, Rc<Vec<u8>>>,
    /// Operators still to follow: a hostile file can nest forms without end.
    left: usize,
}

impl Show {
    /// A pen in the letters' own colour goes around them: a font without a bold of its own is made bold this way.
    #[must_use]
    pub fn thick(&self) -> bool {
        self.mode == 2 && self.stroke == self.ink.rgb
    }
}

#[must_use]
pub fn joined(a: Area, b: Area) -> Area {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

#[must_use]
pub fn common(a: Area, b: Area) -> Area {
    let out = [a[0].max(b[0]), a[1].max(b[1]), a[2].min(b[2]), a[3].min(b[3])];
    if out[2] < out[0] || out[3] < out[1] { [out[0], out[1], out[0], out[1]] } else { out }
}

#[must_use]
pub fn at(m: Matrix, x: f64, y: f64) -> (f64, f64) {
    (m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5])
}

/// The box around `area` as `m` turns it.
#[must_use]
pub fn boxed(m: Matrix, area: Area) -> Area {
    let corners = [(area[0], area[1]), (area[2], area[1]), (area[0], area[3]), (area[2], area[3])].map(|(x, y)| at(m, x, y));
    corners.iter().fold([f64::MAX, f64::MAX, f64::MIN, f64::MIN], |a, c| [a[0].min(c.0), a[1].min(c.1), a[2].max(c.0), a[3].max(c.1)])
}

#[must_use]
pub fn back(m: Matrix) -> Option<Matrix> {
    let d = m[0] * m[3] - m[1] * m[2];
    if d.abs() < 1e-12 || !d.is_finite() {
        return None;
    }
    let (a, b, c, e) = (m[3] / d, -m[1] / d, -m[2] / d, m[0] / d);
    Some([a, b, c, e, -(m[4] * a + m[5] * c), -(m[4] * b + m[5] * e)])
}

fn pack(rgb: [f64; 3]) -> u32 {
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    rgb.iter().fold(0, |out, v| out << 8 | (v.clamp(0.0, 1.0) * 255.0).round() as u32)
}

fn mixed(n: &[f64]) -> Option<[f64; 3]> {
    Some(match n {
        [v] => [*v; 3],
        [r, g, b] => [*r, *g, *b],
        [c, m, y, k] => [c, m, y].map(|v| (1.0 - v) * (1.0 - k)),
        _ => return None,
    })
}

/// Follows the contents of `page`, forms included; marks and fields are no part of it.
#[must_use]
pub fn trace(doc: &Doc, page: &Page) -> Trace {
    let object = doc.get(page.id);
    let none = Dict::new();
    let dict = object.dict().unwrap_or(&none);
    let out = Trace {
        page: *page, fonts: Vec::new(), scopes: Vec::new(), levels: Vec::new(), shows: Vec::new(), glyphs: Vec::new(), shapes: Vec::new(),
        drawn: Vec::new(), tags: Vec::new(), fields: fields(doc, dict),
    };
    let mut walk = Walk { doc, out, known: HashMap::new(), forms: HashMap::new(), left: 3_000_000 };
    let data = Rc::new(contents(doc, dict));
    let state = State {
        at: SAME, clip: page.area, font: None, name: Vec::new(), size: 1.0, letter: 0.0, word: 0.0, across: 1.0, lead: 0.0, rise: 0.0, mode: 0,
        ink: Rc::new(Ink { fill: b"0 g".to_vec(), rgb: 0, states: Vec::new() }), space: Default::default(), strokes: Vec::new(), stroke: 0, pen: 1.0,
    };
    walk.out.levels.push(Level { scope: 0, range: 0..data.len(), above: None, at: SAME, clip: page.area });
    walk.out.scopes.push(Scope { data, resources: opened(doc, inherited(doc, dict, "Resources")), form: None, level: 0 });
    walk.scope(0, state, None, 0);
    walk.out
}

/// Whether all points of a path lie in the corners of its box, or at the two ends of a long one.
fn corners(points: &[(f64, f64)], a: &Area) -> bool {
    let (w, h) = (a[2] - a[0], a[3] - a[1]);
    let near = 0.4 * w.min(h);
    let end = |x: f64| (x - a[0]).min(a[2] - x) < near;
    points.len() < 64 && w > 8.0 && h > 5.0 && points.iter().all(|(x, y)| end(*x) && (w > 2.0 * h || (y - a[1]).min(a[3] - y) < near))
}

fn fields(doc: &Doc, page: &Dict) -> Vec<Area> {
    const UNSEEN: i64 = 1 | 2 | 32;
    let all = doc.at(page, "Annots");
    let all = all.array().unwrap_or_default().iter().map(|a| doc.resolve(a));
    all.filter_map(|a| {
        let d = a.dict().filter(|d| d.is("Subtype", "Widget") && doc.at(d, "F").int().unwrap_or(0) & UNSEEN == 0)?;
        let r = Area::try_from(doc.numbers_at(d, "Rect")).ok()?;
        Some([r[0].min(r[2]), r[1].min(r[3]), r[0].max(r[2]), r[1].max(r[3])]).filter(|r| r[2] - r[0] > 1.0 && r[3] - r[1] > 1.0)
    })
    .collect()
}

/// Resources whose lists stand in them and not elsewhere in the file: they can be added to.
fn opened(doc: &Doc, mut resources: Dict) -> Dict {
    for (_, value) in &mut resources.0 {
        *value = doc.resolve(value);
    }
    resources
}

impl Walk<'_> {
    fn font(&mut self, resources: &Dict, name: &str) -> Option<usize> {
        let fonts = self.doc.dict_at(resources, "Font");
        let given = fonts.get(name)?;
        if let Some(known) = given.id().and_then(|id| self.known.get(&id)) {
            return Some(*known);
        }
        let font = Rc::new(Font::read(self.doc, self.doc.resolve(given).dict()?));
        self.out.fonts.push(Used::new(self.doc, font, given.clone()));
        let index = self.out.fonts.len() - 1;
        if let Some(id) = given.id() {
            self.known.insert(id, index);
        }
        Some(index)
    }

    /// The colour that `n` is in the space called `space`: near enough to show and to compare.
    fn tint(&self, resources: &Dict, space: &[u8], n: &[f64]) -> [f64; 3] {
        let named = self.doc.at(&self.doc.dict_at(resources, "ColorSpace"), &String::from_utf8_lossy(space));
        let kind = named.array().and_then(|a| a.first()).and_then(Obj::name).unwrap_or(space).to_vec();
        match (kind.as_slice(), n) {
            (b"Separation" | b"DeviceN", [t, ..]) => [1.0 - t; 3],
            (b"Lab", [l, ..]) => [l / 100.0; 3],
            (b"Indexed" | b"Pattern", _) => [0.0; 3],
            _ => mixed(n).unwrap_or([0.0; 3]),
        }
    }

    fn show(&mut self, s: &[u8], part: usize, now: &State, (text, along): (&mut Matrix, &mut f64), tag: Option<usize>) {
        let Some(index) = now.font else { return };
        let font = Rc::clone(&self.out.fonts[index].font);
        let scale = self.out.fonts[index].scale;
        for (nth, code) in font.split(s).into_iter().enumerate() {
            if self.out.glyphs.len() >= MOST {
                return;
            }
            let wide = font.wide(code);
            let extra = now.letter + if font.spaces(code) { now.word } else { 0.0 };
            let step = if font.down { extra - now.size } else { (wide * now.size + extra) * now.across };
            let m = times([now.size * now.across, 0.0, 0.0, now.size, 0.0, now.rise], times(*text, now.at));
            let by = if font.down { (0.0, step) } else { (step, 0.0) };
            *text = times([1.0, 0.0, 0.0, 1.0, by.0, by.1], *text);
            let wide = wide * m[0].hypot(m[1]);
            if m.iter().chain([&wide, &step]).all(|v| v.is_finite()) {
                self.out.glyphs.push(Glyph { show: self.out.shows.len(), part, nth, code, font: index, m, along: *along, wide, step, tag, em: m[2].hypot(m[3]) * scale });
            }
            *along += step;
        }
    }

    fn scope(&mut self, index: usize, now: State, tag: Option<usize>, depth: usize) {
        let data = Rc::clone(&self.out.scopes[index].data);
        let resources = self.out.scopes[index].resources.clone();
        let level = self.out.scopes[index].level;
        let mut run = Run {
            walk: self, scope: index, objects: Dict::new(), resources: &resources, data: &data, kept: Vec::new(), level, now, text: SAME, line: SAME, begin: 0,
            path: Path::default(), clips: false, tag, tags: Vec::new(), depth,
        };
        run.objects = run.walk.doc.dict_at(&resources, "XObject");
        run.follow();
    }
}

/// A path being made: its parts as boxes in the page's space.
#[derive(Default)]
struct Path {
    from: usize,
    parts: Vec<Area>,
    open: Option<Area>,
    curved: bool,
    /// Where its lines and curves go.
    points: Vec<(f64, f64)>,
    /// Whether each part is a box with round corners.
    rounds: Vec<bool>,
}

impl Path {
    fn point(&mut self, (x, y): (f64, f64)) {
        let here = [x, y, x, y];
        if self.points.len() < 64 {
            self.points.push((x, y));
        }
        self.open = Some(self.open.map_or(here, |a| joined(a, here)));
    }

    fn close(&mut self) {
        if let Some(area) = self.open.take() {
            self.parts.push(area);
            self.rounds.push(corners(&self.points, &area));
        }
        self.points.clear();
    }
}

struct Run<'a, 'b> {
    walk: &'a mut Walk<'b>,
    scope: usize,
    objects: Dict,
    resources: &'a Dict,
    data: &'a [u8],
    kept: Vec<(State, usize)>,
    level: usize,
    now: State,
    text: Matrix,
    line: Matrix,
    begin: usize,
    path: Path,
    clips: bool,
    tag: Option<usize>,
    /// The tag around each open one.
    tags: Vec<Option<usize>>,
    depth: usize,
}

impl Run<'_, '_> {
    fn follow(&mut self) {
        let mut parser = Parser::new(self.data);
        let mut held: Vec<Obj> = Vec::new();
        let mut from = 0;
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    held.push(v);
                    continue;
                }
                Token::Op(op) => op,
            };
            if self.walk.left == 0 {
                break;
            }
            self.walk.left -= 1;
            // The space before the first operand is no part of the operator.
            let gap = self.data[from..].iter().take_while(|b| b.is_ascii_whitespace() || **b == 0).count();
            let range = from + gap..parser.at();
            if op == b"BI" {
                from = range.start;
                held.clear();
                continue;
            }
            if op == b"ID" {
                let start = parser.at();
                let end = self.data[start..].windows(4).position(|w| w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric());
                let end = end.map_or(self.data.len(), |e| start + e + 3);
                parser.seek(end);
                self.drawn(from..end, None, true);
            } else {
                self.operator(&op, &held, range);
            }
            held.clear();
            from = parser.at();
        }
        // What was not closed ends here.
        while let Some((_, above)) = self.kept.pop() {
            self.walk.out.levels[self.level].range.end = self.data.len();
            self.level = above;
        }
    }

    fn drawn(&mut self, range: Range<usize>, id: Option<Id>, picture: bool) {
        let area = if picture { boxed(self.now.at, [0.0, 0.0, 1.0, 1.0]) } else { self.now.clip };
        let clip = self.now.clip;
        let after = self.walk.out.shows.len();
        let solid = picture && self.solid(id);
        self.walk.out.drawn.push(Drawn { scope: self.scope, range, level: self.level, at: self.now.at, area, clip, id, picture, solid, after });
    }

    fn solid(&self, id: Option<Id>) -> bool {
        let doc = self.walk.doc;
        let states = doc.dict_at(self.resources, "ExtGState");
        id.is_some_and(|id| doc.get(id).dict().is_some_and(|d| ["SMask", "Mask", "ImageMask"].iter().all(|k| d.get(k).is_none())))
            && self.now.ink.states.iter().all(|name| {
                let state = doc.dict_at(&states, &String::from_utf8_lossy(name));
                let plain = |key: &str, name: &[u8]| matches!(doc.at(&state, key), Obj::Null) || doc.at(&state, key).name() == Some(name);
                doc.at(&state, "ca").number().is_none_or(|a| a > 0.99) && plain("BM", b"Normal") && plain("SMask", b"None")
            })
    }

    fn down(&mut self, x: f64, y: f64) {
        self.line = times([1.0, 0.0, 0.0, 1.0, x, y], self.line);
        self.text = self.line;
    }

    fn ink(&mut self, f: impl FnOnce(&mut Ink)) {
        f(Rc::make_mut(&mut self.now.ink));
    }

    fn paint(&mut self, range: &Range<usize>, fills: bool, strokes: bool) {
        self.path.close();
        let mut path = std::mem::take(&mut self.path);
        if self.clips {
            self.clips = false;
            let all = path.parts.iter().copied().reduce(joined).unwrap_or([0.0; 4]);
            self.now.clip = common(self.now.clip, all);
        }
        if path.parts.is_empty() || !(fills || strokes) {
            return;
        }
        if strokes {
            let half = self.now.pen * (self.now.at[0] * self.now.at[3] - self.now.at[1] * self.now.at[2]).abs().sqrt() / 2.0;
            for p in &mut path.parts {
                *p = [p[0] - half, p[1] - half, p[2] + half, p[3] + half];
            }
        }
        let area = path.parts.iter().copied().reduce(joined).unwrap_or([0.0; 4]);
        let soft = path.curved && !path.rounds.is_empty() && path.rounds.iter().all(|r| *r);
        self.walk.out.shapes.push(Shape {
            scope: self.scope,
            range: path.from..range.end,
            level: self.level,
            at: self.now.at,
            area: common(area, self.now.clip),
            parts: path.parts.into_iter().map(|p| common(p, self.now.clip)).collect(),
            fill: fills.then_some(self.now.ink.rgb),
            stroke: strokes.then_some(self.now.stroke),
            clip: self.now.clip,
            curved: path.curved,
            round: soft && path.rounds.len() == 1,
            soft,
        });
    }

    #[allow(clippy::too_many_lines)] // the operators, one arm each
    fn operator(&mut self, op: &[u8], held: &[Obj], range: Range<usize>) {
        let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
        let written = || self.data[range.clone()].to_vec();
        if matches!(op, b"m" | b"re") && self.path.parts.is_empty() && self.path.open.is_none() {
            self.path.from = range.start;
            self.path.curved = false;
            self.path.points.clear();
            self.path.rounds.clear();
        }
        match (op, n.as_slice()) {
            (b"q", _) if self.kept.len() < 512 => {
                self.kept.push((self.now.clone(), self.level));
                self.walk.out.levels.push(Level { scope: self.scope, range, above: Some(self.level), at: self.now.at, clip: self.now.clip });
                self.level = self.walk.out.levels.len() - 1;
            }
            (b"Q", _) => {
                if let Some((state, above)) = self.kept.pop() {
                    self.now = state;
                    self.walk.out.levels[self.level].range.end = range.end;
                    self.level = above;
                }
            }
            (b"cm", _) => {
                if let Ok(m) = Matrix::try_from(n) {
                    self.now.at = times(m, self.now.at);
                }
            }
            (b"w", [v]) => self.now.pen = *v,
            (b"BT", _) => (self.text, self.line, self.begin) = (SAME, SAME, range.start),
            (b"Tf", [.., size]) => {
                self.now.size = *size;
                if let Some(name) = held.first().and_then(Obj::name) {
                    self.now.font = self.walk.font(self.resources, &String::from_utf8_lossy(name));
                    self.now.name = name.to_vec();
                }
            }
            (b"Tc", [v]) => self.now.letter = *v,
            (b"Tw", [v]) => self.now.word = *v,
            (b"Tz", [v]) => self.now.across = v / 100.0,
            (b"TL", [v]) => self.now.lead = *v,
            (b"Ts", [v]) => self.now.rise = *v,
            #[allow(clippy::cast_possible_truncation)]
            (b"Tr", [v]) => self.now.mode = *v as i64,
            (b"Tm", _) => {
                if let Ok(m) = Matrix::try_from(n) {
                    (self.text, self.line) = (m, m);
                }
            }
            (b"Td", [x, y]) => self.down(*x, *y),
            (b"TD", [x, y]) => {
                self.now.lead = -y;
                self.down(*x, *y);
            }
            (b"T*", _) => self.down(0.0, -self.now.lead),
            (b"Tj" | b"'" | b"\"" | b"TJ", _) => self.shows(op, held, &n, range),
            (b"g" | b"rg" | b"k", _) => {
                let fill = written();
                self.now.space = Default::default();
                self.ink(|i| (i.fill, i.rgb) = (fill, mixed(&n).map_or(i.rgb, pack)));
            }
            (b"cs", _) => {
                let fill = written();
                self.now.space = (fill.clone(), held.first().and_then(Obj::name).unwrap_or_default().to_vec());
                self.ink(|i| (i.fill, i.rgb) = (fill, 0));
            }
            (b"sc" | b"scn", _) => {
                let (chosen, space) = self.now.space.clone();
                let rgb = if held.last().and_then(Obj::name).is_some() { 0 } else { pack(self.walk.tint(self.resources, &space, &n)) };
                let fill = [chosen, b" ".to_vec(), written()].concat();
                self.ink(|i| (i.fill, i.rgb) = (fill, rgb));
            }
            (b"G" | b"RG" | b"K", _) => {
                self.now.strokes = Vec::new();
                self.now.stroke = mixed(&n).map_or(self.now.stroke, pack);
            }
            (b"CS", _) => {
                self.now.strokes = held.first().and_then(Obj::name).unwrap_or_default().to_vec();
                self.now.stroke = 0;
            }
            (b"SC" | b"SCN", _) => {
                let named = held.last().and_then(Obj::name).is_some();
                self.now.stroke = if named { 0 } else { pack(self.walk.tint(self.resources, &self.now.strokes, &n)) };
            }
            (b"gs", _) => {
                if let Some(name) = held.last().and_then(Obj::name) {
                    let states = self.walk.doc.dict_at(self.resources, "ExtGState");
                    let state = self.walk.doc.dict_at(&states, &String::from_utf8_lossy(name));
                    if let Some(v) = self.walk.doc.at(&state, "LW").number() {
                        self.now.pen = v;
                    }
                    self.ink(|i| {
                        i.states.retain(|s| s != name);
                        i.states.push(name.to_vec());
                    });
                }
            }
            (b"m", [x, y]) => {
                self.path.close();
                self.path.point(at(self.now.at, *x, *y));
            }
            (b"l", [x, y]) => self.path.point(at(self.now.at, *x, *y)),
            (b"c" | b"v" | b"y", _) => {
                self.path.curved = true;
                for p in n.chunks_exact(2) {
                    self.path.point(at(self.now.at, p[0], p[1]));
                }
            }
            (b"re", [x, y, w, h]) => {
                self.path.close();
                self.path.parts.push(boxed(self.now.at, [x.min(x + w), y.min(y + h), x.max(x + w), y.max(y + h)]));
            }
            (b"W" | b"W*", _) => self.clips = true,
            (b"n", _) => self.paint(&range, false, false),
            (b"S" | b"s", _) => self.paint(&range, false, true),
            (b"f" | b"F" | b"f*", _) => self.paint(&range, true, false),
            (b"B" | b"B*" | b"b" | b"b*", _) => self.paint(&range, true, true),
            (b"sh", _) => self.drawn(range, None, false),
            (b"BMC" | b"BDC", _) => self.opened(held, range),
            (b"EMC", _) => self.tag = self.tags.pop().unwrap_or(self.tag),
            (b"Do", _) => {
                let id = held.last().and_then(Obj::name).and_then(|n| self.objects.get(&String::from_utf8_lossy(n))).and_then(Obj::id);
                if let Some(id) = id {
                    let object = self.walk.doc.get(id);
                    let Some(dict) = object.dict() else { return };
                    if dict.is("Subtype", "Image") {
                        self.drawn(range, Some(id), true);
                    } else if dict.is("Subtype", "Form") {
                        self.form(id, dict, range);
                    }
                }
            }
            _ => {}
        }
    }

    fn opened(&mut self, held: &[Obj], range: Range<usize>) {
        let doc = self.walk.doc;
        let listed = |name: &[u8]| doc.dict_at(&doc.dict_at(self.resources, "Properties"), &String::from_utf8_lossy(name));
        let told = match held.last() {
            Some(Obj::Dict(d)) => d.clone(),
            Some(Obj::Name(name)) if held.len() > 1 => listed(name),
            _ => Dict::new(),
        };
        let tag = Tag {
            scope: self.scope,
            range,
            number: told.get("MCID").and_then(Obj::int),
            says: doc.at(&told, "ActualText").string().map(decode_text),
            above: self.tag,
            artifact: held.first().and_then(Obj::name) == Some(b"Artifact"),
        };
        self.walk.out.tags.push(tag);
        self.tags.push(self.tag);
        self.tag = Some(self.walk.out.tags.len() - 1);
    }

    fn shows(&mut self, op: &[u8], held: &[Obj], n: &[f64], range: Range<usize>) {
        if matches!(op, b"'" | b"\"") {
            if let [word, letter, ..] = n {
                (self.now.word, self.now.letter) = (*word, *letter);
            }
            self.down(0.0, -self.now.lead);
        }
        let start = self.text;
        let (mut text, mut along) = (self.text, 0.0);
        if op == b"TJ" {
            let down = self.now.font.is_some_and(|f| self.walk.out.fonts[f].font.down);
            for (part, value) in held.last().and_then(Obj::array).unwrap_or_default().iter().enumerate() {
                if let Some(s) = value.string() {
                    self.walk.show(s, part, &self.now, (&mut text, &mut along), self.tag);
                } else if let Some(v) = value.number() {
                    let by = -v / 1000.0 * self.now.size;
                    let (x, y) = if down { (0.0, by) } else { (by * self.now.across, 0.0) };
                    text = times([1.0, 0.0, 0.0, 1.0, x, y], text);
                    along += x + y;
                }
            }
        } else if let Some(s) = held.last().and_then(Obj::string) {
            self.walk.show(s, 0, &self.now, (&mut text, &mut along), self.tag);
        }
        self.text = text;
        let Some(font) = self.now.font else { return };
        let now = &self.now;
        self.walk.out.shows.push(Show {
            scope: self.scope, range, begin: self.begin, level: self.level, op: op.to_vec(), font, name: now.name.clone(), size: now.size, across: now.across, letter: now.letter,
            word: now.word, rise: now.rise, mode: now.mode, stroke: now.stroke, pen: now.pen, ink: Rc::clone(&now.ink), text: start, after: text, line: self.line, at: now.at, clip: now.clip,
        });
    }

    fn form(&mut self, id: Id, dict: &Dict, range: Range<usize>) {
        if self.depth > 12 {
            return;
        }
        let doc = self.walk.doc;
        let own = Matrix::try_from(doc.numbers_at(dict, "Matrix")).unwrap_or(SAME);
        let resources = if dict.has("Resources") { opened(doc, doc.dict_at(dict, "Resources")) } else { self.resources.clone() };
        let data = self.walk.forms.entry(id).or_insert_with(|| Rc::new(doc.data(id, Decode::General).unwrap_or_default())).clone();
        let mut now = self.now.clone();
        self.walk.out.levels.push(Level { scope: self.scope, range, above: Some(self.level), at: now.at, clip: now.clip });
        now.at = times(own, now.at);
        if let Ok(area) = Area::try_from(doc.numbers_at(dict, "BBox")) {
            now.clip = common(now.clip, boxed(now.at, [area[0].min(area[2]), area[1].min(area[3]), area[0].max(area[2]), area[1].max(area[3])]));
        }
        let level = self.walk.out.levels.len() - 1;
        self.walk.out.scopes.push(Scope { data, resources, form: Some((id, self.scope)), level });
        let index = self.walk.out.scopes.len() - 1;
        self.walk.scope(index, now, self.tag, self.depth + 1);
    }
}

impl Trace {
    /// Whether `level` is `other` or stands in it.
    #[must_use]
    pub fn within(&self, mut level: usize, other: usize) -> bool {
        loop {
            if level == other {
                return true;
            }
            match self.levels[level].above {
                Some(above) => level = above,
                None => return false,
            }
        }
    }

    /// The number the document's structure knows a letter by.
    #[must_use]
    pub fn number(&self, glyph: &Glyph) -> Option<(usize, i64)> {
        let mut tag = glyph.tag;
        while let Some(t) = tag {
            if let Some(n) = self.tags[t].number {
                return Some((self.tags[t].scope, n));
            }
            tag = self.tags[t].above;
        }
        None
    }

    /// The innermost tag that says what its letters are.
    #[must_use]
    pub fn told(&self, glyph: &Glyph) -> Option<usize> {
        let mut tag = glyph.tag;
        while let Some(t) = tag {
            if self.tags[t].says.is_some() {
                return Some(t);
            }
            tag = self.tags[t].above;
        }
        None
    }
}
