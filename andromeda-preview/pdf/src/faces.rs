//! The font of this computer that comes nearest to one of a file: the same one when it is here, else the one whose
//! letters are as wide.

use crate::cut::{self, LETTERS, Match, Shape, Shapes};
use crate::doc::Doc;
use crate::encoding::{Face, Kind};
use crate::fonts::Font;
use crate::legacy::{self, Keys};
use crate::object::Obj;
use pango::prelude::*;
use std::cell::RefCell;
use std::collections::HashMap;

const SAMPLE: &str = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

/// What to write with when the file's own font cannot.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum StandIn {
    /// One of the fonts every program has: nothing goes into the file.
    Standard,
    /// A family of this computer.
    Installed(String),
}

fn plain(name: &str) -> String {
    name.chars().filter(char::is_ascii_alphanumeric).map(|c| c.to_ascii_lowercase()).collect()
}

/// The width of each letter of the sample at 1 point, or nothing when the family lacks one.
fn widths(layout: &pango::Layout, family: &str, face: &Face) -> Option<Vec<f64>> {
    const SIZE: f64 = 100.0;
    let mut description = pango::FontDescription::new();
    description.set_family(family);
    description.set_weight(if face.bold { pango::Weight::Bold } else { pango::Weight::Normal });
    description.set_style(if face.italic { pango::Style::Italic } else { pango::Style::Normal });
    description.set_absolute_size(SIZE * f64::from(pango::SCALE));
    layout.set_font_description(Some(&description));
    if layout.unknown_glyphs_count() > 0 {
        return None;
    }
    let units = f64::from(pango::SCALE) * SIZE;
    Some((0i32..).zip(SAMPLE.chars()).map(|(i, _)| f64::from(layout.index_to_pos(i).width()) / units).collect())
}

struct Family {
    name: String,
    kind: Kind,
    /// It can stand in for a font of another name.
    general: bool,
}

/// Not letters that are pictures, handwriting, or the fonts most systems have for one script each.
fn general(name: &str) -> bool {
    const NOTO: [&str; 6] = ["notosans", "notoserif", "notosansmono", "notomono", "notosansdisplay", "notoserifdisplay"];
    const SPECIAL: [&str; 10] = ["d050000l", "symbol", "dingbat", "emoji", "icon", "z003", "chancery", "script", "cursive", "math"];
    let name = plain(name);
    (!name.starts_with("noto") || NOTO.contains(&name.as_str())) && !SPECIAL.iter().any(|w| name.contains(w))
}

/// A face of this computer to write with beside a font of a file.
#[derive(Clone, Debug)]
pub(crate) struct Twin {
    /// The space between its letters, at size 1.
    pub apart: f64,
    pub family: String,
    pub weight: pango::Weight,
    pub stretch: pango::Stretch,
    pub italic: bool,
    /// How much larger it has to be set to look as large.
    pub fit: f64,
}

/// Which signs of Chinese writing a font has, or none.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Signs {
    None,
    Chinese,
    Japanese,
    Korean,
}

struct Here {
    context: pango::Context,
    families: Vec<Family>,
    layout: pango::Layout,
    measured: HashMap<(usize, bool, bool), Option<Vec<f64>>>,
    /// By name and by how wide the letters are: many fonts are called "F1".
    found: HashMap<Key, StandIn>,
    twins: HashMap<(Key, bool), Option<Twin>>,
}

type Key = (String, bool, bool, i64);

fn key(font: &Font) -> Key {
    #[allow(clippy::cast_possible_truncation)]
    let all = (font.told().values().sum::<f64>() * 100.0).round() as i64;
    (font.face.family.clone(), font.face.bold, font.face.italic, all)
}

/// The outlines a face of this computer has for `letters`.
fn outlines(context: &pango::Context, description: &pango::FontDescription, letters: impl Iterator<Item = char>, alone: bool) -> Shapes {
    const SIZE: f64 = 100.0;
    let mut out = Shapes::new();
    let Ok(surface) = cairo::RecordingSurface::create(cairo::Content::Alpha, None) else { return out };
    let Ok(cr) = cairo::Context::new(&surface) else { return out };
    cr.set_tolerance(0.05);
    let layout = pango::Layout::new(context);
    let mut description = description.clone();
    description.set_absolute_size(SIZE * f64::from(pango::SCALE));
    layout.set_font_description(Some(&description));
    let list = pango::AttrList::new();
    list.insert(pango::AttrInt::new_fallback(!alone));
    layout.set_attributes(Some(&list));
    for c in letters {
        layout.set_text(c.encode_utf8(&mut [0; 4]));
        if layout.unknown_glyphs_count() > 0 {
            continue;
        }
        cr.new_path();
        cr.move_to(0.0, 0.0);
        if let Some(line) = layout.line_readonly(0) {
            pangocairo::functions::layout_line_path(&cr, &line);
        }
        let Ok(path) = cr.copy_path_flat() else { continue };
        let mut rounds: Vec<Vec<(f64, f64)>> = Vec::new();
        for part in path.iter() {
            match part {
                cairo::PathSegment::MoveTo(p) => rounds.push(vec![(p.0 / SIZE, -p.1 / SIZE)]),
                cairo::PathSegment::LineTo(p) => rounds.last_mut().into_iter().for_each(|r| r.push((p.0 / SIZE, -p.1 / SIZE))),
                _ => {}
            }
        }
        rounds.retain(|r| r.len() > 2);
        out.insert(c, Shape { wide: f64::from(layout.extents().1.width()) / f64::from(pango::SCALE) / SIZE, rounds });
    }
    out
}

/// Letters that stand alone in one shape in every font for Nepali.
const NEPALI: &str = "कमनतरसलपगवबजहचयभदटठ";

/// The letter by which a font shows `c`: another one in the fonts from before Unicode.
fn code(font: &Font, c: char, keys: Option<Keys>) -> Option<char> {
    let Some(keys) = keys else { return font.has(c).then_some(c) };
    let codes = legacy::write(c.encode_utf8(&mut [0; 4]), keys, |k| font.has(k))?;
    let mut codes = codes.chars();
    codes.next().filter(|_| codes.next().is_none())
}

fn writes_nepali(family: &str) -> bool {
    let name = plain(family);
    ["devanagari", "mangal", "kalimati", "lohitnepali", "madan", "kokila", "aparajita", "utsaah", "nirmala"].iter().any(|w| name.contains(w))
}

fn signs(font: &Font) -> Signs {
    let told = font.told();
    let some = |from: char, to: char| told.keys().filter(|c| (from..=to).contains(c)).count();
    if some('\u{ac00}', '\u{d7a3}') > 0 {
        Signs::Korean
    } else if some('\u{3041}', '\u{30fa}') > 0 && font.face.known() != Some(Kind::Serif) || some('\u{3041}', '\u{30fa}') > 3 {
        Signs::Japanese
    } else if some('\u{4e00}', '\u{9fff}') > 0 {
        Signs::Chinese
    } else {
        Signs::None
    }
}

impl Here {
    fn new() -> Self {
        let map = pangocairo::FontMap::default();
        let context = unfitted();
        let layout = pango::Layout::new(&context);
        let list = pango::AttrList::new();
        list.insert(pango::AttrFontFeatures::new("liga=0, clig=0, kern=0"));
        list.insert(pango::AttrInt::new_fallback(false));
        layout.set_attributes(Some(&list));
        layout.set_text(SAMPLE);
        let mut families: Vec<Family> = map
            .list_families()
            .iter()
            .map(|f| {
                let name = f.name().to_string();
                let kind = if f.is_monospace() { Kind::Mono } else { Face { family: name.clone(), ..Face::default() }.kind() };
                Family { general: general(&name), name, kind }
            })
            .collect();
        families.sort_by(|a, b| a.name.cmp(&b.name));
        Self { context, families, layout, measured: HashMap::new(), found: HashMap::new(), twins: HashMap::new() }
    }

    fn find(&mut self, font: &Font) -> StandIn {
        /// The mean difference, in ems, up to which two fonts read as one.
        const TWINS: f64 = 0.004;
        let face = &font.face;
        let wanted = plain(&face.family);
        if let Some(f) = self.families.iter().find(|f| plain(&f.name) == wanted) {
            return StandIn::Installed(f.name.clone());
        }
        let told = font.told();
        let known: Vec<(usize, f64)> = SAMPLE.chars().enumerate().filter_map(|(i, c)| Some((i, *told.get(&c)?))).collect();
        if known.len() < 8 {
            return StandIn::Standard;
        }
        let off = |has: &dyn Fn(usize) -> f64| known.iter().map(|(i, w)| (has(*i) - w).abs()).sum::<f64>() / known.len() as f64;
        let standard = Font::standard(face);
        let sample: Vec<char> = SAMPLE.chars().collect();
        let mut best = (off(&|i| standard.width(sample[i]).unwrap_or(0.0)), StandIn::Standard);
        if best.0 <= TWINS {
            return StandIn::Standard;
        }
        for (i, family) in self.families.iter().enumerate() {
            if !family.general || family.kind != face.kind() {
                continue;
            }
            let measured =
                self.measured.entry((i, face.bold, face.italic)).or_insert_with(|| widths(&self.layout, &family.name, face));
            if let Some(w) = measured {
                let off = off(&|i| w[i]);
                // Into the file only for a gain that shows.
                if off + 0.004 < best.0 || (off < best.0 && best.1 != StandIn::Standard) {
                    best = (off, StandIn::Installed(family.name.clone()));
                }
            }
        }
        best.1
    }

    /// The face whose letters look most like those of `font`.
    fn twin(&mut self, doc: &Doc, font: &Font, resource: &Obj, keys: Option<Keys>, nepali: bool) -> Option<Twin> {
        /// So many families are looked at closely, the ones with the nearest widths.
        const CLOSE: usize = 6;
        const SIGNS: usize = 12;
        let held = doc.resolve(resource);
        let some = |fits: &dyn Fn(char) -> bool| {
            let mut all: Vec<char> = font.told().into_keys().filter(|c| fits(*c) && font.has(*c)).collect();
            all.sort_unstable();
            let step = (all.len() / SIGNS).max(1);
            all.into_iter().step_by(step).take(SIGNS).collect::<Vec<char>>()
        };
        let own = |letters: Vec<char>| Some(crate::fonts::shapes(doc, held.dict()?, font, letters.into_iter())).filter(|s| s.len() > 2);
        let italic = font.face.italic;
        if nepali {
            let codes: HashMap<char, char> = NEPALI.chars().filter_map(|c| Some((c, code(font, c, keys)?))).collect();
            let shapes = own(codes.values().copied().collect())?;
            let own: Shapes = codes.iter().filter_map(|(c, code)| Some((*c, shapes.get(code)?.clone()))).collect();
            let near: Vec<usize> = (0..self.families.len()).filter(|i| writes_nepali(&self.families[*i].name)).collect();
            return self.best(&own, &near, italic, true);
        }
        let signs = signs(font);
        let letters = if signs == Signs::None { LETTERS.chars().collect() } else { some(&|c| matches!(c, '\u{4e00}'..='\u{9fff}' | '\u{ac00}'..='\u{d7a3}')) };
        let Some(own) = own(letters) else {
            // It has letters of another script only: those tell how large and dark the Latin ones have to be.
            let own = own(some(&|c| c.is_alphabetic() && !c.is_ascii()))?;
            let name = if font.face.kind() == Kind::Serif { "notoserif" } else { "notosans" };
            let near: Vec<usize> = self.families.iter().position(|f| plain(&f.name) == name).into_iter().collect();
            return self.best(&own, &near, italic, false);
        };
        let italic = italic || cut::leans(&own);
        let kind = font.face.known().or_else(|| cut::feet(&own).filter(|f| *f || !italic).map(|f| if f { Kind::Serif } else { Kind::Sans }));
        let kind = kind.unwrap_or_else(|| font.face.kind());
        let wanted = plain(&font.face.family);
        let near: Vec<usize> = match (self.families.iter().position(|f| plain(&f.name) == wanted), signs) {
            (Some(same), _) => vec![same],
            (None, Signs::None) => self.nearest(&own, kind, italic, CLOSE),
            (None, _) => self.of_signs(signs, kind),
        };
        self.best(&own, &near, italic, true)
    }

    fn best(&self, own: &Shapes, near: &[usize], italic: bool, alone: bool) -> Option<Twin> {
        let mut best: Option<(Match, Twin)> = None;
        for family in near {
            let name = &self.families[*family].name;
            for description in self.styles(name, italic) {
                let Some(found) = cut::compare(own, &outlines(&self.context, &description, own.keys().copied(), alone)) else { continue };
                if best.as_ref().is_none_or(|b| found.off < b.0.off) {
                    best = Some((found, Twin { family: name.clone(), weight: description.weight(), stretch: description.stretch(), italic, fit: found.fit, apart: found.apart }));
                }
            }
        }
        best.map(|b| b.1)
    }

    /// The faces of a family that lean or stand as wanted.
    fn styles(&self, family: &str, italic: bool) -> Vec<pango::FontDescription> {
        let map = pangocairo::FontMap::default();
        let faces = map.list_families().iter().find(|f| f.name() == family).map(pango::prelude::FontFamilyExt::list_faces).unwrap_or_default();
        // Hairlines are for posters.
        let fits = |d: &pango::FontDescription| !matches!(d.weight(), pango::Weight::Thin | pango::Weight::Ultralight);
        let all: Vec<pango::FontDescription> = faces.iter().filter(|f| !f.is_synthesized()).map(pango::prelude::FontFaceExt::describe).filter(fits).collect();
        let some: Vec<_> = all.iter().filter(|d| (d.style() != pango::Style::Normal) == italic).cloned().collect();
        if some.is_empty() { all } else { some }
    }

    fn nearest(&mut self, own: &Shapes, kind: Kind, italic: bool, many: usize) -> Vec<usize> {
        let face = Face { italic, ..Face::default() };
        let sample: Vec<char> = SAMPLE.chars().collect();
        let mut all: Vec<(f64, usize)> = Vec::new();
        for (i, family) in self.families.iter().enumerate().filter(|(_, f)| f.general && f.kind == kind && !plain(&f.name).ends_with("display")) {
            let Some(wide) = self.measured.entry((i, false, italic)).or_insert_with(|| widths(&self.layout, &family.name, &face)) else { continue };
            let both: Vec<(f64, f64)> = sample.iter().zip(wide.iter()).filter_map(|(c, w)| Some((own.get(c)?.wide, *w))).collect();
            let (a, b) = both.iter().fold((0.0, 0.0), |n, w| (n.0 + w.0, n.1 + w.1));
            if a > 0.0 && b > 0.0 {
                all.push((both.iter().map(|w| (w.0 - w.1 * a / b).abs()).sum::<f64>(), i));
            }
        }
        all.sort_by(|a, b| a.0.total_cmp(&b.0));
        all.into_iter().take(many).map(|a| a.1).collect()
    }

    /// The families for Chinese, Japanese or Korean.
    fn of_signs(&self, signs: Signs, kind: Kind) -> Vec<usize> {
        let place = match signs {
            Signs::Japanese => "jp",
            Signs::Korean => "kr",
            _ => "sc",
        };
        let kind = if kind == Kind::Serif { "serif" } else { "sans" };
        let fits = |f: &Family, kind: &str| {
            let name = plain(&f.name);
            ["cjk", "sourcehan"].iter().any(|w| name.contains(w)) && name.contains(kind) && name.ends_with(place) && !name.contains("mono")
        };
        let found = |kind: &str| self.families.iter().enumerate().filter(|(_, f)| fits(f, kind)).map(|f| f.0).collect::<Vec<_>>();
        Some(found(kind)).filter(|f| !f.is_empty()).unwrap_or_else(|| found("sans"))
    }
}

thread_local!(static HERE: RefCell<Option<Here>> = const { RefCell::new(None) });

/// The face to write with beside a font that is in the file, by how its letters look.
pub(crate) fn twin(doc: &Doc, font: &Font, resource: &Obj, keys: Option<Keys>, nepali: bool) -> Option<Twin> {
    HERE.with_borrow_mut(|here| {
        let here = here.get_or_insert_with(Here::new);
        let key = (key(font), nepali);
        if let Some(known) = here.twins.get(&key) {
            return known.clone();
        }
        let found = here.twin(doc, font, resource, keys, nepali);
        here.twins.insert(key, found.clone());
        found
    })
}

/// The stand-in for a font of a file.
#[must_use]
pub fn stand_in(font: &Font) -> StandIn {
    HERE.with_borrow_mut(|here| {
        let here = here.get_or_insert_with(Here::new);
        let key = key(font);
        if let Some(known) = here.found.get(&key) {
            return known.clone();
        }
        let found = here.find(font);
        here.found.insert(key, found.clone());
        found
    })
}

/// Letters as they are drawn, not fitted to pixels: a page has none. `FreeType` also fits them with
/// data that all threads share, and falls over when two of them do it at once.
pub(crate) fn unfitted() -> pango::Context {
    let context = pangocairo::FontMap::default().create_context();
    let mut options = cairo::FontOptions::new().expect("a few numbers");
    options.set_hint_style(cairo::HintStyle::None);
    options.set_hint_metrics(cairo::HintMetrics::Off);
    pangocairo::functions::context_set_font_options(&context, Some(&options));
    context
}
