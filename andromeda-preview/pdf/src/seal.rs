//! Seals: signatures made with a certificate. [`read`] says who sealed a file and what changed since; [`Doc::sealed`]
//! makes the file with an open place for a new one, which whoever holds the certificate's key fills in.
//!
//! A seal covers the bytes the file had then, and later changes come after them. So the file as it was sealed is still
//! inside, and comparing the two says what changed. Only what a reader knows to be harmless counts as such: anything
//! else that can show on a page counts as altered, whatever the file says about it.

use crate::cms::{self, Signer, State};
use crate::doc::{Doc, Snapshot, packed};
use crate::form::change_form;
use crate::marks::{Picture, change_list, now, picture_of, put, style_of, upright};
use crate::near::Type;
use crate::object::{Dict, Id, Obj, decode_text, numbers};
use crate::qpdf::{Decode, Error, Qpdf, Write};
use crate::text::{Frame, draw, measure};
use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::rc::Rc;

/// Something that changed after a seal.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Change {
    /// What a page shows by itself.
    Page(u32),
    /// Pages came, went or moved.
    Pages,
    /// A mark or a field went from a page.
    Removed(u32),
    /// Something else that can change what the file shows or does.
    Other,
    /// A field, by its name.
    Filled(String),
    /// A note, a highlight, typed words and the like, new or changed.
    Marked(u32),
    /// Another seal that shows there. It could show anything, so it is not left out.
    Sealed(u32),
}

impl Change {
    /// Not one of the things people do to a sealed file, like filling in the next field.
    #[must_use]
    pub const fn alters(&self) -> bool {
        matches!(self, Self::Page(_) | Self::Pages | Self::Removed(_) | Self::Other)
    }
}

#[derive(Clone, Debug, Default)]
pub struct Seal {
    pub signer: Signer,
    /// The page of its box and the box as the page shows, when it has one that shows.
    pub page: Option<u32>,
    pub area: [f64; 4],
    pub reason: String,
    /// Only a time service's word that the file existed then.
    pub time_only: bool,
    /// The file as it was sealed ends here.
    pub end: usize,
    pub changes: Vec<Change>,
    /// The changes go beyond what the one who sealed it allowed, or beyond what is harmless.
    pub altered: bool,
}

const MOST: usize = 64;
const MOST_CHANGES: usize = 200;

/// A file as it is, never repaired: object numbers stay.
struct File {
    q: Qpdf,
    known: RefCell<HashMap<Id, Rc<(Obj, bool)>>>,
}

impl File {
    fn open(bytes: Snapshot, password: &[u8]) -> Option<Self> {
        Some(Self { q: Qpdf::open(bytes, password).ok()?, known: RefCell::default() })
    }

    fn get(&self, id: Id) -> Rc<(Obj, bool)> {
        if let Some(known) = self.known.borrow().get(&id) {
            return Rc::clone(known);
        }
        let read = Rc::new(self.q.object(id));
        self.known.borrow_mut().insert(id, Rc::clone(&read));
        read
    }

    fn resolve(&self, object: &Obj) -> Obj {
        let mut object = object.clone();
        for _ in 0..32 {
            match object {
                Obj::Ref(id) => object = self.get(id).0.clone(),
                _ => return object,
            }
        }
        Obj::Null
    }

    fn at(&self, dict: &Dict, key: &str) -> Obj {
        dict.get(key).map(|v| self.resolve(v)).unwrap_or_default()
    }

    fn dict(&self, id: Id) -> Dict {
        self.get(id).0.dict().cloned().unwrap_or_default()
    }

    fn trailer(&self) -> Dict {
        self.q.trailer().dict().cloned().unwrap_or_default()
    }

    fn root(&self) -> Dict {
        self.trailer().get("Root").and_then(Obj::id).map(|id| self.dict(id)).unwrap_or_default()
    }

    /// The pages in order, each with what it takes from the nodes above it.
    fn pages(&self) -> Vec<(Id, Dict)> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        let mut waiting: Vec<(Id, Dict)> = self.root().get("Pages").and_then(Obj::id).map(|id| (id, Dict::new())).into_iter().collect();
        while let Some((id, above)) = waiting.pop() {
            if !seen.insert(id) || out.len() > 200_000 {
                continue;
            }
            let own = self.dict(id);
            let mut pass = above;
            for key in ["Resources", "MediaBox", "CropBox", "Rotate"] {
                if let Some(v) = own.get(key) {
                    pass.set(key, v.clone());
                }
            }
            if let Some(kids) = self.at(&own, "Kids").array() {
                waiting.extend(kids.iter().rev().filter_map(Obj::id).map(|k| (k, pass.clone())));
            } else {
                out.push((id, pass));
            }
        }
        out
    }

    fn marks(&self, page: Id) -> Vec<Obj> {
        self.at(&self.dict(page), "Annots").array().unwrap_or_default().to_vec()
    }

    /// Every field with a value or a box of its own: its object, its name, its kind and its value.
    fn fields(&self) -> Vec<Entry> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        let form = self.at(&self.root(), "AcroForm").dict().cloned().unwrap_or_default();
        let mut waiting: Vec<(Id, Entry)> =
            self.at(&form, "Fields").array().unwrap_or_default().iter().filter_map(Obj::id).map(|id| (id, Entry::default())).collect();
        // Boxes a program left out of the list are on their pages all the same.
        for (page, _) in self.pages() {
            for id in self.marks(page).iter().filter_map(Obj::id) {
                let d = self.dict(id);
                if d.is("Subtype", "Widget") && d.has("FT") {
                    waiting.insert(0, (id, Entry::default()));
                }
            }
        }
        while let Some((id, above)) = waiting.pop() {
            if !seen.insert(id) || out.len() > 20_000 {
                continue;
            }
            let own = self.dict(id);
            let part = self.at(&own, "T").string().map(decode_text).unwrap_or_default();
            let entry = Entry {
                id,
                name: if part.is_empty() || above.name.is_empty() { format!("{}{part}", above.name) } else { format!("{}.{part}", above.name) },
                label: self.at(&own, "TU").string().map(decode_text).unwrap_or(above.label),
                kind: self.at(&own, "FT").name().map_or(above.kind, <[u8]>::to_vec),
                value: own.get("V").cloned().or(above.value),
            };
            waiting.extend(self.at(&own, "Kids").array().unwrap_or_default().iter().filter_map(Obj::id).map(|k| (k, entry.clone())));
            out.push(entry);
        }
        out
    }
}

#[derive(Clone, Debug, Default)]
struct Entry {
    id: Id,
    name: String,
    /// What a person reads beside it, when the form says it.
    label: String,
    kind: Vec<u8>,
    value: Option<Obj>,
}

impl Entry {
    fn shown(&self) -> String {
        if self.label.trim().is_empty() { self.name.clone() } else { self.label.clone() }
    }
}

fn is_page(d: &Dict) -> bool {
    d.is("Type", "Page") || d.is("Type", "Pages") || d.is("Type", "Catalog")
}

fn is_mark(d: &Dict) -> bool {
    d.has("Rect") && d.has("Subtype") || d.has("FT") || d.has("T") && (d.has("Kids") || d.has("Parent"))
}

/// What differs between a file and an older one inside it.
struct Compared<'a> {
    was: &'a File,
    is: &'a File,
    /// Objects that differ, or that lead to one that does without passing a page or a mark.
    touched: HashSet<Id>,
}

impl<'a> Compared<'a> {
    fn new(was: &'a File, is: &'a File) -> Self {
        let mut touched = HashSet::new();
        let mut above: HashMap<Id, Vec<Id>> = HashMap::new();
        let mut waiting = Vec::new();
        // Everything the file uses, by the references it uses it with.
        let mut seen: HashSet<Id> = HashSet::new();
        let mut next: Vec<Id> = Vec::new();
        Obj::Dict(is.trailer()).each_ref(&mut |r| next.push(*r));
        while let Some(id) = next.pop() {
            if !seen.insert(id) {
                continue;
            }
            let (new, old) = (is.get(id), was.get(id));
            if *new != *old || (new.1 && is.q.data(id, Decode::None) != was.q.data(id, Decode::None)) {
                touched.insert(id);
                waiting.push(id);
            }
            let leads = new.0.dict().is_none_or(|d| !is_page(d) && !is_mark(d));
            new.0.clone().each_ref(&mut |r| {
                next.push(*r);
                if leads {
                    above.entry(*r).or_default().push(id);
                }
            });
        }
        while let Some(id) = waiting.pop() {
            if is.get(id).0.dict().is_some_and(|d| is_page(d) || is_mark(d)) {
                continue;
            }
            for up in above.get(&id).into_iter().flatten() {
                if touched.insert(*up) {
                    waiting.push(*up);
                }
            }
        }
        Self { was, is, touched }
    }

    /// The value differs, here or in what it leads to.
    fn differs(&self, was: Option<&Obj>, is: Option<&Obj>) -> bool {
        // One file may hold in place what the other refers to: then it was written anew, which is a change too.
        if was != is {
            return true;
        }
        let mut found = false;
        if let Some(v) = is {
            // A page or a mark that it only points to is looked at for itself.
            v.clone().each_ref(&mut |id| found |= self.touched.contains(id) && self.is.get(*id).0.dict().is_none_or(|d| !is_page(d) && !is_mark(d)));
        }
        found
    }

    /// Some value of the two dictionaries differs, `but` for these keys.
    fn keys_differ(&self, was: &Dict, is: &Dict, but: &[&str]) -> bool {
        let keys: BTreeSet<&[u8]> = was.0.iter().chain(&is.0).map(|(k, _)| k.as_slice()).collect();
        keys.into_iter().filter(|k| !but.iter().any(|b| b.as_bytes() == *k)).any(|k| {
            let key = std::str::from_utf8(k).unwrap_or_default();
            self.differs(was.get(key), is.get(key))
        })
    }

    fn changes(&self) -> Vec<Change> {
        let mut out = BTreeSet::new();
        let (was, is) = (self.was, self.is);
        // What these say cannot show on a page: who may do what, proofs of older seals, the outline for screen readers.
        const QUIET: [&str; 12] = ["AcroForm", "DSS", "Extensions", "Metadata", "Version", "Perms", "PieceInfo", "NeedsRendering",
                                   "StructTreeRoot", "MarkInfo", "Pages", "Lang"];
        if self.keys_differ(&was.root(), &is.root(), &QUIET) {
            out.insert(Change::Other);
        }
        let (before, after) = (was.pages(), is.pages());
        if before.iter().map(|p| p.0).ne(after.iter().map(|p| p.0)) {
            out.insert(Change::Pages);
        }
        let old: HashMap<Id, &Dict> = before.iter().map(|(id, pass)| (*id, pass)).collect();
        let names: HashMap<Id, Entry> = is.fields().into_iter().map(|f| (f.id, f)).collect();
        for (i, (id, pass)) in (0u32..).zip(&after) {
            let Some(passed) = old.get(id) else { continue }; // a new page: said already
            let (a, b) = (was.dict(*id), is.dict(*id));
            const BESIDE: [&str; 9] = ["Annots", "Parent", "LastModified", "PieceInfo", "Metadata", "Thumb", "StructParents", "Tabs", "Type"];
            if self.keys_differ(&a, &b, &BESIDE) || self.keys_differ(passed, pass, &[]) {
                out.insert(Change::Page(i));
            }
            self.marks(*id, i, &names, &mut out);
        }
        // A field whose boxes are other objects than itself, or without any.
        let old: HashMap<Id, Entry> = was.fields().into_iter().map(|f| (f.id, f)).collect();
        for field in names.values().filter(|f| f.kind != b"Sig") {
            if self.differs(old.get(&field.id).and_then(|f| f.value.as_ref()), field.value.as_ref()) {
                out.insert(Change::Filled(field.shown()));
            }
        }
        out.into_iter().take(MOST_CHANGES).collect()
    }

    fn marks(&self, page: Id, index: u32, names: &HashMap<Id, Entry>, out: &mut BTreeSet<Change>) {
        let (before, after) = (self.was.marks(page), self.is.marks(page));
        for mark in &before {
            // A box that says more comes with a note, and goes with it.
            let popup = self.was.resolve(mark).dict().is_none_or(|d| d.is("Subtype", "Popup"));
            if !after.contains(mark) && !popup {
                out.insert(Change::Removed(index));
            }
        }
        for mark in &after {
            let Some(b) = self.is.resolve(mark).dict().cloned() else { continue };
            if b.is("Subtype", "Popup") {
                continue;
            }
            let field = mark.id().and_then(|id| names.get(&id)).filter(|_| b.is("Subtype", "Widget"));
            let seal = field.is_some_and(|f| f.kind == b"Sig");
            if !before.contains(mark) {
                let empty = self.is.at(&b, "Rect").array().is_none_or(|r| {
                    let v: Vec<f64> = r.iter().filter_map(Obj::number).collect();
                    matches!(*v.as_slice(), [x0, y0, x1, y1] if x0 == x1 || y0 == y1)
                });
                if !seal || !empty {
                    out.insert(if seal { Change::Sealed(index) } else { Change::Marked(index) });
                }
                continue;
            }
            let a = self.was.resolve(mark).dict().cloned().unwrap_or_default();
            if !self.keys_differ(&a, &b, &["P", "Parent", "Popup", "StructParent"]) {
                continue;
            }
            let Some(field) = field else {
                out.insert(Change::Marked(index));
                continue;
            };
            const FILLING: [&str; 12] = ["V", "AS", "AP", "MK", "M", "RV", "DA", "Ff", "P", "Parent", "StructParent", "Lock"];
            if self.keys_differ(&a, &b, &FILLING) {
                out.insert(Change::Other);
            } else {
                out.insert(if seal { Change::Sealed(index) } else { Change::Filled(field.shown()) });
            }
        }
    }
}

impl Doc {
    /// The bytes of the file up to `end`: as it was when a seal that ends there was made.
    #[must_use]
    pub fn as_sealed(&self, end: usize) -> Option<Vec<u8>> {
        self.as_came().0.as_ref().get(..end).map(<[u8]>::to_vec)
    }
}

/// The bytes a seal is about: from the start to its own hex text, and from there to `end`.
struct Covered {
    hole: (usize, usize),
    end: usize,
}

fn covered(range: &[Obj], bytes: &[u8]) -> Option<Covered> {
    let v: Vec<usize> = range.iter().map(|v| v.int().and_then(|v| usize::try_from(v).ok())).collect::<Option<_>>()?;
    let [0, first, second, rest] = *v.as_slice() else { return None };
    let end = second.checked_add(rest)?;
    (first < second && end <= bytes.len() && bytes[first] == b'<' && bytes[second - 1] == b'>').then_some(Covered { hole: (first, second), end })
}

fn unhex(text: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(text.len() / 2);
    let mut half = None;
    for &b in text.iter().filter(|b| !b.is_ascii_whitespace()) {
        let v = char::from(b).to_digit(16)?;
        match half.take() {
            Some(high) => out.push(u8::try_from(high << 4 | v).ok()?),
            None => half = Some(v),
        }
    }
    half.is_none().then_some(out)
}

/// The signature without the zeros after it, and with every length up front: some programs leave the ends of the outer
/// parts open (BER), and GnuTLS reads only the strict form.
fn strict(text: &[u8]) -> Option<Vec<u8>> {
    let mut at = 0;
    part(text, &mut at, 0).map(|(bytes, _)| bytes)
}

/// The next part of `text`, and whether it had to be written another way.
fn part(text: &[u8], at: &mut usize, depth: usize) -> Option<(Vec<u8>, bool)> {
    let start = *at;
    let tag = *text.get(start)?;
    let mut i = start + 1;
    if tag & 0x1f == 0x1f {
        while text.get(i)? & 0x80 != 0 {
            i += 1;
        }
        i += 1;
    }
    let first = *text.get(i)?;
    i += 1;
    let named = i;
    let open = first == 0x80;
    let length = match first {
        0..=0x80 => usize::from(first & 0x7f),
        0x81..=0x84 => {
            let count = usize::from(first & 0x7f);
            i += count;
            text.get(i - count..i)?.iter().fold(0, |v, &b| v << 8 | usize::from(b))
        }
        _ => return None,
    };
    if tag & 0x20 == 0 || depth > 40 {
        let end = i.checked_add(length)?;
        *at = end;
        return (!open).then_some((text.get(start..end)?.to_vec(), false));
    }
    let end = if open { text.len() } else { i.checked_add(length).filter(|&e| e <= text.len())? };
    let mut inside = Vec::new();
    let mut other = open;
    while i < end {
        if open && text.get(i..i + 2)? == [0, 0] {
            break;
        }
        let (bytes, changed) = part(&text[..end], &mut i, depth + 1)?;
        other |= changed;
        // The pieces of one value go together.
        inside.push(bytes);
    }
    *at = if open { i + 2 } else { end };
    let pieces = tag == 0x24;
    if !other && !pieces {
        return Some((text[start..end].to_vec(), false));
    }
    let mut body = Vec::new();
    for bytes in inside {
        let skip = if pieces { head(&bytes)? } else { 0 };
        body.extend_from_slice(&bytes[skip..]);
    }
    let mut out = text[start..named - 1].to_vec();
    if pieces {
        out[0] = 0x04;
    }
    if body.len() < 0x80 {
        out.push(u8::try_from(body.len()).ok()?);
    } else {
        let long = u32::try_from(body.len()).ok()?.to_be_bytes();
        let long = &long[long.iter().position(|&b| b != 0)?..];
        out.push(0x80 | u8::try_from(long.len()).ok()?);
        out.extend_from_slice(long);
    }
    out.extend_from_slice(&body);
    Some((out, true))
}

/// The bytes before the value of a part with a short tag.
fn head(part: &[u8]) -> Option<usize> {
    let first = *part.get(1)?;
    Some(if first < 0x80 { 2 } else { 2 + usize::from(first & 0x7f) })
}

/// "D:20261226140500+05'45'" in seconds since 1970.
fn date(text: &str) -> Option<i64> {
    let digits = text.trim_start_matches("D:");
    let main: String = digits.chars().take_while(char::is_ascii_digit).collect();
    let rest = &digits[main.len()..];
    let part = |from: usize, len: usize, otherwise: i32| main.get(from..from + len).map_or(Some(otherwise), |t| t.parse().ok());
    let time = glib::DateTime::from_utc(part(0, 4, 0)?, part(4, 2, 1)?, part(6, 2, 1)?, part(8, 2, 0)?, part(10, 2, 0)?, f64::from(part(12, 2, 0)?)).ok()?;
    let sign = match rest.chars().next() {
        Some('+') => 1,
        Some('-') => -1,
        _ => 0,
    };
    let mut zone = rest.get(1..).unwrap_or_default().split('\'').map(|v| v.parse::<i64>().unwrap_or(0));
    Some(time.to_unix() - sign * (zone.next().unwrap_or(0) * 3600 + zone.next().unwrap_or(0) * 60))
}

/// The seals of a file, the newest last. `roots`: certificates, PEM, that vouch for others.
#[must_use]
pub fn read(doc: &Doc, roots: &[u8]) -> Vec<Seal> {
    let (bytes, password) = doc.as_came();
    // Every seal says in the open which bytes it covers.
    if !bytes.as_ref().windows(10).any(|w| w == b"/ByteRange") {
        return Vec::new();
    }
    let Some(file) = File::open(bytes.clone(), password) else { return Vec::new() };
    let data = bytes.as_ref();
    let mut out = Vec::new();
    let pages: HashMap<Id, u32> = (0u32..).zip(file.pages()).flat_map(|(i, (page, _))| file.marks(page).iter().filter_map(Obj::id).map(|id| (id, i)).collect::<Vec<_>>()).collect();
    let mut known = HashSet::new();
    for field in file.fields().into_iter().filter(|f| f.kind == b"Sig") {
        let Some(value) = field.value.as_ref() else { continue };
        let object = file.resolve(value);
        let Some(dict) = object.dict() else { continue };
        if !dict.has("Contents") || value.id().is_some_and(|id| !known.insert(id)) || out.len() >= MOST {
            continue;
        }
        let mut seal = Seal { reason: file.at(dict, "Reason").string().map(decode_text).unwrap_or_default(), ..Seal::default() };
        seal.time_only = dict.is("Type", "DocTimeStamp") || dict.is("SubFilter", "ETSI.RFC3161");
        if let Some(&page) = pages.get(&field.id)
            && let Some(shown) = doc.pages().get(page as usize)
        {
            let v: Vec<f64> = file.at(&file.dict(field.id), "Rect").array().unwrap_or_default().iter().filter_map(Obj::number).collect();
            if let [x0, y0, x1, y1] = *v.as_slice()
                && (x1 - x0).abs() > 1.0
                && (y1 - y0).abs() > 1.0
            {
                seal.page = Some(page);
                seal.area = shown.rect_to_shown([x0, y0, x1, y1]);
            }
        }
        let range = file.at(dict, "ByteRange");
        let place = covered(range.array().unwrap_or_default(), data);
        let signature = place.as_ref().and_then(|c| unhex(&data[c.hole.0 + 1..c.hole.1 - 1]));
        // The text at that place and the value the object has must be one. A locked file's comes back unlocked, which it
        // never was, unless the object says what it is.
        let agreed = signature.filter(|s| {
            file.at(dict, "Contents").string().is_some_and(|v| v == s.as_slice() || (doc.encrypted() && v.len() <= s.len() && !dict.has("Type")))
        });
        match (place, agreed) {
            (Some(place), Some(signature)) => {
                let mut told = Vec::with_capacity(place.end);
                told.extend_from_slice(&data[..place.hole.0]);
                told.extend_from_slice(&data[place.hole.1..place.end]);
                let claimed = file.at(dict, "M").string().map(decode_text).and_then(|t| date(&t)).unwrap_or(0);
                seal.signer = cms::check(&told, &strict(&signature).unwrap_or(signature), roots, claimed);
                drop(told);
                seal.end = place.end;
                if seal.signer.name.is_empty() {
                    seal.signer.name = file.at(dict, "Name").string().map(decode_text).unwrap_or_default();
                }
                if data[place.end..].iter().any(|b| !b.is_ascii_whitespace()) && seal.signer.state != State::Broken {
                    since(&file, dict, &bytes, password, &mut seal);
                }
            }
            _ => seal.signer.state = State::Broken,
        }
        if doc.encrypted() && doc.edits() > 0 {
            // A locked file is written anew when it is saved, and that ends its seals.
            seal.changes = vec![Change::Other];
            seal.altered = true;
        }
        out.push(seal);
    }
    out.sort_by_key(|s| s.end);
    out
}

fn since(file: &File, dict: &Dict, bytes: &Snapshot, password: &[u8], seal: &mut Seal) {
    let Some(was) = File::open(Snapshot::from(bytes.as_ref()[..seal.end].to_vec()), password) else {
        seal.signer.state = State::Broken;
        return;
    };
    seal.changes = Compared::new(&was, file).changes();
    // How much the first one to seal it allows: 1 nothing, 2 filling in and sealing, 3 marks too.
    let allowed = file.at(dict, "Reference").array().unwrap_or_default().iter().find_map(|r| {
        let r = file.resolve(r);
        let r = r.dict()?;
        r.is("TransformMethod", "DocMDP").then(|| file.at(file.at(r, "TransformParams").dict().unwrap_or(&Dict::new()), "P").int().unwrap_or(2))
    });
    seal.altered = seal.changes.iter().any(|c| {
        c.alters() || matches!((allowed, c), (Some(1), _) | (Some(2), Change::Marked(_)))
    });
}

// ---- making one ----

/// A seal to come.
#[derive(Clone, Debug, Default)]
pub struct New<'a> {
    /// An empty box for a signature, by its id. It shows the seal.
    pub field: Option<u32>,
    /// Without one: the page and the place for it, or none for a seal that shows nowhere on the pages.
    pub place: Option<(u32, [f64; 4])>,
    /// What it shows above the line; without a picture that is the name.
    pub picture: Option<&'a Picture>,
    /// The line alone, at the lower edge: a signature is there already.
    pub alone: bool,
    pub name: &'a str,
    pub line: &'a str,
    pub reason: &'a str,
}

/// Bytes for the signature: enough for a long chain of certificates.
const ROOM: usize = 24 << 10;
/// What stands for the three numbers of the range until the file is written.
const LATER: [i64; 3] = [1_111_111_111, 2_222_222_222, 3_333_333_333];

/// A file whose seal is still to be filled in: the hex digits of the signature go at `at`, `room` of them, and it is one
/// of all bytes but those and the brackets around them.
#[derive(Debug)]
pub struct Open {
    pub bytes: Vec<u8>,
    pub at: usize,
    pub room: usize,
}

/// One line of words as a form `w` x `h`, smaller when it is too long.
fn line(doc: &mut Doc, text: &str, size: f64, w: f64, h: f64) -> Result<Id, String> {
    let mut kind = Type { size, family: "Inter".into(), rgb: 0x0033_3338, ..Type::default() };
    let (wide, _) = measure(text, &style_of(doc, &kind));
    kind.size = (size * (w / wide.max(1.0)).min(1.0)).max(1.0);
    let style = style_of(doc, &kind);
    let shown = draw(doc, text, &style, &Frame { width: w, height: h, ..Frame::default() })?;
    let form = Dict::new().with("Type", "XObject").with("Subtype", "Form").with("BBox", numbers(&[0.0, 0.0, w, h])).with("Resources", shown.resources);
    Ok(doc.add(packed(form, shown.content)))
}

/// What a seal shows: the picture of a signature with a line under it, or the name with one.
fn look(doc: &mut Doc, page: &crate::doc::Page, w: f64, h: f64, new: &New<'_>) -> Result<Id, String> {
    let mut out = Vec::new();
    let mut parts = Dict::new();
    let mut place = |name: &str, id: Id, matrix: [f64; 6]| {
        parts.set(name, id);
        out.extend_from_slice(b"q\n");
        put(&mut out, &matrix, &format!("cm /{name} Do Q"));
    };
    let size = (h * 0.24).clamp(5.0, 9.0);
    let under = size * 1.4;
    let above = h - under;
    let picture = new.picture.filter(|p| p.width > 0 && p.height > 0);
    // Off the edges of the box, except in one that is only a line high.
    let side = if above < 6.0 { 0.0 } else { (h * 0.08).min(4.0) };
    let wide = w - 2.0 * side;
    let at = |y: f64| [1.0, 0.0, 0.0, 1.0, side, y];
    if above < 6.0 {
        // No room for two: the line says it all.
        place("Line", line(doc, new.line, (h * 0.7).min(9.0), wide, h)?, at(0.0));
    } else {
        place("Line", line(doc, new.line, size, wide, under)?, at(side / 2.0));
        let above = above - 1.5 * side;
        if new.alone {
            // What is there stays to be seen.
        } else if let Some(p) = picture {
            let (pw, ph) = (f64::from(p.width), f64::from(p.height));
            let scale = (wide / pw).min(above / ph);
            place("Picture", picture_of(doc, p), [pw * scale, 0.0, 0.0, ph * scale, side, under + side / 2.0]);
        } else if !new.name.is_empty() {
            place("Name", line(doc, new.name, (above * 0.6).min(16.0), wide, above)?, at(under + side / 2.0));
        }
    }
    Ok(doc.add(packed(upright(page, w, h, Dict::new().with("XObject", parts)), out)))
}

fn put_seal(doc: &mut Doc, new: &New<'_>) -> Result<(), String> {
    let mut value = Dict::new()
        .with("Type", "Sig")
        .with("Filter", "Adobe.PPKLite")
        .with("SubFilter", "ETSI.CAdES.detached")
        .with("ByteRange", vec![Obj::Int(0), Obj::Int(LATER[0]), Obj::Int(LATER[1]), Obj::Int(LATER[2])])
        .with("Contents", Obj::Str(vec![0; ROOM]))
        .with("M", now());
    if !new.name.is_empty() {
        value.set("Name", Obj::text(new.name));
    }
    if !new.reason.is_empty() {
        value.set("Reason", Obj::text(new.reason));
    }
    let value = doc.add(value);
    let pages = doc.pages();
    if let Some(field) = new.field {
        let id = (field, 0);
        let dict = doc.get(id).dict().cloned().ok_or("no such field")?;
        if doc.at(&dict, "V").dict().is_some() {
            return Err("sealed already".into());
        }
        let index = pages.iter().position(|p| doc.get(p.id).dict().is_some_and(|d| doc.at(d, "Annots").array().unwrap_or_default().contains(&Obj::Ref(id))));
        let v = doc.numbers_at(&dict, "Rect");
        if let (Some(index), &[x0, y0, x1, y1]) = (index, v.as_slice()) {
            let page = pages[index];
            let r = page.rect_to_shown([x0, y0, x1, y1]);
            let (w, h) = (r[2] - r[0], r[3] - r[1]);
            if w > 4.0 && h > 4.0 && (new.picture.is_some() || !new.line.is_empty()) {
                let look = look(doc, &page, w, h, new)?;
                doc.change(id, |d| d.set("AP", Dict::new().with("N", look)));
            }
        }
        // A field whose box is another object keeps its value itself.
        let holder = if dict.has("T") { id } else { dict.get("Parent").and_then(Obj::id).unwrap_or(id) };
        doc.change(holder, |d| d.set("V", value));
    } else {
        let taken = crate::form::names(doc);
        let name = (1..).map(|n| format!("Seal {n}")).find(|n| !taken.contains(n)).unwrap_or_default();
        let (index, area) = new.place.unwrap_or((0, [0.0; 4]));
        let page = *pages.get(index as usize).ok_or("no such page")?;
        let mut mark = Dict::new()
            .with("Type", "Annot")
            .with("Subtype", "Widget")
            .with("FT", "Sig")
            .with("T", Obj::text(&name))
            .with("F", 4 | 128) // it prints, and stays where it is
            .with("P", page.id)
            .with("V", value);
        if new.place.is_some() {
            let look = look(doc, &page, area[2] - area[0], area[3] - area[1], new)?;
            mark.set("Rect", numbers(&page.rect_to_page(area)));
            mark.set("AP", Dict::new().with("N", look));
        } else {
            mark.set("Rect", numbers(&[0.0; 4]));
        }
        let id = doc.add(mark);
        change_list(doc, page.id, |list| list.push(Obj::Ref(id)));
        if doc.at(&doc.root(), "AcroForm").dict().is_none() {
            let root = doc.root_id();
            doc.change(root, |d| d.set("AcroForm", Dict::new().with("Fields", Vec::<Obj>::new())));
        }
        let form = doc.dict_at(&doc.root(), "AcroForm");
        let mut fields = doc.at(&form, "Fields").array().unwrap_or_default().to_vec();
        fields.push(Obj::Ref(id));
        if let Some(Obj::Ref(list)) = form.get("Fields") {
            doc.set(*list, fields);
        } else {
            change_form(doc, |f| f.set("Fields", fields));
        }
    }
    // There is a seal, and later changes go after the bytes it covers.
    change_form(doc, |f| f.set("SigFlags", 3));
    Ok(())
}

impl Doc {
    /// The file as [`Doc::save`] writes it, with a seal whose signature is still to be filled in. The document itself
    /// stays as it is.
    ///
    /// # Errors
    /// Why there can be none.
    pub fn sealed(&mut self, new: &New<'_>) -> Result<Open, String> {
        if self.encrypted() && self.signed_once() {
            return Err("locked and sealed already".into());
        }
        let keeps = self.signed() && self.updates();
        let bytes = self.apart(|doc| {
            if !keeps && doc.signed_once() {
                for (number, (generation, object)) in emptied(doc) {
                    doc.set((number, generation), object.unwrap_or_default());
                }
            }
            put_seal(doc, new)?;
            doc.commit(Vec::new());
            if keeps { Ok(doc.current().as_ref().to_vec()) } else { doc.anew(&Write::default(), &BTreeMap::new()).map_err(|e: Error| e.to_string()) }
        })?;
        open_place(bytes).ok_or_else(|| "the seal is not in the file".into())
    }
}

/// Puts the real range in place of the stand-ins and finds the place for the signature.
fn open_place(mut bytes: Vec<u8>) -> Option<Open> {
    let find = |from: &[u8], what: &[u8]| from.windows(what.len()).position(|w| w == what);
    let first = LATER[0].to_string();
    let start = bytes.len() - {
        // The seal is one of the last objects, or anywhere in a file written anew.
        let at = find(&bytes, format!("0 {first} ").as_bytes())?;
        bytes.len() - at
    };
    let list_end = start + find(&bytes[start..], b"]")?;
    let zeros = vec![b'0'; ROOM * 2];
    let at = find(&bytes, &zeros)?;
    if bytes.get(at - 1) != Some(&b'<') || bytes.get(at + ROOM * 2) != Some(&b'>') {
        return None;
    }
    let after = at + ROOM * 2 + 1;
    let range = format!("0 {} {} {}", at - 1, after, bytes.len() - after);
    let room = list_end - start;
    if range.len() > room {
        return None;
    }
    let padded = format!("{range:<room$}");
    bytes[start..list_end].copy_from_slice(padded.as_bytes());
    Some(Open { bytes, at, room: ROOM * 2 })
}

/// The seals' values taken out of a file that is written anew: their bytes are gone, so they would only show as broken.
pub(crate) fn emptied(doc: &Doc) -> BTreeMap<u32, (u16, Option<Obj>)> {
    let mut out = BTreeMap::new();
    for id in doc.ids() {
        let object = doc.get(id);
        let Some(dict) = object.dict() else { continue };
        let value = doc.at(dict, "V");
        if value.dict().is_some_and(|v| v.has("ByteRange") && v.has("Contents")) {
            let mut dict = dict.clone();
            dict.remove("V");
            out.insert(id.0, (id.1, Some(Obj::Dict(dict))));
        }
    }
    if out.is_empty() {
        return out;
    }
    let root = doc.root_id();
    let holder = doc.root().get("AcroForm").and_then(Obj::id).unwrap_or(root);
    let mut object = out.get(&holder.0).and_then(|(_, o)| o.clone()).unwrap_or_else(|| doc.get(holder));
    let form = if holder == root { object.dict_mut().and_then(|d| d.get_mut("AcroForm")).and_then(Obj::dict_mut) } else { object.dict_mut() };
    if let Some(form) = form {
        form.remove("SigFlags");
    }
    out.insert(holder.0, (holder.1, Some(object)));
    let mut catalog = out.get(&root.0).and_then(|(_, o)| o.clone()).unwrap_or_else(|| doc.get(root));
    if let Some(d) = catalog.dict_mut() {
        d.remove("Perms");
        d.remove("DSS");
    }
    out.insert(root.0, (root.1, Some(catalog)));
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dates_of_files_read_as_times() {
        assert_eq!(date("D:20261226140500+05'45'"), Some(1_798_273_200));
        assert_eq!(date("D:20261226082000Z"), Some(1_798_273_200));
        assert_eq!(date("D:20261226"), Some(1_798_243_200));
        assert_eq!(date("D:20261326"), None);
        assert_eq!(date("soon"), None);
    }

    #[test]
    fn ranges_that_lie_are_none() {
        let bytes = b"%PDF <00ff> rest";
        let range = |v: [i64; 4]| covered(&v.map(Obj::Int), bytes).map(|c| c.end);
        assert_eq!(range([0, 5, 11, 5]), Some(16));
        for wrong in [[0, 5, 11, 6], [1, 5, 11, 5], [0, 4, 11, 5], [0, 5, 10, 5], [0, 11, 5, 5], [0, 5, -1, 5]] {
            assert_eq!(range(wrong), None, "{wrong:?}");
        }
    }
}
