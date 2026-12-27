//! The fonts of a file: what their codes say, how wide they are, and which letters they can still write. A font in a
//! file often holds only the letters already in use, so every letter is looked up in the font itself.

use crate::cut::{Shape, Shapes};
use crate::doc::Doc;
use crate::encoding::{Face, Kind, glyph_text};
use crate::signs;
use crate::object::{Dict, Id, Obj, Parser, Token};
use crate::qpdf::Decode;
use crate::tables::{MAC, PDF_DOC, STANDARD, WIN};
use std::collections::{HashMap, HashSet};
use std::rc::Rc;

/// How the bytes of a string part into codes, and which glyph number each code stands for.
#[derive(Clone, Debug, Default)]
struct Coding {
    /// The bytes of a code, and its first and last.
    spaces: Vec<(usize, u32, u32)>,
    /// First and last code, and the number of the first.
    numbers: Vec<(u32, u32, u32)>,
}

impl Coding {
    /// The codings that files name and do not hold.
    fn named(name: &str) -> Self {
        let spaces = if name.contains("RKSJ") {
            vec![(1, 0, 0x80), (1, 0xa0, 0xdf), (2, 0x8140, 0x9ffc), (2, 0xe040, 0xfcfc)]
        } else if ["GB", "B5", "KSC", "HK", "ET", "CNS", "EUC", "Ext-", "Add-"].iter().any(|k| name.starts_with(k)) {
            vec![(1, 0, 0x80), (2, 0x8140, 0xfefe)]
        } else {
            vec![(2, 0, 0xffff)]
        };
        Self { spaces, numbers: Vec::new() }
    }

    fn read(data: &[u8]) -> Self {
        let mut out = Self::default();
        let mut parser = Parser::new(data);
        let mut held: Vec<Obj> = Vec::new();
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    held.push(v);
                    continue;
                }
                Token::Op(op) => op,
            };
            let codes = |v: &Obj| v.string().and_then(|b| Some((b.len(), code(b)?)));
            match op.as_slice() {
                b"usecmap" if out.spaces.is_empty() => {
                    out = Self::named(&held.last().and_then(Obj::name).map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default());
                }
                b"endcodespacerange" => out.spaces.extend(held.chunks_exact(2).filter_map(|p| {
                    let ((n, from), (_, to)) = (codes(&p[0])?, codes(&p[1])?);
                    (n > 0).then_some((n, from, to))
                })),
                b"endcidrange" => out.numbers.extend(held.chunks_exact(3).filter_map(|p| {
                    Some((codes(&p[0])?.1, codes(&p[1])?.1, u32::try_from(p[2].int()?).ok()?))
                })),
                b"endcidchar" => out.numbers.extend(held.chunks_exact(2).filter_map(|p| {
                    let c = codes(&p[0])?.1;
                    Some((c, c, u32::try_from(p[1].int()?).ok()?))
                })),
                _ => {}
            }
            held.clear();
        }
        if out.spaces.is_empty() {
            out.spaces.push((2, 0, 0xffff));
        }
        out
    }

    /// The codes and how many bytes each takes.
    fn split(&self, bytes: &[u8]) -> Vec<(u32, usize)> {
        let mut out = Vec::new();
        let mut at = 0;
        while at < bytes.len() {
            let mut step = self.spaces.iter().map(|s| s.0).min().unwrap_or(1);
            for n in 1..=4usize.min(bytes.len() - at) {
                let now = code(&bytes[at..at + n]).unwrap_or(0);
                if self.spaces.iter().any(|&(long, from, to)| long == n && (from..=to).contains(&now)) {
                    step = n;
                    break;
                }
            }
            step = step.clamp(1, bytes.len() - at);
            out.push((code(&bytes[at..at + step]).unwrap_or(0), step));
            at += step;
        }
        out
    }

    fn number(&self, code: u32) -> u32 {
        if self.numbers.is_empty() {
            return code;
        }
        self.numbers.iter().find(|(from, to, _)| (*from..=*to).contains(&code)).map_or(0, |(from, _, first)| first + (code - from))
    }
}

fn code(bytes: &[u8]) -> Option<u32> {
    (bytes.len() <= 4).then(|| bytes.iter().fold(0, |n, b| n << 8 | u32::from(*b)))
}

/// A font's name; those of old Chinese Windows are in its own bytes.
fn named(bytes: &[u8]) -> String {
    const OLD: [(&[u8], &str); 5] = [
        (b"\xcb\xce\xcc\xe5", "SimSun"), (b"\xba\xda\xcc\xe5", "SimHei"), (b"\xbf\xac\xcc\xe5", "KaiTi"), (b"\xb7\xc2\xcb\xce", "FangSong"),
        (b"\xc1\xa5\xca\xe9", "LiSu"),
    ];
    let found = OLD.iter().find_map(|(old, name)| Some((bytes.windows(old.len()).position(|w| w == *old)?, old.len(), name)));
    found.map_or_else(
        || String::from_utf8_lossy(bytes).into_owned(),
        |(at, len, name)| format!("{}{name}{}", String::from_utf8_lossy(&bytes[..at]), String::from_utf8_lossy(&bytes[at + len..])),
    )
}

/// [`crate::indic::drawn`] for a font that is said to be in Devanagari. `glyphs`: its codes with the glyph of each.
fn drawn_words(doc: &Doc, dict: &Dict, base: &str, descriptor: &Dict, says: &HashMap<u32, String>, glyphs: impl FnOnce() -> HashMap<u32, u32>) -> HashMap<u32, String> {
    if !says.values().any(|t| t.contains(|c| ('\u{900}'..'\u{980}').contains(&c))) {
        return HashMap::new();
    }
    let list = dict.get("ToUnicode").and_then(Obj::id).and_then(|id| doc.data(id, Decode::General));
    if list.is_some_and(|l| l.windows(crate::indic::TOLD.len()).take(200).any(|w| w == crate::indic::TOLD.as_bytes())) {
        return says.iter().map(|(c, t)| (*c, crate::indic::again(t))).collect();
    }
    let font = descriptor.get("FontFile2").and_then(Obj::id).and_then(|id| doc.data(id, Decode::General));
    font.map(|font| crate::indic::drawn(base, &font, &glyphs(), says)).unwrap_or_default()
}

#[derive(Clone, Debug, Default)]
pub struct Font {
    pub face: Face,
    /// For a font of many letters; the others have a byte to a code.
    coding: Option<Coding>,
    /// How high its letters are to the size they are set at: a font that is drawn has a scale of its own. Below zero
    /// when they are drawn head down, for a page that is turned over.
    pub em: f64,
    /// Its lines run down the page.
    pub down: bool,
    says: HashMap<u32, String>,
    /// Its glyphs are known by their number, whatever the file says of them.
    pub(crate) sure: bool,
    /// For Devanagari, what its codes draw, in the order it is drawn ([`crate::indic`]); empty when that isn't known.
    draws: HashMap<u32, String>,
    /// The code for each letter it has a shape for.
    codes: HashMap<char, u32>,
    /// The same for signs that are drawn over the letter before them and take no room.
    signs: HashMap<char, u32>,
    /// In thousandths of the size.
    widths: HashMap<u32, f64>,
    other: f64,
}

impl Font {
    /// One of the fonts every program has.
    #[must_use]
    pub fn standard(face: &Face) -> Self {
        let table = face.standard().1;
        let says = letters(&WIN);
        let codes = by_letter(&says);
        let widths = (0u32..).zip(0..256usize).map(|(c, i)| (c, table.map_or(600.0, |w| f64::from(w[i])))).collect();
        Self { face: face.clone(), em: 1.0, says, draws: HashMap::new(), codes, widths, ..Self::default() }
    }

    /// One the file does not have: fonts of this computer write all of it.
    #[must_use]
    pub fn missing(face: Face) -> Self {
        Self { face, em: 1.0, ..Self::default() }
    }

    #[must_use]
    pub fn read(doc: &Doc, dict: &Dict) -> Self {
        let base = doc.at(dict, "BaseFont").name().map(named).unwrap_or_default();
        if dict.is("Subtype", "Type0") { Self::composite(doc, dict, &base) } else { Self::simple(doc, dict, &base) }
    }

    fn simple(doc: &Doc, dict: &Dict, base: &str) -> Self {
        let descriptor = doc.dict_at(dict, "FontDescriptor");
        let face = Face::from_name(base).told(doc, &descriptor);
        let kind = doc.at(dict, "Subtype");
        let kind = kind.name().unwrap_or_default();
        let encoding = doc.at(dict, "Encoding");
        let named = encoding.dict().map_or_else(|| encoding.clone(), |d| doc.at(d, "BaseEncoding"));
        let symbols = ["ZapfDingbats", "Symbol"].iter().any(|s| base.contains(s));
        let program = Program::open(doc, &descriptor);
        let drawn = kind == b"Type3";
        let own = named.name().is_none() && (program.is_some() || symbols);
        let table = match named.name() {
            Some(b"WinAnsiEncoding") => &WIN,
            Some(b"MacRomanEncoding") => &MAC,
            Some(b"PDFDocEncoding") => &PDF_DOC,
            _ if kind == b"TrueType" => &WIN,
            _ => &STANDARD,
        };
        let mut says = if base.contains("Symbol") { signs::symbol() } else if symbols { HashMap::new() } else { letters(table) };
        if own && let Some(p) = &program {
            // The font's own order, where it has one.
            let known = p.own();
            if !known.is_empty() {
                says = known;
            }
        }
        let letters = program.as_ref().map(Program::letters).unwrap_or_default();
        let mut names: HashMap<u32, String> = HashMap::new();
        let mut guessed: HashSet<u32> = HashSet::new();
        if let Some(d) = encoding.dict() {
            let mut at = 0;
            let differences = doc.at(d, "Differences");
            let differences = differences.array().unwrap_or_default();
            let numbered = numbered(differences);
            for item in differences {
                match item {
                    Obj::Int(n) => at = u32::try_from(*n).unwrap_or(256),
                    Obj::Name(n) => {
                        let name = String::from_utf8_lossy(n).into_owned();
                        let text = glyph_text(&name).or_else(|| program.as_ref()?.told(&name, &letters)).or_else(|| numbered.get(&name).cloned());
                        // A name of the maker's own says nothing: then the code is most often the letter.
                        if let Some(text) = text {
                            says.insert(at, text);
                        } else {
                            guessed.insert(at);
                        }
                        names.insert(at, name);
                        at += 1;
                    }
                    _ => {}
                }
            }
        }
        if drawn {
            signs::tex(&mut says, &names);
        }
        let mut given = to_unicode(doc, dict);
        if named.name().is_some() || !names.is_empty() {
            // Small capitals told as small letters, and an "fi" told as an "i": what is drawn has the right name.
            given.retain(|c, t| {
                let Some(name) = says.get(c).filter(|n| *n != t && (*c < 128 || names.contains_key(c))) else { return true };
                let capital = name.len() == 1 && name.as_bytes()[0].is_ascii_uppercase() && name.eq_ignore_ascii_case(t);
                let joined = name.len() > 1 && name.bytes().all(|b| b.is_ascii_alphabetic()) && (name.starts_with(t.as_str()) || name.ends_with(t.as_str()));
                let whole = (joined || matches!(name.as_str(), "\u{fb01}" | "\u{fb02}")) && t.len() == 1 && t.is_ascii();
                !capital && !whole
            });
        }
        says.extend(given);
        signs::mend(&mut says, base);
        if crate::mangal::nepali_digits(base) {
            for (c, d) in (0x30..).zip('०'..='९') {
                says.insert(c, d.to_string());
            }
        }
        says.retain(|c, t| *c < 256 && !t.is_empty());

        let mut widths = HashMap::new();
        let listed = doc.numbers_at(dict, "Widths");
        if listed.is_empty() && !drawn {
            let standard = Self::standard(&face);
            for (c, t) in &says {
                if let Some(w) = t.chars().next().and_then(|t| standard.width(t)) {
                    widths.insert(*c, w * 1000.0);
                }
            }
        } else {
            let first = doc.at(dict, "FirstChar").int().and_then(|v| u32::try_from(v).ok()).unwrap_or(0);
            // A drawn font has a scale of its own.
            let scale = if drawn { doc.numbers_at(dict, "FontMatrix").first().map_or(1.0, |v| v * 1000.0) } else { 1.0 };
            widths.extend((first..).zip(listed.iter().map(|w| w * scale)));
        }
        let mut face = face;
        if drawn && base.is_empty() && face.like.is_none() {
            // Letters of dots without a name come from TeX, whose fonts have feet, or from a typewriter.
            let mut all = says.iter().filter(|(_, t)| t.chars().all(char::is_alphanumeric)).filter_map(|(c, _)| widths.get(c)).filter(|w| **w > 0.0);
            let first = all.next().copied().unwrap_or(0.0);
            let (many, same) = all.fold((1, true), |(n, same), w| (n + 1, same && (w - first).abs() < 1.0));
            face.like = if many > 5 && same { Some(Kind::Mono) } else { of_dots(doc, dict).then(|| by_widths(&says, &widths)) };
            if face.like.is_some() {
                face.family = "Unnamed".into();
            }
        }
        let inside = ["FontFile", "FontFile2", "FontFile3"].iter().any(|k| descriptor.has(k));
        let em = if drawn {
            // Letters are half as wide as they are high, more or less.
            #[allow(clippy::cast_precision_loss)]
            let wide = widths.values().filter(|w| **w > 0.0).sum::<f64>() / widths.values().filter(|w| **w > 0.0).count().max(1) as f64 / 500.0;
            let wide = if (0.5..2.0).contains(&wide) || wide <= 0.0 { 1.0 } else { wide };
            if doc.numbers_at(dict, "FontMatrix").get(3).is_some_and(|v| *v < 0.0) { -wide } else { wide }
        } else {
            1.0
        };
        // Names of the maker's own from the first code on: they were counted, and no code is its letter. Such a font still
        // reads as well as it can, but "0" written with it could show as "N".
        if guessed.iter().any(|c| *c < 0x20) {
            let given = to_unicode(doc, dict);
            guessed.retain(|c| !given.contains_key(c));
        }
        if !guessed.iter().any(|c| *c < 0x20) {
            guessed.clear();
        }
        let (mut codes, mut signs) = (HashMap::new(), HashMap::new());
        if !drawn && !symbols && (program.is_some() || !inside) {
            let there = says.iter().filter(|(c, t)| {
                widths.contains_key(c) && !guessed.contains(c) && program.as_ref().is_none_or(|p| p.has(kind == b"TrueType", **c, names.get(c).map(String::as_str), t))
            });
            let (wide, still): (HashMap<u32, String>, HashMap<u32, String>) =
                there.map(|(c, t)| (*c, t.clone())).partition(|(c, _)| widths.get(c).is_some_and(|w| *w > 0.0));
            codes = by_letter(&wide);
            if program.is_some() {
                signs = by_letter(&still);
            }
        }
        let place = |c: &u32| program.as_ref().filter(|_| kind == b"TrueType").and_then(|p| p.symbol(*c)).unwrap_or(0);
        let draws = drawn_words(doc, dict, base, &descriptor, &says, || says.keys().map(|c| (*c, place(c))).collect());
        Self { face, coding: None, em, down: false, sure: false, says, draws, codes, signs, widths, other: doc.at(&descriptor, "MissingWidth").number().unwrap_or(0.0) }
    }

    fn composite(doc: &Doc, dict: &Dict, base: &str) -> Self {
        let kids = doc.at(dict, "DescendantFonts");
        let kid = kids.array().and_then(|k| k.first()).map(|k| doc.resolve(k)).and_then(|k| k.dict().cloned()).unwrap_or_default();
        let descriptor = doc.dict_at(&kid, "FontDescriptor");
        let face = Face::from_name(base).told(doc, &descriptor);
        let given = doc.at(dict, "Encoding");
        let own = dict.get("Encoding").and_then(Obj::id).filter(|_| matches!(given, Obj::Stream(_))).and_then(|id| doc.data(id, Decode::General));
        let encoding = given.name().or_else(|| given.dict().and_then(|d| d.get("CMapName")).and_then(Obj::name));
        let encoding = encoding.map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
        let coding = own.as_ref().map_or_else(|| Coding::named(&encoding), |data| Coding::read(data));
        let mut widths = HashMap::new();
        let list = doc.at(&kid, "W");
        let list = list.array().unwrap_or_default();
        let mut i = 0;
        while i + 1 < list.len() && widths.len() < 0x2_0000 {
            let Some(from) = doc.resolve(&list[i]).int().and_then(|v| u32::try_from(v).ok()) else { break };
            match doc.resolve(&list[i + 1]) {
                Obj::Array(all) => {
                    widths.extend((from..).zip(all.iter().map(|w| doc.resolve(w).number().unwrap_or(0.0))));
                    i += 2;
                }
                to => {
                    let (Some(to), Some(w)) = (to.int().and_then(|v| u32::try_from(v).ok()), list.get(i + 2).and_then(Obj::number)) else { break };
                    widths.extend((from..=to.min(from.saturating_add(0xffff))).map(|c| (c, w)));
                    i += 3;
                }
            }
        }
        let mut says = to_unicode(doc, dict);
        if encoding.starts_with("Identity") {
            ligatures(&mut says, &widths);
        }
        signs::mend(&mut says, base);
        if says.is_empty() && encoding.starts_with("Uni") {
            says = (0x20..0xd800).filter_map(|c| Some((c, char::from_u32(c)?.to_string()))).collect();
            widths.clear(); // they are by glyph, which this encoding does not tell
        }
        let (mut codes, mut signs) = (HashMap::new(), HashMap::new());
        let program = Program::open(doc, &descriptor);
        let map = kid.get("CIDToGIDMap").and_then(Obj::id).and_then(|id| doc.data(id, Decode::General));
        let glyph = |number: u32| {
            map.as_ref().map_or(Some(number), |m| {
                let at = usize::try_from(number).ok()? * 2;
                Some(u32::from(*m.get(at)?) << 8 | u32::from(*m.get(at + 1)?))
            })
        };
        if let Some(p) = program.as_ref().filter(|p| says.is_empty() && own.is_none() && !p.face.is_cid_keyed()) {
            // The font knows which letters its glyphs are.
            let known = p.letters();
            says = widths.keys().filter_map(|c| Some((*c, known.get(&glyph(*c)?)?.clone()))).collect();
        }
        let mut sure = false;
        if let Some(p) = program.as_ref().filter(|_| encoding.starts_with("Identity") && map.is_none()) {
            let other = doc.at(&kid, "DW").number().unwrap_or(1000.0);
            sure = crate::mangal::mend(&mut says, usize::try_from(p.face.num_glyphs()).unwrap_or(0), |g| widths.get(&g).copied().unwrap_or(other));
        }
        if encoding == "Identity-H"
            && let Some(p) = &program
        {
            let other = doc.at(&kid, "DW").number().unwrap_or(1000.0);
            // The glyphs of a font by number are not in the order of its codes: what the file says is there, is.
            let there = says.iter().filter(|(c, t)| p.face.is_cid_keyed() || glyph(**c).is_some_and(|g| p.drawn(g, t)));
            let (wide, still): (HashMap<u32, String>, HashMap<u32, String>) =
                there.map(|(c, t)| (*c, t.clone())).partition(|(c, _)| widths.get(c).copied().unwrap_or(other) > 0.0);
            (codes, signs) = (by_letter(&wide), by_letter(&still));
        }
        // Some of its codes stand for nothing in the file's own list, but they are drawn.
        let all = || widths.keys().chain(says.keys()).filter_map(|c| Some((*c, glyph(coding.number(*c))?))).collect();
        let draws = drawn_words(doc, dict, base, &descriptor, &says, all);
        Self { face, coding: Some(coding), em: 1.0, down: encoding.ends_with("-V") || encoding == "V", sure, says, draws, codes, signs, widths, other: doc.at(&kid, "DW").number().unwrap_or(1000.0) }
    }

    /// The codes of a string.
    #[must_use]
    pub fn split(&self, bytes: &[u8]) -> Vec<u32> {
        self.parts(bytes).into_iter().map(|(code, _)| code).collect()
    }

    /// The codes of a string, each with the number of bytes it takes.
    #[must_use]
    pub fn parts(&self, bytes: &[u8]) -> Vec<(u32, usize)> {
        self.coding.as_ref().map_or_else(|| bytes.iter().map(|b| (u32::from(*b), 1)).collect(), |c| c.split(bytes))
    }

    /// The bytes of a code in a string.
    #[must_use]
    pub fn bytes(&self, code: u32) -> Vec<u8> {
        let long = self.coding.as_ref().map_or(1, |c| c.spaces.iter().filter(|(_, from, to)| (*from..=*to).contains(&code)).map(|s| s.0).min().unwrap_or(2));
        code.to_be_bytes()[4 - long.clamp(1, 4)..].to_vec()
    }

    /// Whether word spacing goes to this code.
    #[must_use]
    pub fn spaces(&self, code: u32) -> bool {
        code == 32 && self.bytes(code).len() == 1
    }

    /// The number a font of many letters has for a code.
    pub(crate) fn number_of(&self, code: u32) -> Option<u32> {
        self.coding.as_ref().map(|c| c.number(code))
    }

    /// The letters and signs of a Devanagari word that the code draws.
    #[must_use]
    pub fn draws(&self, code: u32) -> Option<&str> {
        self.draws.get(&code).map(String::as_str)
    }

    /// Whether [`Font::draws`] tells anything.
    #[must_use]
    pub fn draws_words(&self) -> bool {
        !self.draws.is_empty()
    }

    #[must_use]
    pub fn says(&self, code: u32) -> Option<&str> {
        self.says.get(&code).map(String::as_str)
    }

    /// The width of a code at 1 point.
    #[must_use]
    pub fn wide(&self, code: u32) -> f64 {
        let number = self.coding.as_ref().map_or(code, |c| c.number(code));
        self.widths.get(&number).copied().unwrap_or(self.other) / 1000.0
    }

    fn code(&self, c: char) -> Option<u32> {
        // Letters that print as another when a font has only that one.
        let plain = match c {
            '\u{a0}' | '\u{202f}' => ' ',
            '\u{ad}' | '\u{2010}' | '\u{2011}' => '-',
            other => other,
        };
        self.codes.get(&c).or_else(|| self.codes.get(&plain)).copied()
    }

    /// The code that writes `c`.
    #[must_use]
    pub fn code_of(&self, c: char) -> Option<u32> {
        self.code(c)
    }

    /// It writes its signs without room as well. Their place is right only behind the letters its maker drew them for, so
    /// this is for a font whose codes the caller knows.
    #[must_use]
    pub fn with_signs(mut self) -> Self {
        for (c, code) in &self.signs {
            self.codes.entry(*c).or_insert(*code);
        }
        self
    }

    #[must_use]
    pub fn has(&self, c: char) -> bool {
        self.code(c).is_some()
    }

    /// Its letters are not as wide as what it calls them: a file can keep its codes to itself.
    #[must_use]
    pub fn lies(&self) -> bool {
        let usual = Self::standard(&Face { family: "Helvetica".into(), ..Face::default() });
        let both: Vec<(f64, f64)> = self.told().into_iter().filter(|(c, _)| c.is_ascii_lowercase()).filter_map(|(c, w)| Some((w, usual.width(c)?))).collect();
        if both.len() < 14 {
            return false;
        }
        #[allow(clippy::cast_precision_loss)]
        let many = both.len() as f64;
        let (a, b) = both.iter().fold((0.0, 0.0), |n, w| (n.0 + w.0 / many, n.1 + w.1 / many));
        let (aa, bb, ab) = both.iter().fold((0.0, 0.0, 0.0), |n, w| (n.0 + (w.0 - a).powi(2), n.1 + (w.1 - b).powi(2), n.2 + (w.0 - a) * (w.1 - b)));
        // Letters of one width tell nothing.
        aa / many > 0.05 * 0.05 && ab < 0.3 * (aa * bb).sqrt()
    }

    /// The bytes that write `text`; `None` when a letter is missing.
    #[must_use]
    pub fn encode(&self, text: &str) -> Option<Vec<u8>> {
        let mut out = Vec::new();
        for c in text.chars() {
            let [.., high, low] = self.code(c)?.to_be_bytes();
            if self.coding.is_some() {
                out.push(high);
            }
            out.push(low);
        }
        Some(out)
    }

    /// The width of a letter it can write, at 1 point.
    #[must_use]
    pub fn width(&self, c: char) -> Option<f64> {
        self.code(c).map(|c| self.wide(c))
    }

    /// The width of a line at 1 point.
    #[must_use]
    pub fn measure(&self, text: &str) -> f64 {
        text.chars().filter_map(|c| self.width(c)).sum()
    }

    /// The width of each letter the file tells one for, also of those it can no longer write.
    #[must_use]
    pub fn told(&self) -> HashMap<char, f64> {
        let mut out = HashMap::new();
        // A part of a font can name more letters than it tells the widths of.
        let mut says: Vec<_> = self.says.iter().filter(|(c, _)| self.coding.is_some() || self.widths.contains_key(c)).collect();
        // The lowest code wins here too.
        says.sort_by_key(|s| std::cmp::Reverse(s.0));
        for (code, text) in says {
            let mut all = text.chars();
            if let (Some(c), None, Some(w)) = (all.next(), all.next(), Some(self.wide(*code)).filter(|w| *w > 0.0)) {
                out.insert(c, w);
            }
        }
        out
    }
}

/// The letters of names like "Char8F", "G88" or "G136", the number that each has in Windows. Old printer drivers wrote
/// the short ones: they count only where every name is one, since others number their glyphs that way.
fn numbered(differences: &[Obj]) -> HashMap<String, String> {
    let names: Vec<&str> = differences.iter().filter_map(|d| std::str::from_utf8(d.name()?).ok()).filter(|n| *n != ".notdef").collect();
    let number = |digits: &str, base| u8::from_str_radix(digits, base).ok().filter(|n| *n >= 0x20);
    let digits = |n: &str| n.strip_prefix('G').filter(|d| (2..=3).contains(&d.len())).map(str::to_owned);
    let base = if names.iter().any(|n| n.len() == 4) { 10 } else { 16 };
    let short: Option<Vec<u8>> = names.iter().map(|n| number(&digits(n)?, base)).collect();
    let numbers: Vec<Option<u8>> = match short {
        Some(all) => all.into_iter().map(Some).collect(),
        None => names.iter().map(|n| number(n.strip_prefix("Char").filter(|d| d.len() == 2)?, 16)).collect(),
    };
    let says = letters(&WIN);
    // Windows itself has five free places, which PDF fills with dots.
    let free = |code: u8| matches!(code, 0x81 | 0x8d | 0x8f | 0x90 | 0x9d).then(|| char::from(code).to_string());
    let text = |code: u8| free(code).or_else(|| says.get(&u32::from(code)).cloned());
    names.iter().zip(numbers).filter_map(|(n, code)| Some(((*n).to_owned(), text(code?)?))).collect()
}

fn letters(table: &[u16; 256]) -> HashMap<u32, String> {
    (0u32..).zip(table).filter_map(|(b, c)| Some((b, char::from_u32(u32::from(*c)).filter(|c| *c != '\0')?.to_string()))).collect()
}

/// The lowest code wins, so a space is 0x20 and not 0xa0.
fn by_letter(says: &HashMap<u32, String>) -> HashMap<char, u32> {
    let mut out: HashMap<char, u32> = HashMap::new();
    for (code, text) in says {
        let mut all = text.chars();
        if let (Some(c), None) = (all.next(), all.next()) {
            let held = out.entry(c).or_insert(*code);
            *held = (*held).min(*code);
        }
    }
    out
}

fn utf16(bytes: &[u8]) -> String {
    let units: Vec<u16> = bytes.chunks_exact(2).map(|b| u16::from_be_bytes([b[0], b[1]])).collect();
    String::from_utf16_lossy(&units).trim_matches('\0').to_owned()
}

/// What the file says its codes stand for.
fn to_unicode(doc: &Doc, dict: &Dict) -> HashMap<u32, String> {
    const MOST: usize = 0x2_0000;
    let mut out = HashMap::new();
    let Some(data) = dict.get("ToUnicode").and_then(Obj::id).and_then(|id| doc.data(id, Decode::General)) else { return out };
    let mut parser = Parser::new(&data);
    let mut held: Vec<Obj> = Vec::new();
    while let Some(token) = parser.token() {
        let op = match token {
            Token::Value(v) => {
                held.push(v);
                continue;
            }
            Token::Op(op) => op,
        };
        match op.as_slice() {
            b"endbfchar" => {
                for pair in held.chunks_exact(2) {
                    if let (Some(from), Some(to)) = (pair[0].string().and_then(code), pair[1].string()) {
                        out.insert(from, utf16(to));
                    }
                }
            }
            b"endbfrange" => {
                for three in held.chunks_exact(3) {
                    let (Some(from), Some(to)) = (three[0].string().and_then(code), three[1].string().and_then(code)) else { continue };
                    let count = to.saturating_sub(from).min(0xffff);
                    if out.len() > MOST {
                        break;
                    }
                    match &three[2] {
                        Obj::Array(all) => out.extend((from..=from + count).zip(all.iter().filter_map(Obj::string).map(utf16))),
                        Obj::Str(first) if first.len() >= 2 => {
                            // The last unit counts up.
                            let (start, last) = first.split_at(first.len() - 2);
                            let last = u32::from(last[0]) << 8 | u32::from(last[1]);
                            for i in 0..=count {
                                let mut now = start.to_vec();
                                now.extend_from_slice(&(last + i).to_be_bytes()[2..]);
                                out.insert(from + i, utf16(&now));
                            }
                        }
                        _ => {}
                    }
                }
            }
            _ => {}
        }
        held.clear();
    }
    out
}

/// The font itself, as the file has it.
struct Program {
    face: freetype::Face,
}

/// Which glyph each code of a simple font draws: by its name in the file's list, and by its number in the font.
#[derive(Default)]
pub(crate) struct Glyphs {
    pub names: HashMap<u32, String>,
    pub numbers: HashMap<u32, u32>,
}

/// The letter most programs mean by a byte.
pub(crate) fn usual(code: u32) -> Vec<String> {
    [&WIN, &MAC, &STANDARD].iter().filter_map(|t| letters(t).remove(&code)).collect()
}

/// The letter of a code in Adobe's standard order.
pub(crate) fn standard(code: u32) -> Option<String> {
    letters(&STANDARD).remove(&code)
}

pub(crate) fn glyphs(doc: &Doc, dict: &Dict, font: &Font) -> Glyphs {
    let mut out = Glyphs::default();
    let mut at = 0;
    for item in doc.at(&doc.dict_at(dict, "Encoding"), "Differences").array().unwrap_or_default() {
        match item {
            Obj::Int(n) => at = u32::try_from(*n).unwrap_or(256),
            Obj::Name(n) => {
                out.names.insert(at, String::from_utf8_lossy(n).into_owned());
                at += 1;
            }
            _ => {}
        }
    }
    if let Some(program) = Program::open(doc, &doc.dict_at(dict, "FontDescriptor")) {
        let truetype = dict.is("Subtype", "TrueType");
        // The letter a code draws need not be the one the file says it stands for.
        let encoding = doc.at(dict, "Encoding");
        let base = encoding.dict().map_or_else(|| encoding.clone(), |d| doc.at(d, "BaseEncoding"));
        let table = match base.name() {
            Some(b"WinAnsiEncoding") => Some(letters(&WIN)),
            Some(b"MacRomanEncoding") => Some(letters(&MAC)),
            _ => None,
        };
        let one = |c: u32| {
            let name = out.names.get(&c).map(String::as_str);
            let known = name.and_then(glyph_text).or_else(|| table.as_ref()?.get(&c).cloned());
            let text = known.as_deref().or_else(|| font.says(c)).unwrap_or_default();
            program.number(truetype, c, name, text).filter(|g| *g != 0).or_else(|| program.anywhere(c)).filter(|g| *g != 0)
        };
        out.numbers = (0..256).filter_map(|c| Some((c, one(c)?))).collect();
    }
    out
}

/// The letters of a drawn font are small pictures.
fn of_dots(doc: &Doc, dict: &Dict) -> bool {
    let all = doc.dict_at(dict, "CharProcs");
    let mut some = all.0.iter().filter_map(|(_, p)| p.id()).take(3).filter_map(|id| doc.data(id, Decode::General)).peekable();
    some.peek().is_some() && some.all(|d| d.windows(3).any(|w| w == b"BI " || w == b"BI\n" || w == b"BI\r"))
}

/// Sans when the letters are as wide as those of Helvetica rather than those of Times.
fn by_widths(says: &HashMap<u32, String>, widths: &HashMap<u32, f64>) -> Kind {
    let off = |family: &str| {
        let standard = Font::standard(&Face { family: family.into(), ..Face::default() });
        let both: Vec<(f64, f64)> = says
            .iter()
            .filter_map(|(c, t)| Some((*widths.get(c).filter(|w| **w > 0.0)?, t.chars().next().filter(|t| t.is_ascii_alphanumeric())?)))
            .filter_map(|(w, t)| Some((w, standard.width(t)?)))
            .collect();
        let (own, other) = both.iter().fold((0.0, 0.0), |n, w| (n.0 + w.0, n.1 + w.1));
        both.iter().map(|w| (w.0 / own - w.1 / other).abs()).sum::<f64>()
    };
    if off("Helvetica") < 0.8 * off("Times") { Kind::Sans } else { Kind::Serif }
}

/// How the file draws `letters`, as far as the font is in it.
pub(crate) fn shapes(doc: &Doc, dict: &Dict, font: &Font, letters: impl Iterator<Item = char>) -> Shapes {
    let kids = doc.at(dict, "DescendantFonts");
    let kid = kids.array().and_then(|k| k.first()).map(|k| doc.resolve(k)).and_then(|k| k.dict().cloned());
    let Some(program) = Program::open(doc, &doc.dict_at(kid.as_ref().unwrap_or(dict), "FontDescriptor")) else { return Shapes::new() };
    let map = kid.as_ref().and_then(|k| k.get("CIDToGIDMap")).and_then(Obj::id).and_then(|id| doc.data(id, Decode::General));
    let numbers = if kid.is_none() { glyphs(doc, dict, font).numbers } else { HashMap::new() };
    letters
        .filter_map(|c| {
            let code = font.code_of(c)?;
            let glyph = match (&kid, &map) {
                (None, _) => *numbers.get(&code)?,
                (_, None) => code,
                (_, Some(m)) => {
                    let at = usize::try_from(code).ok()? * 2;
                    u32::from(*m.get(at)?) << 8 | u32::from(*m.get(at + 1)?)
                }
            };
            Some((c, Shape { wide: font.wide(code), rounds: program.rounds(glyph)? }))
        })
        .collect()
}

impl Program {
    /// The outline of a glyph at size 1.
    fn rounds(&self, glyph: u32) -> Option<Vec<Vec<(f64, f64)>>> {
        use freetype::face::LoadFlag;
        use freetype::outline::Curve;
        self.face.load_glyph(glyph, LoadFlag::NO_SCALE | LoadFlag::NO_HINTING | LoadFlag::NO_BITMAP).ok()?;
        let outline = self.face.glyph().outline().filter(|_| self.inked())?;
        let em = f64::from(self.face.em_size()).max(1.0);
        #[allow(clippy::cast_precision_loss)]
        let at = |v: &freetype::Vector| (v.x as f64 / em, v.y as f64 / em);
        let mut out = Vec::new();
        for contour in outline.contours_iter() {
            let mut round = vec![at(contour.start())];
            for curve in contour {
                let from = *round.last()?;
                match curve {
                    Curve::Line(to) => round.push(at(&to)),
                    Curve::Bezier2(by, to) => {
                        let (by, to) = (at(&by), at(&to));
                        let near = |p: (f64, f64)| (p.0 + 2.0 / 3.0 * (by.0 - p.0), p.1 + 2.0 / 3.0 * (by.1 - p.1));
                        Shape::curve(&mut round, near(from), near(to), to);
                    }
                    Curve::Bezier3(a, b, to) => Shape::curve(&mut round, at(&a), at(&b), at(&to)),
                }
            }
            out.push(round);
        }
        Some(out)
    }

    fn open(doc: &Doc, descriptor: &Dict) -> Option<Self> {
        let id: Id = ["FontFile", "FontFile2", "FontFile3"].iter().find_map(|k| descriptor.get(k).and_then(Obj::id))?;
        let data = doc.data(id, Decode::General)?;
        let library = freetype::Library::init().ok()?;
        Some(Self { face: library.new_memory_face(Rc::new(data), 0).ok()? })
    }

    /// The glyph last loaded has points. An outline without any has no list of them that Rust may look at.
    fn inked(&self) -> bool {
        self.face.glyph().raw().outline.n_points > 0
    }

    /// Glyph `glyph` draws something; a space need not.
    fn drawn(&self, glyph: u32, text: &str) -> bool {
        use freetype::face::LoadFlag;
        glyph != 0
            && self.face.load_glyph(glyph, LoadFlag::NO_SCALE | LoadFlag::NO_HINTING | LoadFlag::NO_BITMAP).is_ok()
            && (text.trim().is_empty() || self.inked())
    }

    fn map(&self, platform: u16, encoding: u16) -> bool {
        (0..self.face.num_charmaps() as isize).any(|i| {
            let map = self.face.get_charmap(i);
            map.platform_id() == platform && map.encoding_id() == encoding && self.face.set_charmap(&map).is_ok()
        })
    }

    fn glyph(&self, code: u32) -> Option<u32> {
        self.face.get_char_index(code as usize)
    }

    /// The glyph any of its lists has for the code itself.
    fn anywhere(&self, code: u32) -> Option<u32> {
        (0..self.face.num_charmaps() as isize).find_map(|i| {
            self.face.set_charmap(&self.face.get_charmap(i)).ok()?;
            self.glyph(code).or_else(|| self.glyph(0xf000 + code))
        })
    }

    fn number(&self, truetype: bool, code: u32, name: Option<&str>, text: &str) -> Option<u32> {
        let letter = text.chars().next().map_or(0, u32::from);
        let by_name = || name.and_then(|n| self.face.get_name_index(n)).filter(|g| *g != 0);
        if truetype {
            let unicode = || self.map(3, 1).then(|| self.glyph(letter)).flatten();
            unicode().or_else(|| self.symbol(code)).or_else(by_name)
        } else {
            let letter = || self.map(3, 1).then(|| self.glyph(letter)).flatten();
            let own = || self.map(7, 2).then(|| self.glyph(code)).flatten();
            by_name().or_else(letter).or_else(own)
        }
    }

    /// The glyph for a code in a font that lists its glyphs by code, not by letter.
    fn symbol(&self, code: u32) -> Option<u32> {
        let symbol = || self.map(3, 0).then(|| self.glyph(0xf000 + code).or_else(|| self.glyph(code))).flatten();
        symbol().or_else(|| self.map(1, 0).then(|| self.glyph(code)).flatten())
    }

    fn has(&self, truetype: bool, code: u32, name: Option<&str>, text: &str) -> bool {
        self.number(truetype, code, name, text).is_some_and(|g| self.drawn(g, text))
    }

    /// The letter a glyph with a name of the maker's own stands for: "g36" is number 36.
    fn told(&self, name: &str, letters: &HashMap<u32, String>) -> Option<String> {
        let digits = name.trim_start_matches(|c: char| !c.is_ascii_digit());
        let glyph = self.face.get_name_index(name).filter(|g| *g != 0).or_else(|| digits.parse().ok())?;
        letters.get(&glyph).cloned()
    }

    /// The letter of each glyph.
    fn letters(&self) -> HashMap<u32, String> {
        let mut says: HashMap<u32, String> = HashMap::new();
        if !self.map(3, 1) && !self.map(0, 3) {
            return says;
        }
        for (c, glyph) in self.face.chars().take(0x1_0000) {
            if let Some(c) = u32::try_from(c).ok().and_then(char::from_u32) {
                let held = says.entry(glyph.get()).or_insert_with(|| c.to_string());
                if held.as_str() > c.to_string().as_str() {
                    *held = c.to_string();
                }
            }
        }
        says
    }

    /// What the codes of the font's own order say.
    fn own(&self) -> HashMap<u32, String> {
        let says = self.letters();
        for (platform, encoding) in [(7, 2), (7, 0), (1, 0), (3, 0)] {
            if self.map(platform, encoding) {
                let high = if platform == 3 { 0xf000 } else { 0 };
                let out: HashMap<u32, String> =
                    (0..256).filter_map(|c| Some((c, says.get(&self.glyph(high + c).or_else(|| self.glyph(c))?)?.clone()))).collect();
                if !out.is_empty() {
                    return out;
                }
            }
        }
        HashMap::new()
    }
}

/// Some programs tell only the last letter of letters that are drawn as one: "f" for "ff", "h" for "Th". Such a glyph is
/// as wide as all of them, and another one has the letter for itself.
fn ligatures(says: &mut HashMap<u32, String>, widths: &HashMap<u32, f64>) {
    let mut own: HashMap<char, (u32, f64)> = HashMap::new();
    for (code, text) in says.iter() {
        let (Some(c), Some(w)) = (text.chars().next().filter(|_| text.len() == 1), widths.get(code)) else { continue };
        if own.get(&c).is_none_or(|o| (o.1, o.0) > (*w, *code)) {
            own.insert(c, (*code, *w));
        }
    }
    let wide = |c: char| own.get(&c).map(|o| o.1);
    for (code, text) in says.iter_mut() {
        let Some(last) = text.chars().next().filter(|_| text.len() == 1) else { continue };
        let (Some((first, one)), Some(w)) = (own.get(&last), widths.get(code)) else { continue };
        if first == code || *w < 1.25 * one {
            continue;
        }
        let ways: &[&str] = match last { 'f' => &["ff"], 'i' => &["fi", "ffi"], 'l' => &["fl", "ffl"], 'h' => &["Th"], _ => continue };
        let far = |way: &&&str| way.chars().map(wide).sum::<Option<f64>>().map_or(f64::MAX, |sum| (sum / w - 1.0).abs());
        if let Some(way) = ways.iter().min_by(|a, b| far(a).total_cmp(&far(b))).filter(|w| far(w) < 0.2) {
            *text = (*way).to_owned();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn standard_fonts_measure() {
        let font = Font::standard(&Face::from_name("Helv"));
        assert!((font.measure("AWi é") - 2.667).abs() < 0.001);
        assert_eq!(font.encode("é€"), Some(vec![0xe9, 0x80]));
        assert_eq!(font.encode("न"), None);
    }

    #[test]
    fn letters_that_are_not_what_they_are_called() {
        let mut font = Font::standard(&Face::from_name("Helv"));
        assert!(!font.lies());
        // Each code says the letter seven further on.
        let turned: HashMap<u32, String> = (b'a'..=b'z').map(|c| (u32::from(c), char::from(b'a' + (c - b'a' + 7) % 26).to_string())).collect();
        font.says = turned;
        assert!(font.lies());
    }

    #[test]
    fn letters_that_are_named_by_their_numbers() {
        let names = |all: &[&str]| all.iter().map(|n| Obj::Name(n.as_bytes().to_vec())).collect::<Vec<_>>();
        let hex = numbered(&names(&["GA2", "G88", "G20"]));
        assert_eq!((hex["GA2"].as_str(), hex["G88"].as_str(), hex["G20"].as_str()), ("¢", "ˆ", " "));
        let tens = numbered(&names(&["G162", "G32", "G136", "G129"]));
        assert_eq!((tens["G162"].as_str(), tens["G136"].as_str(), tens["G32"].as_str()), ("¢", "ˆ", " "));
        assert_eq!(tens["G129"], "\u{81}");
        // Counted glyphs, and a font with names of other kinds too.
        assert!(numbered(&names(&["G01", "G02", "G41"])).is_empty());
        assert!(numbered(&names(&["G41", "a"])).is_empty());
        assert_eq!(numbered(&names(&["Char8F", "space", "CharB8"])), HashMap::from([("Char8F".into(), "\u{8f}".into()), ("CharB8".into(), "¸".into())]));
    }

    #[test]
    fn names_from_old_windows() {
        assert_eq!(named(b"ABCDEF+\xba\xda\xcc\xe5,Bold"), "ABCDEF+SimHei,Bold");
        assert_eq!(named(b"Arial"), "Arial");
    }

    #[test]
    fn joined_letters_told_as_one_are_whole_again() {
        let told = [(1, "f", 300.0), (2, "i", 250.0), (3, "T", 600.0), (4, "h", 500.0), (5, "f", 600.0), (6, "i", 540.0), (7, "h", 1080.0), (8, "i", 830.0), (9, "h", 505.0), (10, "T", 900.0)];
        let mut says: HashMap<u32, String> = told.iter().map(|t| (t.0, t.1.to_owned())).collect();
        ligatures(&mut says, &told.iter().map(|t| (t.0, t.2)).collect());
        assert_eq!((1..=10).map(|c| says[&c].as_str()).collect::<Vec<_>>(), ["f", "i", "T", "h", "ff", "fi", "Th", "ffi", "h", "T"]);
    }
}
