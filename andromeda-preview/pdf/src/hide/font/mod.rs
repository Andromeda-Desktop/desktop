//! A font in a file often has only the letters the file writes, numbered as they first came: one whose only words are
//! hidden still spells them. So a font that lost letters is made again with those that are left, in alphabetical order.

mod cff;
mod sfnt;
mod type1;

use crate::doc::{Doc, packed};
use crate::indic;
use crate::fonts::{Font, glyphs, usual};
use crate::object::{Dict, Id, Obj, Parser, Token, numbers};
use crate::placed::inherited;
use crate::qpdf::Decode;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};

/// Codes of a font by their old ones.
type Codes = BTreeMap<u32, u32>;

/// Contents that name fonts: streams that are read as one, and their fonts by name.
struct Text {
    parts: Vec<Id>,
    fonts: BTreeMap<String, Id>,
}

/// Another string in the place of one that a font writes.
type Write<'a> = dyn FnMut(Id, &[u8]) -> Option<Vec<u8>> + 'a;

/// Follows contents for the strings they show. `write` gives another one in its place; the new contents when it did.
fn follow(data: &[u8], fonts: &BTreeMap<String, Id>, font: &mut Option<Id>, write: &mut Write) -> Option<Vec<u8>> {
    let mut parser = Parser::new(data);
    let mut kept = Vec::new();
    let mut last: Option<(Obj, usize, usize)> = None;
    let mut first = None;
    let mut out = Vec::new();
    let mut copied = 0;
    loop {
        let from = parser.at();
        let op = match parser.token() {
            Some(Token::Value(v)) => {
                if first.is_none() {
                    first = Some(v.clone());
                }
                last = Some((v, from, parser.at()));
                continue;
            }
            Some(Token::Op(op)) => op,
            None => break,
        };
        match op.as_slice() {
            b"q" if kept.len() < 512 => kept.push(*font),
            b"Q" => *font = kept.pop().unwrap_or(*font),
            b"Tf" => *font = first.as_ref().and_then(Obj::name).and_then(|n| fonts.get(String::from_utf8_lossy(n).as_ref())).copied(),
            b"Tj" | b"TJ" | b"'" | b"\"" => {
                if let (Some(font), Some((mut shown, from, to))) = (*font, last.take()) {
                    let mut changed = false;
                    let mut one = |o: &mut Obj| {
                        if let Obj::Str(bytes) = o
                            && let Some(new) = write(font, bytes)
                        {
                            *bytes = new;
                            changed = true;
                        }
                    };
                    match &mut shown {
                        Obj::Array(all) => all.iter_mut().for_each(one),
                        other => one(other),
                    }
                    if changed {
                        out.extend_from_slice(&data[copied..from]);
                        out.push(b' ');
                        shown.write(&mut out);
                        copied = to;
                    }
                }
            }
            b"ID" => {
                let from = parser.at();
                let end = data[from.min(data.len())..].windows(4).position(|w| w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric());
                parser.seek(end.map_or(data.len(), |e| from + e + 3));
            }
            _ => {}
        }
        (first, last) = (None, None);
    }
    (copied > 0).then(|| {
        out.extend_from_slice(&data[copied..]);
        out
    })
}

fn named(doc: &Doc, resources: &Dict) -> BTreeMap<String, Id> {
    doc.dict_at(resources, "Font").0.iter().filter_map(|(k, v)| Some((String::from_utf8_lossy(k).into_owned(), v.id()?))).collect()
}

/// All contents of the document that show words; `None` when some do not say which fonts they mean.
fn texts(doc: &Doc) -> Option<Vec<Text>> {
    let mut out = Vec::new();
    for page in doc.pages().iter() {
        let object = doc.get(page.id);
        let Some(dict) = object.dict() else { continue };
        let parts = match dict.get("Contents") {
            Some(Obj::Ref(id)) => match doc.get(*id) {
                Obj::Array(all) => all.iter().filter_map(Obj::id).collect(),
                _ => vec![*id],
            },
            Some(Obj::Array(all)) => all.iter().filter_map(Obj::id).collect(),
            _ => Vec::new(),
        };
        out.push(Text { parts, fonts: named(doc, &inherited(doc, dict, "Resources")) });
    }
    let mut letters: HashMap<Id, Option<Dict>> = HashMap::new();
    let all = doc.reachable();
    for id in &all {
        let object = doc.get(*id);
        if let Some(dict) = object.dict().filter(|d| d.is("Subtype", "Type3")) {
            let own = dict.has("Resources").then(|| doc.dict_at(dict, "Resources"));
            letters.extend(doc.dict_at(dict, "CharProcs").0.iter().filter_map(|(_, v)| Some((v.id()?, own.clone()))));
        }
    }
    let mut loose = Vec::new();
    for id in all {
        let Obj::Stream(stream) = doc.get(id) else { continue };
        let is_letter = letters.get(&id);
        if !stream.dict.is("Subtype", "Form") && !stream.dict.has("PatternType") && is_letter.is_none() {
            continue;
        }
        let own = if stream.dict.has("Resources") { Some(doc.dict_at(&stream.dict, "Resources")) } else { is_letter.cloned().flatten() };
        if let Some(own) = own {
            out.push(Text { parts: vec![id], fonts: named(doc, &own) });
        } else if doc.data(id, Decode::General).is_some_and(|d| d.windows(3).any(|w| &w[..2] == b"Tf" && !w[2].is_ascii_alphanumeric())) {
            loose.push(id);
        }
    }
    // These write with the fonts of whoever draws them: a name that means one font everywhere is that one.
    let mut every: BTreeMap<String, BTreeSet<Id>> = BTreeMap::new();
    for (name, id) in out.iter().flat_map(|t| &t.fonts) {
        every.entry(name.clone()).or_default().insert(*id);
    }
    if !loose.is_empty() && every.values().any(|ids| ids.len() > 1) {
        return None;
    }
    let fonts: BTreeMap<String, Id> = every.into_iter().filter_map(|(name, ids)| Some((name, ids.into_iter().next()?))).collect();
    out.extend(loose.into_iter().map(|id| Text { parts: vec![id], fonts: fonts.clone() }));
    Some(out)
}

/// The fonts that typing into a form uses.
fn of_form(doc: &Doc) -> HashSet<Id> {
    named(doc, &doc.dict_at(&doc.dict_at(&doc.root(), "AcroForm"), "DR")).into_values().collect()
}

/// The fonts that states of drawing name: which words are written with those is not followed.
fn of_states(doc: &Doc) -> HashSet<Id> {
    let mut out: HashSet<Id> = HashSet::new();
    for id in doc.reachable() {
        let object = doc.get(id);
        let Some(dict) = object.dict() else { continue };
        let states = doc.dict_at(&doc.dict_at(dict, "Resources"), "ExtGState");
        for state in states.0.iter().filter_map(|(_, s)| doc.resolve(s).dict().cloned()).chain([dict.clone()]) {
            if let Obj::Array(all) = doc.at(&state, "Font") {
                out.extend(all.first().and_then(Obj::id));
            }
        }
    }
    out
}

/// Where the font's shapes are.
fn program(doc: &Doc, font: &Dict) -> Option<(Id, &'static str)> {
    let holder = descendant(doc, font).unwrap_or_else(|| font.clone());
    let descriptor = doc.dict_at(&holder, "FontDescriptor");
    ["FontFile", "FontFile2", "FontFile3"].into_iter().find_map(|k| Some((descriptor.get(k)?.id()?, k)))
}

fn descendant(doc: &Doc, font: &Dict) -> Option<Dict> {
    if !font.is("Subtype", "Type0") {
        return None;
    }
    let kid = doc.at(font, "DescendantFonts").array()?.first()?.clone();
    doc.resolve(&kid).dict().cloned()
}

/// Makes the fonts that lost letters again, without them. How many could not be: they have letters no page shows.
pub(super) fn trim(doc: &mut Doc, lost: &BTreeSet<Id>) -> usize {
    if lost.is_empty() {
        return 0;
    }
    // Fonts can share their shapes.
    let shapes: HashSet<Id> = lost.iter().filter_map(|id| program(doc, doc.get(*id).dict()?).map(|p| p.0)).collect();
    let mut wanted: BTreeSet<Id> = lost.clone();
    for id in doc.reachable() {
        let object = doc.get(id);
        if object.dict().is_some_and(|d| d.has("Subtype") && (d.has("FontDescriptor") || d.has("DescendantFonts")) && !d.is("Type", "FontDescriptor") && !d.has("CIDSystemInfo") && program(doc, d).is_some_and(|p| shapes.contains(&p.0))) {
            wanted.insert(id);
        }
    }
    let (typed, states) = (of_form(doc), of_states(doc));
    let Some(texts) = texts(doc) else { return lost.len()};
    let fonts: HashMap<Id, Font> = wanted.iter().filter_map(|id| Some((*id, Font::read(doc, doc.get(*id).dict()?)))).collect();
    let mut used: BTreeMap<Id, BTreeSet<u32>> = wanted.iter().map(|id| (*id, BTreeSet::new())).collect();
    let mut seen: HashMap<Id, &BTreeMap<String, Id>> = HashMap::new();
    let mut twice: HashSet<Id> = HashSet::new();
    let ours = |t: &BTreeMap<String, Id>| t.iter().filter(|(_, id)| wanted.contains(id)).map(|(k, v)| (k.clone(), *v)).collect::<BTreeMap<_, _>>();
    for text in &texts {
        let mut font = None;
        for part in &text.parts {
            let Some(data) = doc.data(*part, Decode::General) else { continue };
            _ = follow(&data, &text.fonts, &mut font, &mut |id, bytes| {
                if let (Some(font), Some(used)) = (fonts.get(&id), used.get_mut(&id)) {
                    used.extend(font.split(bytes));
                }
                None
            });
            // The same contents under other names cannot be written once for both.
            if let Some(before) = seen.insert(*part, &text.fonts) {
                let (a, b) = (ours(before), ours(&text.fonts));
                if a != b {
                    twice.extend(a.into_values().chain(b.into_values()));
                }
            }
        }
    }
    let mut left = 0;
    let mut maps: HashMap<Id, Codes> = HashMap::new();
    let mut unused = HashSet::new();
    for (id, used) in &used {
        if (!used.is_empty() || states.contains(id)) && says_nothing(doc, *id, used.len()) {
            continue; // its letters stay as they are
        }
        if twice.contains(id) || states.contains(id) {
            left += 1;
        } else if used.is_empty() {
            unused.insert(*id);
        } else {
            match again(doc, *id, &fonts[id], used, typed.contains(id)) {
                Some(codes) => _ = maps.insert(*id, codes),
                None => left += 1,
            }
        }
    }
    let mut written = HashSet::new();
    for text in texts {
        let mut font = None;
        for part in &text.parts {
            let Some(data) = doc.data(*part, Decode::General) else { continue };
            let new = follow(&data, &text.fonts, &mut font, &mut |id, bytes| {
                let (codes, font) = (maps.get(&id)?, &fonts[&id]);
                let mut out = Vec::with_capacity(bytes.len());
                // A font of many letters has two bytes to a code from now on.
                let long = if font.number_of(0).is_some() { 2 } else { 1 };
                for code in font.split(bytes) {
                    out.extend_from_slice(&codes.get(&code).copied().unwrap_or(0).to_be_bytes()[4 - long..]);
                }
                (out != bytes).then_some(out)
            });
            if let (Some(new), true) = (new, written.insert(*part))
                && let Obj::Stream(old) = doc.get(*part)
            {
                let mut dict = old.dict;
                for key in ["Filter", "DecodeParms", "Length"] {
                    dict.remove(key);
                }
                doc.set(*part, packed(dict, new));
            }
        }
    }
    if !unused.is_empty() {
        for id in doc.reachable() {
            let mut object = doc.get(id);
            if forget(&mut object, &unused) {
                doc.set(id, object);
            }
        }
        for id in unused {
            doc.free(id);
        }
    }
    left
}

/// Lists of fonts without these.
fn forget(object: &mut Obj, fonts: &HashSet<Id>) -> bool {
    let dict = match object {
        Obj::Dict(d) => d,
        Obj::Stream(s) => &mut s.dict,
        Obj::Array(all) => return all.iter_mut().fold(false, |did, o| forget(o, fonts) | did),
        _ => return false,
    };
    let before = dict.0.len();
    dict.0.retain(|(_, v)| v.id().is_none_or(|id| !fonts.contains(&id)));
    let gone = dict.0.len() != before;
    dict.0.iter_mut().fold(gone, |did, (_, v)| forget(v, fonts) | did)
}

/// `ABCDEF+Name`: a font with some of its letters.
fn is_part(doc: &Doc, font: &Dict) -> bool {
    doc.at(font, "BaseFont").name().is_some_and(|n| n.len() > 7 && n[6] == b'+' && n[..6].iter().all(u8::is_ascii_uppercase))
}

/// What a font says with these letters only, in their new order.
fn cmap(name: &str, says: &BTreeMap<u32, String>, bytes: usize) -> Vec<u8> {
    use std::fmt::Write as _;
    let mut out = format!("/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CMapName /{name} def\n/CMapType 2 def\n1 begincodespacerange\n");
    let wide = bytes * 2;
    _ = writeln!(out, "<{:0wide$x}> <{}>\nendcodespacerange", 0, "ff".repeat(bytes));
    let all: Vec<(&u32, &String)> = says.iter().collect();
    for some in all.chunks(100) {
        _ = writeln!(out, "{} beginbfchar", some.len());
        for (code, text) in some {
            _ = write!(out, "<{code:0wide$x}> <");
            for unit in text.encode_utf16() {
                _ = write!(out, "{unit:04x}");
            }
            out.push_str(">\n");
        }
        out.push_str("endbfchar\n");
    }
    out.push_str("endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
    out.into_bytes()
}

/// It has none of its letters in the file, or far more than the file writes: they do not tell what was written.
fn says_nothing(doc: &Doc, id: Id, used: usize) -> bool {
    let object = doc.get(id);
    let Some(dict) = object.dict() else { return true };
    if dict.is("Subtype", "Type3") {
        return false;
    }
    let Some((file, _)) = program(doc, dict) else { return true };
    !is_part(doc, dict) && doc.data(file, Decode::General).as_deref().and_then(count).is_some_and(|all| all > used * 2 + 20)
}

/// `fixed`: something else than the pages writes with its codes too.
fn again(doc: &mut Doc, id: Id, font: &Font, used: &BTreeSet<u32>, fixed: bool) -> Option<Codes> {
    let dict = doc.get(id).dict().cloned()?;
    let shapes = program(doc, &dict).and_then(|(id, _)| doc.data(id, Decode::General));
    if let Some(kid) = descendant(doc, &dict) {
        if fixed { None } else { composite(doc, id, dict, kid, font, used, shapes.as_deref()) }
    } else {
        simple(doc, id, dict, font, used, shapes.as_deref(), fixed)
    }
}

/// How many shapes a font has.
fn count(data: &[u8]) -> Option<usize> {
    match sfnt::table(data, b"CFF ") {
        Some(cff) => cff::count(cff),
        None if sfnt::table(data, b"glyf").is_some() => sfnt::count(data),
        None if data.first() == Some(&1) => cff::count(data),
        None => type1::count(data),
    }
}

/// The letters in the order of what they say, so that nothing tells which came first.
fn ordered(font: &Font, used: &BTreeSet<u32>) -> Vec<u32> {
    let mut all: Vec<u32> = used.iter().copied().collect();
    all.sort_by(|a, b| {
        let key = |c: u32| font.says(c).unwrap_or("\u{10ffff}");
        key(*a).cmp(key(*b)).then(font.wide(*a).total_cmp(&font.wide(*b))).then(a.cmp(b))
    });
    all
}

fn put_program(doc: &mut Doc, holder: &mut Dict, key: &str, kind: Option<&str>, data: Vec<u8>, parts: Option<[usize; 3]>) {
    let mut descriptor = doc.dict_at(holder, "FontDescriptor");
    for old in ["FontFile", "FontFile2", "FontFile3", "CharSet", "CIDSet"] {
        descriptor.remove(old);
    }
    let mut dict = Dict::new();
    if let Some(kind) = kind {
        dict.set("Subtype", kind);
    }
    if let Some(parts) = parts {
        for (name, long) in ["Length1", "Length2", "Length3"].into_iter().zip(parts) {
            dict.set(name, i64::try_from(long).unwrap_or(0));
        }
    } else if key == "FontFile2" {
        dict.set("Length1", i64::try_from(data.len()).unwrap_or(0));
    }
    let file = doc.add(packed(dict, data));
    descriptor.set(key, Obj::Ref(file));
    let descriptor = doc.add(descriptor);
    holder.set("FontDescriptor", Obj::Ref(descriptor));
}

#[allow(clippy::too_many_arguments)]
fn composite(doc: &mut Doc, id: Id, mut dict: Dict, mut kid: Dict, font: &Font, used: &BTreeSet<u32>, shapes: Option<&[u8]>) -> Option<Codes> {
    let shapes = shapes?;
    let own = matches!(doc.at(&dict, "Encoding"), Obj::Stream(_)) && !font.down;
    if !own && !["Identity-H", "Identity-V"].iter().any(|e| dict.is("Encoding", e)) || kid.has("W2") {
        return None;
    }
    if own {
        dict.set("Encoding", "Identity-H");
    }
    let map = kid.get("CIDToGIDMap").and_then(Obj::id).and_then(|id| doc.data(id, Decode::General));
    let truetype = kid.is("Subtype", "CIDFontType2");
    let all: Vec<u32> = ordered(font, used).into_iter().filter(|c| *c != 0).collect();
    let glyph = |code: u32| {
        map.as_ref().filter(|_| truetype).map_or(code, |m| {
            let at = code as usize * 2;
            m.get(at..at + 2).map_or(0, |b| u32::from(b[0]) << 8 | u32::from(b[1]))
        })
    };
    let glyphs: Vec<u32> = all.iter().map(|c| Some(glyph(font.number_of(*c)?))).collect::<Option<_>>()?;
    let cff = sfnt::table(shapes, b"CFF ").or_else(|| (sfnt::table(shapes, b"glyf").is_none()).then_some(shapes));
    let (key, kind, data) = match cff {
        Some(cff) => ("FontFile3", Some("CIDFontType0C"), cff::again(cff, &glyphs, true)?),
        None => ("FontFile2", None, sfnt::again(shapes, &glyphs, None)?),
    };
    if truetype && cff.is_some() {
        return None;
    }
    let codes: Codes = all.iter().copied().zip(1..).chain([(0, 0)]).collect();
    let mut widths = vec![Obj::Int(0), Obj::Array(vec![Obj::Real(font.wide(0) * 1000.0)]), Obj::Int(1)];
    widths.push(numbers(&all.iter().map(|c| font.wide(*c) * 1000.0).collect::<Vec<_>>()));
    kid.set("W", widths);
    kid.remove("CIDToGIDMap");
    if truetype {
        kid.set("CIDToGIDMap", "Identity");
    }
    put_program(doc, &mut kid, key, kind, data, None);
    let kid = doc.add(kid); // another font may still have the old one
    dict.set("DescendantFonts", vec![Obj::Ref(kid)]);
    set_says(doc, &mut dict, font, &codes, 2);
    doc.set(id, dict);
    Some(codes)
}

/// Letters that are drawn as one, in letters: a search for "file" finds them.
fn apart(text: &str) -> String {
    let one = |c: char| match c {
        '\u{fb00}' => "ff".to_owned(),
        '\u{fb01}' => "fi".to_owned(),
        '\u{fb02}' => "fl".to_owned(),
        '\u{fb03}' => "ffi".to_owned(),
        '\u{fb04}' => "ffl".to_owned(),
        c => c.to_string(),
    };
    text.chars().map(one).collect()
}

/// The font keeps none of the tables that told what its Devanagari glyphs draw: its list says it from now on.
fn set_says(doc: &mut Doc, dict: &mut Dict, font: &Font, codes: &Codes, bytes: usize) {
    let says: BTreeMap<u32, String> = codes.iter().filter_map(|(old, new)| Some((*new, font.draws(*old).map_or_else(|| font.says(*old).map(apart), |t| Some(indic::listed(t)))?))).collect();
    dict.remove("ToUnicode");
    if !says.is_empty() {
        let name = if font.draws_words() { indic::TOLD } else { "Adobe-Identity-UCS" };
        let says = doc.add(packed(Dict::new(), cmap(name, &says, bytes)));
        dict.set("ToUnicode", Obj::Ref(says));
    }
}

fn simple(doc: &mut Doc, id: Id, mut dict: Dict, font: &Font, used: &BTreeSet<u32>, shapes: Option<&[u8]>, fixed: bool) -> Option<Codes> {
    let glyphs = glyphs(doc, &dict, font);
    let mut told = dict.has("ToUnicode");
    // A code that is its letter tells nothing; numbers given one by one tell which letter came first.
    let plain = used.iter().filter(|c| font.says(**c).is_some_and(|t| usual(**c).iter().any(|u| u == t))).count();
    let codes: Codes = if fixed || plain * 2 >= used.len() {
        used.iter().map(|c| (*c, *c)).collect()
    } else {
        let free = (33..127).chain(161..256).chain(1..32).chain(127..161);
        let own = used.contains(&32).then_some((32, 32));
        ordered(font, used).into_iter().filter(|c| *c != 32).zip(free).chain(own).collect()
    };
    if codes.len() != used.len() {
        return None;
    }
    // By their new codes.
    let all: BTreeMap<u32, u32> = codes.iter().map(|(old, new)| (*new, *old)).collect();
    let mut names: BTreeMap<u32, String> = BTreeMap::new();
    if dict.is("Subtype", "Type3") {
        let old = doc.dict_at(&dict, "CharProcs");
        let mut new = Dict::new();
        for (n, (code, before)) in all.iter().enumerate() {
            if let Some(draws) = glyphs.names.get(before).and_then(|name| old.get(name)) {
                // A usual name says what the letter is; one of a number says when it came.
                let name = if code == before { glyphs.names[before].clone() } else { format!("g{}", n + 1) };
                new.set(&name, draws.clone());
                names.insert(*code, name);
            }
        }
        dict.set("CharProcs", new);
    } else {
        let shapes = shapes?;
        // One that is not found would be gone from the page.
        if sfnt::table(shapes, b"head").is_some() || shapes.first() == Some(&1) {
            let blank = |c: &u32| font.says(*c).is_none_or(|t| t.trim().is_empty());
            if all.values().any(|c| !glyphs.numbers.contains_key(c) && !blank(c)) {
                return None;
            }
        }
        let numbers: Vec<u32> = all.values().map(|c| glyphs.numbers.get(c).copied().unwrap_or(0)).collect();
        let cff = sfnt::table(shapes, b"CFF ").or_else(|| (shapes.first() == Some(&1)).then_some(shapes).filter(|_| sfnt::table(shapes, b"glyf").is_none()));
        if let Some(cff) = cff {
            let data = cff::again(cff, &numbers, false)?;
            told = true;
            names.extend(all.keys().zip(1..).map(|(code, n): (_, usize)| (*code, format!("g{n}"))));
            put_program(doc, &mut dict, "FontFile3", Some("Type1C"), data, None);
        } else if sfnt::table(shapes, b"glyf").is_some() {
            let map: Vec<(u32, u32)> = all.keys().copied().zip(1..).collect();
            let data = sfnt::again(shapes, &numbers, Some(&map))?;
            told = true;
            put_program(doc, &mut dict, "FontFile2", None, data, None);
            let mut descriptor = doc.dict_at(&dict, "FontDescriptor");
            let flags = descriptor.get("Flags").and_then(Obj::int).unwrap_or(0) & !32 | 4;
            descriptor.set("Flags", flags);
            let descriptor = doc.add(descriptor);
            dict.set("FontDescriptor", Obj::Ref(descriptor));
        } else {
            let (data, parts, own) = type1::again(shapes, &all.values().map(|c| (*c, glyphs.names.get(c).cloned(), font.says(*c).map(str::to_owned))).collect::<Vec<_>>())?;
            names.extend(all.iter().filter_map(|(code, before)| Some((*code, own.get(before)?.clone()))));
            put_program(doc, &mut dict, "FontFile", None, data, Some(parts));
        }
    }
    dict.remove("Encoding");
    if !names.is_empty() {
        let mut list = Vec::new();
        let mut next = None;
        for (code, name) in names {
            if next != Some(code) {
                list.push(Obj::Int(code.into()));
            }
            list.push(Obj::Name(name.into_bytes()));
            next = Some(code + 1);
        }
        dict.set("Encoding", Dict::new().with("Type", "Encoding").with("Differences", list));
    }
    let widths = doc.numbers_at(&dict, "Widths");
    let first = doc.at(&dict, "FirstChar").int().and_then(|v| u32::try_from(v).ok()).unwrap_or(0);
    let (from, to) = (*all.keys().next()?, *all.keys().next_back()?);
    let wide = |code: u32| all.get(&code).and_then(|old| widths.get(old.checked_sub(first)? as usize)).copied().unwrap_or(0.0);
    dict.set("FirstChar", i64::from(from));
    dict.set("LastChar", i64::from(to));
    dict.set("Widths", numbers(&(from..=to).map(wide).collect::<Vec<_>>()));
    if told || codes.iter().any(|(a, b)| a != b) {
        set_says(doc, &mut dict, font, &codes, 1);
    }
    doc.set(id, dict);
    Some(codes)
}
