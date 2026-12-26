//! Finds the letters to write with: the font of the words around them, what else the file has of it, syllables the
//! page already shows, and only then the nearest font of this computer, whose letters go into the file.

use crate::doc::Doc;
use crate::edit::layout::{Layout, right_to_left, syllabic};
use crate::edit::trace::{Used, trace};
use crate::edit::write::Pen;
use crate::encoding::{Face, Kind};
use crate::faces::{StandIn, Twin, stand_in, twin};
use crate::fonts::Font;
use crate::legacy::{self, Keys};
use crate::near::Type;
use crate::object::{Id, Obj};
use pango::glib::translate::IntoGlib;
use std::collections::HashMap;
use std::rc::Rc;
use unicode_segmentation::UnicodeSegmentation;

/// A letter of a font at size 1: how far from the start of its syllable.
#[derive(Clone, Debug)]
pub struct Sign {
    pub code: u32,
    pub x: f64,
    pub y: f64,
    /// How large it is drawn next to the letters around it.
    pub scale: f64,
}

/// A syllable, or a run of letters that were shaped together, ready to draw.
#[derive(Clone)]
pub struct Made {
    pub pen: Pen,
    pub signs: Vec<Sign>,
    pub wide: f64,
    /// Set when the codes don't tell what it says.
    pub says: Option<String>,
    /// Where a caret can stand in it, from its start: before each syllable of its text and behind the last.
    pub stops: Vec<f64>,
    /// It comes from a font of this computer.
    pub stand_in: bool,
}

impl Made {
    /// Sets the letters of a run `by` further apart, when each has its own sign.
    pub fn spread(&mut self, by: f64) {
        if by.abs() < 1e-3 || self.says.is_some() || self.signs.len() + 1 != self.stops.len() {
            return;
        }
        let mut more = 0.0;
        for (sign, stop) in self.signs.iter_mut().zip(self.stops.iter_mut().skip(1)) {
            sign.x += more;
            *stop += more;
            more += by;
        }
        self.wide += more - by;
    }

    fn sized(&self, by: f64) -> Self {
        let mut out = self.clone();
        for sign in &mut out.signs {
            (sign.x, sign.y, sign.scale) = (sign.x * by, sign.y * by, sign.scale * by);
        }
        out.wide *= by;
        out.stops.iter_mut().for_each(|s| *s *= by);
        out
    }
}

/// One look of letters, and the page's font for it when it has one.
#[derive(Clone, Debug, PartialEq)]
pub struct Ink {
    pub look: Type,
    pub font: Option<usize>,
    /// Written with a font of this computer even where the file's has the letters.
    pub other: bool,
}

pub struct Case<'a> {
    layout: &'a Layout,
    /// Other parts of the page's fonts, from other pages.
    others: HashMap<usize, Vec<(Used, Option<Keys>)>>,
    /// What the page shows of each font, by what it says.
    shown: HashMap<(usize, String), Made>,
    /// Made with a font of this computer; a part for each font when it takes several, all from the same start.
    set: HashMap<(String, Family), Vec<Made>>,
    fits: HashMap<(usize, Family), f64>,
    /// What looks most like each font of the page, for Nepali and for the rest.
    twins: HashMap<(usize, bool), Option<Twin>>,
    /// Fonts whose codes say other letters than they draw.
    lies: Vec<bool>,
    /// Fonts as dark as a bold one, whatever their name says.
    heavy: Vec<bool>,
}

/// Fonts of this computer, the first that has a letter writes it.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
struct Family {
    name: String,
    kind: Kind,
    weight: i32,
    stretch: pango::Stretch,
    italic: bool,
}

impl Family {
    fn description(&self) -> pango::FontDescription {
        let mut out = pango::FontDescription::new();
        let generic = match self.kind {
            Kind::Sans => "sans-serif",
            Kind::Serif => "serif",
            Kind::Mono => "monospace",
        };
        out.set_family(&format!("{},{generic}", self.name));
        out.set_weight(weight(self.weight));
        out.set_stretch(self.stretch);
        out.set_style(if self.italic { pango::Style::Italic } else { pango::Style::Normal });
        out.set_absolute_size(LARGE * f64::from(pango::SCALE));
        out
    }
}

fn weight(number: i32) -> pango::Weight {
    use pango::Weight as W;
    let all = [W::Thin, W::Ultralight, W::Light, W::Semilight, W::Book, W::Normal, W::Medium, W::Semibold, W::Bold, W::Ultrabold, W::Heavy, W::Ultraheavy];
    all.into_iter().find(|w| w.into_glib() == number).unwrap_or(W::Normal)
}

pub(crate) fn plain_name(doc: &Doc, resource: &Obj) -> String {
    let font = doc.resolve(resource);
    let name = font.dict().map(|d| doc.at(d, "BaseFont")).and_then(|n| n.name().map(|n| String::from_utf8_lossy(n).into_owned())).unwrap_or_default();
    name.split_once('+').filter(|(tag, _)| tag.len() == 6).map_or(name.clone(), |(_, rest)| rest.to_owned())
}

fn heavy(doc: &Doc, resource: &Obj) -> bool {
    let font = doc.resolve(resource);
    let Some(told) = font.dict().map(|d| doc.dict_at(d, "FontDescriptor")) else { return false };
    let number = |key: &str| doc.at(&told, key).number().unwrap_or(0.0);
    number("StemV") >= 150.0 || number("FontWeight") >= 600.0
}

impl<'a> Case<'a> {
    #[must_use]
    pub fn new(doc: &Doc, layout: &'a Layout) -> Self {
        let mut shown: HashMap<(usize, String), Made> = HashMap::new();
        for letter in layout.blocks.iter().flat_map(|b| b.lines.iter().map(move |l| (b, l))).flat_map(|(b, l)| l.words.iter().flat_map(move |w| w.letters.iter().map(move |l| (b, l)))) {
            let (block, letter) = letter;
            let first = &layout.trace.glyphs[letter.glyphs[0]];
            let key = (first.font, letter.text.clone());
            if letter.text.trim().is_empty() || shown.contains_key(&key) || letter.glyphs.iter().any(|g| layout.trace.glyphs[*g].font != first.font) {
                continue;
            }
            let size = first.size();
            let glyphs = &layout.trace.glyphs;
            // Drawn twice for weight, it is still one letter.
            let again = |i: usize| letter.glyphs[..i].iter().any(|o| {
                let (o, g) = (&glyphs[*o], &glyphs[letter.glyphs[i]]);
                o.code == g.code && (o.m[4] - g.m[4]).hypot(o.m[5] - g.m[5]) < 0.12 * size
            });
            let signs: Vec<Sign> = letter
                .glyphs
                .iter()
                .enumerate()
                .filter(|(i, _)| !again(*i))
                .map(|(_, g)| {
                    let g = &layout.trace.glyphs[*g];
                    let (x, y) = crate::edit::layout::turned(block.turn, g.m[4], g.m[5]);
                    Sign { code: g.code, x: (x - letter.x0) / size, y: (y - letter.y) / size, scale: g.size() / size }
                })
                .collect();
            let says = (signs.len() > 1).then(|| letter.text.clone());
            let wide = (letter.x1 - letter.x0) / size;
            shown.insert(key, Made { pen: Pen::Page(first.font), signs, wide, says, stops: vec![0.0, wide], stand_in: false });
        }
        Self { layout, others: HashMap::new(), shown, set: HashMap::new(), fits: HashMap::new(), twins: HashMap::new(), lies: (0..layout.trace.fonts.len()).map(|f| layout.old[f].is_none() && layout.trace.fonts[f].font.lies()).collect(), heavy: layout.trace.fonts.iter().map(|f| heavy(doc, &f.resource)).collect() }
    }

    /// The same font as `index` in its other parts: a file that was put together has several.
    fn others(&mut self, doc: &Doc, index: usize) -> &[(Used, Option<Keys>)] {
        const PAGES: usize = 60;
        self.others.entry(index).or_insert_with(|| {
            let me = &self.layout.trace.fonts[index];
            let name = plain_name(doc, &me.resource);
            let mut known: Vec<Id> = me.resource.id().into_iter().collect();
            let mut out = Vec::new();
            if name.is_empty() {
                return out;
            }
            for page in doc.pages().iter().take(PAGES) {
                let object = doc.get(page.id);
                let Some(dict) = object.dict() else { continue };
                let fonts = doc.dict_at(&crate::placed::inherited(doc, dict, "Resources"), "Font");
                for (_, resource) in &fonts.0 {
                    let Some(id) = resource.id().filter(|id| !known.contains(id)) else { continue };
                    known.push(id);
                    if plain_name(doc, resource) == name
                        && let Some(d) = doc.resolve(resource).dict()
                    {
                        out.push((Used::new(doc, Rc::new(Font::read(doc, d)), resource.clone()), doc.old_font(id)));
                    }
                }
            }
            out
        })
    }

    /// Writes one syllable or sign with `font` alone.
    fn with(font: &Font, keys: Option<Keys>, text: &str, pen: Pen) -> Option<Made> {
        let signs = font.clone().with_signs();
        let (font, codes) = match keys {
            Some(keys) => {
                let codes = legacy::write(text, keys, |c| signs.has(c))?;
                (&signs, codes)
            }
            None if text.chars().all(|c| !syllabic(c) && !right_to_left(c) && font.has(c)) => (font, text.to_owned()),
            None => return None,
        };
        let mut x = 0.0;
        let mut out = Vec::new();
        for c in codes.chars() {
            let code = font.code_of(c)?;
            let wide = font.wide(code);
            out.push(Sign { code, x, y: 0.0, scale: 1.0 });
            x += wide;
        }
        let says = (keys.is_some()).then(|| text.to_owned());
        Some(Made { pen, signs: out, wide: x, says, stops: vec![0.0, x], stand_in: false })
    }

    /// One syllable or sign in the font of the file.
    fn own(&mut self, doc: &Doc, index: usize, text: &str) -> Option<Made> {
        if self.lies[index] {
            return None;
        }
        let keys = self.layout.old[index];
        let font = Rc::clone(&self.layout.trace.fonts[index].font);
        if let Some(made) = self.shown.get(&(index, text.to_owned())).filter(|_| !text.chars().any(right_to_left)) {
            // A letter the page shows is known to be there.
            return Some(made.clone());
        }
        if let Some(made) = Self::with(&font, keys, text, Pen::Page(index)) {
            return Some(made);
        }
        // A font that is drawn has no parts elsewhere that would fit.
        if (self.layout.trace.fonts[index].scale - 1.0).abs() > 1e-9 {
            return None;
        }
        let others = self.others(doc, index);
        others.iter().find_map(|(used, keys)| Self::with(&used.font, *keys, text, Pen::Object(used.resource.clone(), Rc::clone(&used.font))))
    }

    /// The parts of `text` that the file can write, and between them what it can't.
    fn parts(&mut self, doc: &Doc, text: &str, ink: &Ink) -> Vec<Result<Made, String>> {
        let parts: Vec<&str> = text.graphemes(true).collect();
        let joined = text.chars().any(right_to_left);
        let mut own: Vec<Option<Made>> = match ink.font {
            Some(font) if !joined && !ink.other => parts.iter().map(|p| self.own(doc, font, p)).collect(),
            _ => vec![None; parts.len()],
        };
        // A word of two fonts looks patched; a sign behind it does not.
        if parts.iter().zip(&own).any(|(p, m)| m.is_none() && p.chars().any(char::is_alphanumeric)) {
            own.fill(None);
        }
        let class = |p: &str| (p.chars().any(syllabic), p.chars().any(right_to_left));
        let mut out: Vec<Result<Made, String>> = Vec::new();
        let mut last = None;
        for (part, made) in parts.iter().zip(own) {
            match (made, out.last_mut()) {
                (Some(made), _) => {
                    out.push(Ok(made));
                    last = None;
                }
                (None, Some(Err(held))) if last == Some(class(part)) => held.push_str(part),
                (None, _) => {
                    out.push(Err((*part).to_owned()));
                    last = Some(class(part));
                }
            }
        }
        out
    }

    /// Whether the file lacks letters of this word.
    pub fn lacks(&mut self, doc: &Doc, text: &str, ink: &Ink) -> bool {
        self.parts(doc, text, ink).iter().any(|p| p.as_ref().is_err_and(|t| t.chars().any(char::is_alphanumeric)))
    }

    /// Makes what the file has no letters for in these words, all at once: they share their fonts.
    pub fn prepare(&mut self, doc: &mut Doc, words: &[(String, Ink)]) -> Result<(), String> {
        let mut wanted: Vec<(String, Family)> = Vec::new();
        for (text, ink) in words {
            for part in self.parts(doc, text, ink) {
                if let Err(text) = part {
                    let family = self.family(doc, ink, &text);
                    if !self.set.contains_key(&(text.clone(), family.clone())) && !wanted.iter().any(|w| w.0 == text && w.1 == family) {
                        wanted.push((text, family));
                    }
                }
            }
        }
        if wanted.is_empty() {
            return Ok(());
        }
        for (key, made) in wanted.iter().zip(shape(doc, &wanted)?) {
            self.set.insert(key.clone(), made);
        }
        Ok(())
    }

    /// Makes `text`, letters without a space, in `ink`: its parts in the order they stand from left to right.
    ///
    /// # Errors
    /// The letters that no font has.
    pub fn make(&mut self, doc: &mut Doc, text: &str, ink: &Ink) -> Result<Vec<Made>, String> {
        self.prepare(doc, &[(text.to_owned(), ink.clone())])?;
        let mut out = Vec::new();
        for part in self.parts(doc, text, ink) {
            match part {
                Ok(made) => out.push(made),
                Err(text) => {
                    let family = self.family(doc, ink, &text);
                    let fit = self.fit(ink, &family, &text);
                    let made = self.set.get(&(text.clone(), family.clone())).ok_or(text)?;
                    out.extend(made.iter().map(|m| m.sized(fit)));
                }
            }
        }
        Ok(out)
    }

    /// How far a letter of this computer moves the line on beside those of the file, at size 1.
    pub fn moves(&mut self, doc: &Doc, ink: &Ink, letters: &str) -> Vec<(char, f64)> {
        let family = self.family(doc, ink, letters);
        let fit = self.fit(ink, &family, letters);
        let layout = pango::Layout::new(&crate::faces::unfitted());
        layout.set_font_description(Some(&family.description()));
        let units = f64::from(pango::SCALE) * LARGE;
        let mut wide = |c: char| {
            layout.set_text(c.encode_utf8(&mut [0; 4]));
            (layout.unknown_glyphs_count() == 0).then(|| (c, fit * f64::from(layout.extents().1.width()) / units))
        };
        letters.chars().filter_map(&mut wide).collect()
    }

    /// The space that letters of this computer need between them beside those of the file, at size 1.
    pub fn apart(&self, ink: &Ink, text: &str) -> f64 {
        let twin = ink.font.and_then(|f| self.twins.get(&(f, nepali(text))));
        twin.and_then(Option::as_ref).filter(|_| looks(text)).map_or(0.0, |t| t.apart)
    }

    /// How much larger or smaller a font of this computer has to be to look as large as the file's.
    fn fit(&mut self, ink: &Ink, family: &Family, text: &str) -> f64 {
        let Some(index) = ink.font else { return 1.0 };
        if let Some(Some(twin)) = self.twins.get(&(index, nepali(text))).filter(|_| looks(text)) {
            return twin.fit;
        }
        if let Some(known) = self.fits.get(&(index, family.clone())) {
            return *known;
        }
        let used = &self.layout.trace.fonts[index];
        let mut told: Vec<(char, f64)> = used.font.told().into_iter().filter(|(c, w)| c.is_ascii_alphanumeric() && *w > 0.0).collect();
        told.sort_by_key(|t| t.0);
        let mut fit = 1.0;
        // Widths that are all the same are a file's way of not telling them, but for a typewriter's.
        let alike = told.iter().all(|t| (t.1 - told[0].1).abs() < 1e-6) && family.kind != Kind::Mono;
        if told.len() >= 8 && !alike {
            let layout = pango::Layout::new(&crate::faces::unfitted());
            layout.set_font_description(Some(&family.description()));
            layout.set_text(&told.iter().map(|t| t.0).collect::<String>());
            let own: f64 = told.iter().map(|t| t.1).sum::<f64>() / used.scale;
            let other = f64::from(layout.extents().1.width()) / f64::from(pango::SCALE) / LARGE;
            // Small differences are the fonts' own.
            fit = if other > 0.0 && !(0.92..1.08).contains(&(own / other)) { (own / other).clamp(0.6, 1.5) } else { 1.0 };
        }
        self.fits.insert((index, family.clone()), fit);
        fit
    }

    /// The fonts of this computer that come nearest, for `text`.
    fn family(&mut self, doc: &Doc, ink: &Ink, text: &str) -> Family {
        let bold = ink.look.bold || ink.font.is_some_and(|f| self.heavy[f]);
        let heavy = if bold { pango::Weight::Bold } else { pango::Weight::Normal }.into_glib();
        let nepali = nepali(text);
        if let Some(f) = ink.font.filter(|f| looks(text) && (nepali || self.layout.old[*f].is_none())) {
            let used = &self.layout.trace.fonts[f];
            let keys = self.layout.old[f];
            if let Some(twin) = self.twins.entry((f, nepali)).or_insert_with(|| twin(doc, &used.font, &used.resource, keys, nepali)) {
                let kind = used.font.face.kind();
                // Made bold or light by hand, it is no longer the look of the file.
                let weight = if ink.look.bold == used.font.face.bold { twin.weight.into_glib() } else { heavy };
                let name = if nepali { twin.family.clone() } else { crate::text::with_nepali(&twin.family, "", kind) };
                return Family { name, kind, weight, stretch: twin.stretch, italic: ink.look.italic || (twin.italic && !used.font.face.italic) };
            }
        }
        let font = ink.font.map(|f| &self.layout.trace.fonts[f].font);
        let name = match font.map(|f| (f, stand_in(f))) {
            Some((_, StandIn::Installed(name))) => name,
            Some((f, StandIn::Standard)) => f.face.standard().0.split('-').next().unwrap_or("Helvetica").to_owned(),
            None => ink.look.family.clone(),
        };
        let kind = font.map_or_else(|| Face { family: name.clone(), ..Face::default() }.kind(), |f| f.face.kind());
        Family { name: crate::text::with_nepali(&name, "", kind), kind, weight: heavy, stretch: pango::Stretch::Normal, italic: ink.look.italic }
    }
}

fn nepali(text: &str) -> bool {
    text.chars().any(|c| matches!(c, '\u{904}'..='\u{97f}'))
}

/// Letters whose look tells which font to take.
fn looks(text: &str) -> bool {
    nepali(text) || !text.chars().any(|c| syllabic(c) || right_to_left(c))
}

const LARGE: f64 = 100.0;
/// From one line of the small file to the next.
const ROW: f64 = 4.0 * LARGE;

/// Shapes texts with Pango and takes the letters from the small PDF that cairo makes of them, fonts and all.
fn shape(doc: &mut Doc, wanted: &[(String, Family)]) -> Result<Vec<Vec<Made>>, String> {
    let fail = |e: cairo::Error| e.to_string();
    let units = f64::from(pango::SCALE);
    #[allow(clippy::cast_precision_loss)]
    let high = ROW * wanted.len() as f64;
    let surface = cairo::PdfSurface::for_stream(LARGE * 100.0, high, Vec::<u8>::new()).map_err(fail)?;
    let mut lines: Vec<(f64, Vec<f64>)> = Vec::new();
    {
        let cr = cairo::Context::new(&surface).map_err(fail)?;
        let layout = pangocairo::functions::create_layout(&cr);
        for (i, (text, family)) in (0u32..).zip(wanted) {
            layout.set_font_description(Some(&family.description()));
            layout.set_text(text);
            if layout.unknown_glyphs_count() > 0 {
                return Err(text.clone());
            }
            cr.move_to(LARGE, ROW * (f64::from(i) + 0.5));
            let mut wide = 0.0;
            if let Some(line) = layout.line_readonly(0) {
                wide = f64::from(line.extents().1.width()) / units / LARGE;
                pangocairo::functions::show_layout_line(&cr, &line);
            }
            let starts = text.grapheme_indices(true).map(|(i, _)| i).chain([text.len()]);
            let stops = starts.map(|at| f64::from(layout.index_to_pos(i32::try_from(at).unwrap_or(0)).x()) / units / LARGE).collect();
            lines.push((wide, stops));
        }
        cr.show_page().map_err(fail)?;
    }
    let bytes = surface.finish_output_stream().map_err(|e| e.error.to_string())?;
    let bytes = *bytes.downcast::<Vec<u8>>().map_err(|_| String::new())?;
    let from = Doc::open(bytes, b"").map_err(|e| e.to_string())?;
    let page = *from.pages().first().ok_or("no page")?;
    let made = trace(&from, &page);
    let mut copied = HashMap::new();
    let pens: Vec<Pen> = made.fonts.iter().map(|f| Pen::Object(doc.import_with(&from, &f.resource, &mut copied), Rc::clone(&f.font))).collect();
    let mut out = Vec::new();
    for ((i, (text, _)), (wide, stops)) in (0u32..).zip(wanted).zip(lines) {
        let base = high - ROW * (f64::from(i) + 0.5);
        let mine: Vec<_> = made.glyphs.iter().filter(|g| (g.m[5] - base).abs() < ROW / 2.0).collect();
        if mine.is_empty() {
            return Err(text.clone());
        }
        let says = text.chars().any(|c| syllabic(c) || right_to_left(c));
        // Letters of one font each; the first part stands for the whole text.
        let mut parts: Vec<Made> = Vec::new();
        for (f, pen) in pens.iter().enumerate() {
            let of: Vec<Sign> = mine
                .iter()
                .filter(|g| g.font == f)
                .map(|g| Sign { code: g.code, x: (g.m[4] - LARGE) / LARGE, y: (g.m[5] - base) / LARGE, scale: g.size() / LARGE })
                .collect();
            if !of.is_empty() {
                let first = parts.is_empty();
                parts.push(Made {
                    pen: pen.clone(), signs: of, wide: if first { wide } else { 0.0 },
                    says: says.then(|| if first { text.clone() } else { String::new() }),
                    stops: if first { stops.clone() } else { Vec::new() }, stand_in: true,
                });
            }
        }
        out.push(parts);
    }
    Ok(out)
}
