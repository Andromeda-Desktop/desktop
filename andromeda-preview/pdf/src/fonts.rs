//! The fonts of a file: what their codes say, how wide they are, and which letters they can still write. A font in a
//! file often holds only the letters already in use, so every letter is looked up in the font itself.

use crate::doc::Doc;
use crate::encoding::{Face, glyph_text};
use crate::object::{Dict, Id, Obj, Parser, Token};
use crate::qpdf::Decode;
use crate::tables::{MAC, PDF_DOC, STANDARD, WIN};
use std::collections::HashMap;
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
        Self { face: face.clone(), em: 1.0, says, codes, widths, ..Self::default() }
    }

    /// One the file does not have: fonts of this computer write all of it.
    #[must_use]
    pub fn missing(face: Face) -> Self {
        Self { face, em: 1.0, ..Self::default() }
    }

    #[must_use]
    pub fn read(doc: &Doc, dict: &Dict) -> Self {
        let base = doc.at(dict, "BaseFont").name().map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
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
        let mut says = if symbols { HashMap::new() } else { letters(table) };
        if own && let Some(p) = &program {
            // The font's own order, where it has one.
            let known = p.own();
            if !known.is_empty() {
                says = known;
            }
        }
        let letters = program.as_ref().map(Program::letters).unwrap_or_default();
        let mut names: HashMap<u32, String> = HashMap::new();
        if let Some(d) = encoding.dict() {
            let mut at = 0;
            for item in doc.at(d, "Differences").array().unwrap_or_default() {
                match item {
                    Obj::Int(n) => at = u32::try_from(*n).unwrap_or(256),
                    Obj::Name(n) => {
                        let name = String::from_utf8_lossy(n).into_owned();
                        let text = glyph_text(&name).or_else(|| program.as_ref()?.told(&name, &letters));
                        // A name of the maker's own says nothing: then the code is most often the letter.
                        if let Some(text) = text {
                            says.insert(at, text);
                        }
                        names.insert(at, name);
                        at += 1;
                    }
                    _ => {}
                }
            }
        }
        let given = to_unicode(doc, dict);
        says.extend(given);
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
        let (mut codes, mut signs) = (HashMap::new(), HashMap::new());
        if !drawn && !symbols && (program.is_some() || !inside) {
            let there = says.iter().filter(|(c, t)| {
                widths.contains_key(c) && program.as_ref().is_none_or(|p| p.has(kind == b"TrueType", **c, names.get(c).map(String::as_str), t))
            });
            let (wide, still): (HashMap<u32, String>, HashMap<u32, String>) =
                there.map(|(c, t)| (*c, t.clone())).partition(|(c, _)| widths.get(c).is_some_and(|w| *w > 0.0));
            codes = by_letter(&wide);
            if program.is_some() {
                signs = by_letter(&still);
            }
        }
        Self { face, coding: None, em, down: false, says, codes, signs, widths, other: doc.at(&descriptor, "MissingWidth").number().unwrap_or(0.0) }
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
        Self { face, coding: Some(coding), em: 1.0, down: encoding.ends_with("-V") || encoding == "V", says, codes, signs, widths, other: doc.at(&kid, "DW").number().unwrap_or(1000.0) }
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
        for (code, text) in self.says.iter().filter(|(c, _)| self.coding.is_some() || self.widths.contains_key(c)) {
            let mut all = text.chars();
            if let (Some(c), None, Some(w)) = (all.next(), all.next(), Some(self.wide(*code)).filter(|w| *w > 0.0)) {
                out.insert(c, w);
            }
        }
        out
    }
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

impl Program {
    fn open(doc: &Doc, descriptor: &Dict) -> Option<Self> {
        let id: Id = ["FontFile", "FontFile2", "FontFile3"].iter().find_map(|k| descriptor.get(k).and_then(Obj::id))?;
        let data = doc.data(id, Decode::General)?;
        let library = freetype::Library::init().ok()?;
        Some(Self { face: library.new_memory_face(Rc::new(data), 0).ok()? })
    }

    /// Glyph `glyph` draws something; a space need not.
    fn drawn(&self, glyph: u32, text: &str) -> bool {
        use freetype::face::LoadFlag;
        glyph != 0
            && self.face.load_glyph(glyph, LoadFlag::NO_SCALE | LoadFlag::NO_HINTING | LoadFlag::NO_BITMAP).is_ok()
            && (text.trim().is_empty() || self.face.glyph().outline().is_some_and(|o| !o.points().is_empty()))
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
            let symbol = || self.map(3, 0).then(|| self.glyph(0xf000 + code).or_else(|| self.glyph(code))).flatten();
            let mac = || self.map(1, 0).then(|| self.glyph(code)).flatten();
            unicode().or_else(symbol).or_else(mac).or_else(by_name)
        } else {
            let letter = || self.map(3, 1).then(|| self.glyph(letter)).flatten();
            let own = || self.map(7, 2).then(|| self.glyph(code)).flatten();
            by_name().or_else(letter).or_else(own)
        }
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
}
