//! The font of this computer that comes nearest to one of a file: the same one when it is here, else the one whose
//! letters are as wide.

use crate::encoding::{Face, Kind};
use crate::fonts::Font;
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

struct Here {
    families: Vec<Family>,
    layout: pango::Layout,
    measured: HashMap<(usize, bool, bool), Option<Vec<f64>>>,
    /// By name and by how wide the letters are: many fonts are called "F1".
    found: HashMap<(String, bool, bool, i64), StandIn>,
}

impl Here {
    fn new() -> Self {
        let map = pangocairo::FontMap::default();
        let context = map.create_context();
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
        Self { families, layout, measured: HashMap::new(), found: HashMap::new() }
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
}

/// The stand-in for a font of a file.
#[must_use]
pub fn stand_in(font: &Font) -> StandIn {
    thread_local!(static HERE: RefCell<Option<Here>> = const { RefCell::new(None) });
    HERE.with_borrow_mut(|here| {
        let here = here.get_or_insert_with(Here::new);
        #[allow(clippy::cast_possible_truncation)]
        let all = (font.told().values().sum::<f64>() * 100.0).round() as i64;
        let key = (font.face.family.clone(), font.face.bold, font.face.italic, all);
        if let Some(known) = here.found.get(&key) {
            return known.clone();
        }
        let found = here.find(font);
        here.found.insert(key, found.clone());
        found
    })
}
