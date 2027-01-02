//! Andromeda's own: a face as slides use it, over the font database the Word engine has too. A face here is one a
//! document asked for by name, so it knows the widths and the line of that name's own font also when another font
//! stands in for it: text keeps its lines on a computer without Office's fonts.

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock, PoisonError, RwLock};

use kurbo::{Affine, BezPath};
use skrifa::MetadataProvider;
use skrifa::raw::TableProvider;
use wordcraft_fonts::office::{Office, office};

/// A font as a slide asks for it.
pub struct FontFace {
    id: u32,
    pub(crate) face: wordcraft_fonts::FaceRef,
    /// The widths of the font that was asked for, where another stands in for it.
    pub(crate) office: Option<&'static Office>,
    pub(crate) stretch: f64,
    pub family: String,
    pub weight: f32,
    pub italic: bool,
    pub upem: f64,
    pub ascent: f64,
    pub descent: f64,
    /// How much of a line is above the baseline.
    pub line_split: f64,
    /// Top edge below the baseline, and thickness, in font units.
    pub underline: (f64, f64),
    /// Top edge above the baseline, and thickness, in font units.
    pub strikeout: (f64, f64),
}

impl std::fmt::Debug for FontFace {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("FontFace").field("id", &self.id).field("family", &self.family).finish_non_exhaustive()
    }
}

/// The share of a line above the baseline: the Windows ascent over ascent and descent. Fonts with a huge extent
/// (Gabriola, Cambria Math) get 0.81, where PowerPoint was seen to put them.
fn line_split(f: &skrifa::FontRef<'_>, ascent: f64, descent: f64, upem: f64) -> f64 {
    let (a, d) = match f.os2() {
        Ok(os2) if os2.us_win_ascent() > 0 => (f64::from(os2.us_win_ascent()), f64::from(os2.us_win_descent())),
        _ => (ascent, descent),
    };
    split(a, d, upem)
}

fn split(a: f64, d: f64, upem: f64) -> f64 {
    let total = a + d;
    if !total.is_finite() || total <= 0.0 || a < 0.0 || d < 0.0 {
        return 0.8;
    }
    if total > upem * 1.5 { 0.81 } else { (a / total).clamp(0.5, 1.0) }
}

impl FontFace {
    fn new(id: u32, face: wordcraft_fonts::FaceRef, asked: Option<(&str, bool, bool)>) -> Self {
        let office = asked.filter(|(name, ..)| !face.named(name)).and_then(|(name, b, i)| office(name, &face.family, b, i));
        let upem = face.upem.max(1.0);
        let (mut underline, mut strikeout) = ((0.1 * upem, 0.05 * upem), (0.26 * upem, 0.05 * upem));
        let mut line = split(face.ascent, face.descent.abs(), upem);
        if let Some(f) = face.skrifa() {
            let m = f.metrics(skrifa::instance::Size::unscaled(), face.location());
            if let Some(d) = m.underline.filter(|d| d.thickness > 0.0) {
                underline = (f64::from(-d.offset), f64::from(d.thickness));
            }
            if let Some(d) = m.strikeout.filter(|d| d.thickness > 0.0) {
                strikeout = (f64::from(d.offset), f64::from(d.thickness));
            }
            line = line_split(&f, face.ascent, face.descent.abs(), upem);
        }
        if let Some((a, d)) = office.and_then(|o| o.line) {
            line = split(a, d, 1.0);
        }
        Self {
            id,
            stretch: office.map_or(1.0, |o| f64::from(o.stretch(&face))),
            office,
            family: face.family.clone(),
            weight: face.weight,
            italic: face.italic,
            upem,
            ascent: face.ascent,
            descent: face.descent,
            line_split: line,
            underline,
            strikeout,
            face,
        }
    }

    pub fn id(&self) -> u32 {
        self.id
    }

    /// The same face without what is known of the font it stands in for.
    pub(crate) fn plain(&self) -> u32 {
        self.face.get().id()
    }

    pub fn skrifa(&self) -> Option<skrifa::FontRef<'_>> {
        self.face.get().skrifa()
    }

    pub fn location(&self) -> skrifa::instance::LocationRef<'_> {
        self.face.get().location()
    }

    pub fn is_color(&self) -> bool {
        self.face.get().has_color_glyphs()
    }

    pub fn covers(&self, c: char) -> bool {
        self.face.get().covers(c)
    }

    pub fn glyph_for(&self, c: char) -> u32 {
        self.face.get().glyph_for(c)
    }

    /// In font units.
    pub fn advance(&self, gid: u32) -> f64 {
        self.face.get().advance(gid) * self.stretch
    }
}

/// A [`FontFace`] that can be kept and compared.
#[derive(Clone, Copy)]
pub struct FaceRef(&'static FontFace);

impl std::fmt::Debug for FaceRef {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.0.fmt(f)
    }
}

impl PartialEq for FaceRef {
    fn eq(&self, other: &Self) -> bool {
        self.0.id == other.0.id
    }
}

impl FaceRef {
    /// Faces are few and live as long as the process.
    pub fn of(face: &Arc<FontFace>) -> Self {
        static KEPT: OnceLock<Mutex<HashMap<u32, &'static FontFace>>> = OnceLock::new();
        let mut kept = KEPT.get_or_init(Mutex::default).lock().unwrap_or_else(PoisonError::into_inner);
        Self(kept.entry(face.id).or_insert_with(|| Box::leak(Box::new(Arc::clone(face)))))
    }

    pub fn get(self) -> &'static FontFace {
        self.0
    }
}

/// The fonts of this computer, by the names documents use.
#[derive(Default)]
pub struct FontDb {
    named: RwLock<HashMap<(String, String), Arc<FontFace>>>,
    plain: RwLock<HashMap<u32, Arc<FontFace>>>,
    next: std::sync::atomic::AtomicU32,
    outlines: Mutex<(HashMap<(u32, u32), Arc<BezPath>>, usize)>,
}

const MAX_NAMED: usize = 4096;
const MAX_OUTLINE_PARTS: usize = 1 << 21;

fn style_flags(style: &str) -> (bool, bool) {
    (style.contains("Bold"), style.contains("Italic"))
}

impl FontDb {
    pub fn global() -> &'static Self {
        static DB: OnceLock<FontDb> = OnceLock::new();
        DB.get_or_init(Self::default)
    }

    fn base() -> &'static wordcraft_fonts::FontDb {
        wordcraft_fonts::FontDb::global()
    }

    pub fn load_system_fonts(&self) -> usize {
        Self::base().load_system_fonts()
    }

    /// What was kept of the fonts by name, forgotten: a document brought fonts of its own.
    pub fn forget(&self) {
        self.named.write().unwrap_or_else(PoisonError::into_inner).clear();
    }

    pub fn add_document_fonts(&self, files: Vec<(Vec<u8>, String)>) -> usize {
        let n = Self::base().add_document_fonts(files);
        self.forget();
        n
    }

    fn id(&self) -> u32 {
        self.next.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
    }

    /// A face nobody asked for by name: one that fills in for letters another lacks.
    pub(crate) fn wrap(&self, face: &Arc<wordcraft_fonts::FontFace>) -> Arc<FontFace> {
        self.of(wordcraft_fonts::FaceRef::of(face))
    }

    /// A face that other code of the engine chose.
    pub fn of(&self, face: wordcraft_fonts::FaceRef) -> Arc<FontFace> {
        if let Some(f) = self.plain.read().unwrap_or_else(PoisonError::into_inner).get(&face.id()) {
            return f.clone();
        }
        let made = Arc::new(FontFace::new(self.id(), face, None));
        self.plain.write().unwrap_or_else(PoisonError::into_inner).entry(face.id()).or_insert(made).clone()
    }

    /// The face that `family` is drawn with.
    pub fn document_face(&self, family: &str, style: &str) -> Arc<FontFace> {
        let key = (family.trim().to_lowercase(), style.to_owned());
        if let Some(f) = self.named.read().unwrap_or_else(PoisonError::into_inner).get(&key) {
            return f.clone();
        }
        let (bold, italic) = style_flags(style);
        let found = wordcraft_fonts::word::resolve(family, bold, italic);
        let face = Self::base().face(&found.face.get().family, style);
        let made = Arc::new(FontFace::new(self.id(), wordcraft_fonts::FaceRef::of(&face), Some((family.trim(), bold, italic))));
        let mut named = self.named.write().unwrap_or_else(PoisonError::into_inner);
        if named.len() >= MAX_NAMED {
            named.clear();
        }
        named.entry(key).or_insert(made).clone()
    }

    pub fn face(&self, family: &str, style: &str) -> Arc<FontFace> {
        self.document_face(family, style)
    }

    pub fn has_family(&self, family: &str) -> bool {
        Self::base().has_family(family)
    }

    /// Installed, or standing in letter for letter: a font whose widths are known.
    pub fn knows_family(&self, family: &str) -> bool {
        self.has_family(family) || wordcraft_fonts::word::core_metric_font(family).is_some() || office(family, "", false, false).is_some()
    }

    pub fn outline(&self, face: &FontFace, gid: u32) -> Arc<BezPath> {
        let key = (face.id, gid);
        {
            let kept = self.outlines.lock().unwrap_or_else(PoisonError::into_inner);
            if let Some(p) = kept.0.get(&key) {
                return p.clone();
            }
        }
        let own = Self::base().outline(face.face.get(), gid);
        let p = if (face.stretch - 1.0).abs() < 1e-6 { own } else { Arc::new(Affine::scale_non_uniform(face.stretch, 1.0) * (*own).clone()) };
        let mut kept = self.outlines.lock().unwrap_or_else(PoisonError::into_inner);
        let parts = p.elements().len();
        if kept.1 + parts > MAX_OUTLINE_PARTS {
            kept.0.clear();
            kept.1 = 0;
        }
        kept.1 += parts;
        kept.0.insert(key, p.clone());
        p
    }
}
