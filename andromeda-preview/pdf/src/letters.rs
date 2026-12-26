//! Every letter a page shows: what it says, where it stands, and with which font, size and colour. The page contents
//! are followed as a reader follows them, forms and boxes included.

use crate::doc::{Doc, Page};
use crate::fonts::Font;
use crate::object::{Dict, Id, Obj, Parser, Token};
use crate::placed::{Matrix, contents, inherited, times};
use crate::qpdf::Decode;
use std::collections::HashMap;
use std::rc::Rc;

/// A font as the page uses it.
#[derive(Clone, Debug)]
pub struct Used {
    pub font: Rc<Font>,
    /// What a resource list needs to use it too.
    pub resource: Obj,
}

#[derive(Clone, Debug)]
pub struct Letter {
    /// Which of [`Letters::fonts`].
    pub font: usize,
    pub code: u32,
    /// Where it stands on its line, in points from the top left of the page as it shows.
    pub x: f64,
    pub y: f64,
    /// To where the next one stands.
    pub dx: f64,
    pub dy: f64,
    pub size: f64,
    /// 0xRRGGBB.
    pub rgb: u32,
    /// Drawn without ink, as the words over a scan.
    pub hidden: bool,
}

#[derive(Clone, Debug, Default)]
pub struct Letters {
    pub fonts: Vec<Used>,
    pub all: Vec<Letter>,
    /// Where the letters of each box or typed word begin in `all`.
    pub marks: Vec<usize>,
}

impl Letters {
    #[must_use]
    pub fn says(&self, letter: &Letter) -> &str {
        self.fonts[letter.font].font.says(letter.code).unwrap_or("\u{fffd}")
    }

    /// [`Font::draws`] of a letter.
    #[must_use]
    pub fn draws(&self, letter: &Letter) -> Option<&str> {
        self.fonts[letter.font].font.draws(letter.code)
    }
}

const SAME: Matrix = [1.0, 0.0, 0.0, 1.0, 0.0, 0.0];
/// More on one page is nothing a person reads.
const MOST: usize = 200_000;

/// The letters of a page, those of its boxes and typed words last.
#[must_use]
pub fn letters(doc: &Doc, page: &Page) -> Letters {
    let mut walk = Walk { doc, page: *page, out: Letters::default(), known: HashMap::new(), forms: HashMap::new(), left: 3_000_000 };
    let object = doc.get(page.id);
    let Some(dict) = object.dict() else { return walk.out };
    let resources = inherited(doc, dict, "Resources");
    walk.contents(&contents(doc, dict), &resources, State::new(SAME), 0);
    for mark in doc.at(dict, "Annots").array().unwrap_or_default() {
        let mark = doc.resolve(mark);
        let Some(mark) = mark.dict() else { continue };
        if !(mark.is("Subtype", "Widget") || mark.is("Subtype", "FreeText")) || doc.at(mark, "F").int().unwrap_or(0) & 2 != 0 {
            continue;
        }
        let looks = doc.dict_at(mark, "AP");
        let state = doc.at(mark, "AS").name().map(|n| String::from_utf8_lossy(n).into_owned());
        let look = match looks.get("N") {
            Some(Obj::Ref(id)) if matches!(doc.get(*id), Obj::Stream(_)) => Some(*id),
            Some(_) => state.and_then(|s| doc.dict_at(&looks, "N").get(&s).and_then(Obj::id)),
            None => None,
        };
        let (Some(id), Ok(rect)) = (look, <[f64; 4]>::try_from(doc.numbers_at(mark, "Rect"))) else { continue };
        let form = doc.get(id);
        let Some(form) = form.dict() else { continue };
        let Ok(b) = <[f64; 4]>::try_from(doc.numbers_at(form, "BBox")) else { continue };
        let m = Matrix::try_from(doc.numbers_at(form, "Matrix")).unwrap_or(SAME);
        // The box of the look as its matrix turns it goes onto the place of the mark.
        let corners = [(b[0], b[1]), (b[2], b[1]), (b[0], b[3]), (b[2], b[3])].map(|(x, y)| (m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]));
        let least = |f: fn(&(f64, f64)) -> f64| corners.iter().map(f).fold(f64::MAX, f64::min);
        let most = |f: fn(&(f64, f64)) -> f64| corners.iter().map(f).fold(f64::MIN, f64::max);
        let (x0, y0, x1, y1) = (least(|c| c.0), least(|c| c.1), most(|c| c.0), most(|c| c.1));
        if x1 <= x0 || y1 <= y0 {
            continue;
        }
        let (sx, sy) = ((rect[2] - rect[0]).abs() / (x1 - x0), (rect[3] - rect[1]).abs() / (y1 - y0));
        let place = [sx, 0.0, 0.0, sy, rect[0].min(rect[2]) - x0 * sx, rect[1].min(rect[3]) - y0 * sy];
        walk.out.marks.push(walk.out.all.len());
        walk.form(id, &State::new(place), &resources, 0);
    }
    walk.out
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
    rgb: [f64; 3],
    /// How many values a colour has when its space is one that says so.
    space: Option<Vec<u8>>,
}

impl State {
    const fn new(at: Matrix) -> Self {
        Self { at, font: None, size: 1.0, letter: 0.0, word: 0.0, across: 1.0, lead: 0.0, rise: 0.0, mode: 0, rgb: [0.0; 3], space: None }
    }
}

struct Walk<'a> {
    doc: &'a Doc,
    page: Page,
    out: Letters,
    known: HashMap<Id, usize>,
    forms: HashMap<Id, Rc<Vec<u8>>>,
    /// Operators still to follow: a hostile file can nest forms without end.
    left: usize,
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

impl Walk<'_> {
    fn font(&mut self, resources: &Dict, name: &str) -> Option<usize> {
        let fonts = self.doc.dict_at(resources, "Font");
        let given = fonts.get(name)?;
        if let Some(known) = given.id().and_then(|id| self.known.get(&id)) {
            return Some(*known);
        }
        let font = Rc::new(Font::read(self.doc, self.doc.resolve(given).dict()?));
        self.out.fonts.push(Used { font, resource: given.clone() });
        let index = self.out.fonts.len() - 1;
        if let Some(id) = given.id() {
            self.known.insert(id, index);
        }
        Some(index)
    }

    /// A colour of one ink of its own: how much of it, on white.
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

    fn show(&mut self, bytes: &[u8], now: &State, text: &mut Matrix) {
        let Some(index) = now.font else { return };
        let font = self.out.fonts[index].font.clone();
        for code in font.split(bytes) {
            if self.out.all.len() >= MOST {
                return;
            }
            let wide = font.wide(code);
            let extra = now.letter + if font.spaces(code) { now.word } else { 0.0 };
            let (tx, ty) = if font.down { (0.0, extra - now.size) } else { ((wide * now.size + extra) * now.across, 0.0) };
            let at = times([now.size * now.across, 0.0, 0.0, now.size, 0.0, now.rise], times(*text, now.at));
            *text = times([1.0, 0.0, 0.0, 1.0, tx, ty], *text);
            let after = times([1.0, 0.0, 0.0, 1.0, 0.0, now.rise], times(*text, now.at));
            // Of a line that runs down, the point is above the middle of the letter.
            let (left, below) = if font.down { (-wide / 2.0, -0.88) } else { (0.0, 0.0) };
            let (left, below) = (left * at[0] + below * at[2], left * at[1] + below * at[3]);
            let (x, y) = self.page.to_shown(at[4] + left, at[5] + below);
            let after = [0.0, 0.0, 0.0, 0.0, after[4] + left, after[5] + below];
            let (nx, ny) = self.page.to_shown(after[4], after[5]);
            let size = at[2].hypot(at[3]) * font.em.abs();
            if !(x.is_finite() && y.is_finite() && nx.is_finite() && ny.is_finite() && size.is_finite()) {
                continue;
            }
            self.out.all.push(Letter {
                font: index, code, x, y, dx: nx - x, dy: ny - y, size, rgb: pack(now.rgb), hidden: now.mode == 3 || now.mode == 7,
            });
        }
    }

    #[allow(clippy::too_many_lines)]
    fn contents(&mut self, data: &[u8], resources: &Dict, mut now: State, depth: usize) {
        let objects = self.doc.dict_at(resources, "XObject");
        let mut parser = Parser::new(data);
        let mut held: Vec<Obj> = Vec::new();
        let mut kept: Vec<State> = Vec::new();
        let (mut text, mut line) = (SAME, SAME);
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    held.push(v);
                    continue;
                }
                Token::Op(op) => op,
            };
            if self.left == 0 {
                return;
            }
            self.left -= 1;
            let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
            let down = |by: (f64, f64), line: &mut Matrix, text: &mut Matrix| {
                *line = times([1.0, 0.0, 0.0, 1.0, by.0, by.1], *line);
                *text = *line;
            };
            match (op.as_slice(), n.as_slice()) {
                (b"q", _) if kept.len() < 512 => kept.push(now.clone()),
                (b"Q", _) => now = kept.pop().unwrap_or(now),
                (b"cm", _) => {
                    if let Ok(m) = Matrix::try_from(n) {
                        now.at = times(m, now.at);
                    }
                }
                (b"BT", _) => (text, line) = (SAME, SAME),
                (b"Tf", [.., size]) => {
                    now.size = *size;
                    if let Some(name) = held.first().and_then(Obj::name) {
                        now.font = self.font(resources, &String::from_utf8_lossy(name));
                    }
                }
                (b"Tc", [v]) => now.letter = *v,
                (b"Tw", [v]) => now.word = *v,
                (b"Tz", [v]) => now.across = v / 100.0,
                (b"TL", [v]) => now.lead = *v,
                (b"Ts", [v]) => now.rise = *v,
                #[allow(clippy::cast_possible_truncation)]
                (b"Tr", [v]) => now.mode = *v as i64,
                (b"Tm", _) => {
                    if let Ok(m) = Matrix::try_from(n) {
                        (text, line) = (m, m);
                    }
                }
                (b"Td", [x, y]) => down((*x, *y), &mut line, &mut text),
                (b"TD", [x, y]) => {
                    now.lead = -y;
                    down((*x, *y), &mut line, &mut text);
                }
                (b"T*", _) => down((0.0, -now.lead), &mut line, &mut text),
                (b"Tj" | b"'" | b"\"", _) => {
                    if op != b"Tj" {
                        if let [word, letter, ..] = n.as_slice() {
                            (now.word, now.letter) = (*word, *letter);
                        }
                        down((0.0, -now.lead), &mut line, &mut text);
                    }
                    if let Some(s) = held.last().and_then(Obj::string) {
                        self.show(s, &now, &mut text);
                    }
                }
                (b"TJ", _) => {
                    let vertical = now.font.is_some_and(|f| self.out.fonts[f].font.down);
                    for part in held.last().and_then(Obj::array).unwrap_or_default() {
                        if let Some(s) = part.string() {
                            self.show(s, &now, &mut text);
                        } else if let Some(v) = part.number() {
                            let by = -v / 1000.0 * now.size;
                            let (x, y) = if vertical { (0.0, by) } else { (by * now.across, 0.0) };
                            text = times([1.0, 0.0, 0.0, 1.0, x, y], text);
                        }
                    }
                }
                (b"g" | b"rg" | b"k", _) => {
                    now.space = None;
                    now.rgb = mixed(&n).unwrap_or(now.rgb);
                }
                (b"cs", _) => {
                    now.space = held.first().and_then(Obj::name).map(<[u8]>::to_vec);
                    now.rgb = [0.0; 3];
                }
                (b"sc" | b"scn", _) => {
                    let space = now.space.clone().unwrap_or_default();
                    now.rgb = if held.last().and_then(Obj::name).is_some() { [0.0; 3] } else { self.tint(resources, &space, &n) };
                }
                (b"Do", _) => {
                    let id = held.last().and_then(Obj::name).and_then(|n| objects.get(&String::from_utf8_lossy(n))).and_then(Obj::id);
                    if let Some(id) = id
                        && self.doc.get(id).dict().is_some_and(|d| d.is("Subtype", "Form"))
                    {
                        self.form(id, &now, resources, depth + 1);
                    }
                }
                (b"ID", _) => {
                    // A picture inside the contents: over its bytes to the end mark.
                    let from = parser.at();
                    let end = data[from..].windows(4).position(|w| {
                        w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric()
                    });
                    parser.seek(end.map_or(data.len(), |e| from + e + 3));
                }
                _ => {}
            }
            held.clear();
        }
    }

    fn form(&mut self, id: Id, now: &State, above: &Dict, depth: usize) {
        if depth > 12 {
            return;
        }
        let object = self.doc.get(id);
        let Some(dict) = object.dict() else { return };
        let own = Matrix::try_from(self.doc.numbers_at(dict, "Matrix")).unwrap_or(SAME);
        let resources = if dict.has("Resources") { self.doc.dict_at(dict, "Resources") } else { above.clone() };
        let doc = self.doc;
        let data = self.forms.entry(id).or_insert_with(|| Rc::new(doc.data(id, Decode::General).unwrap_or_default())).clone();
        let state = State { at: times(own, now.at), ..now.clone() };
        self.contents(&data, &resources, state, depth);
    }
}
