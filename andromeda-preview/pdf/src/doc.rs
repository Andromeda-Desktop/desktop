//! An open document. The file's own bytes never change: each edit is a revision after them, as PDF's own incremental
//! updates are, so taking one back is cutting it off, and a file that others signed keeps their signatures.

use crate::legacy::{self, Keys, Said};
use crate::object::{Dict, Id, Obj, Stream, decode_text};
use crate::qpdf::{Decode, Error, Protect, Qpdf, Write};
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::rc::Rc;
use std::sync::Arc;

/// The bytes of one state of the document, for a reader that keeps them.
#[derive(Clone)]
pub struct Snapshot(Arc<Vec<u8>>);

impl AsRef<[u8]> for Snapshot {
    fn as_ref(&self) -> &[u8] {
        &self.0
    }
}

impl From<Vec<u8>> for Snapshot {
    fn from(v: Vec<u8>) -> Self {
        Self(Arc::new(v))
    }
}

/// One edit: the objects it replaced or made (`None`: gone), and the pages it shows on.
#[derive(Clone, Default)]
struct Revision {
    objects: BTreeMap<u32, (u16, Option<Obj>)>,
    pages: Vec<u32>,
    next_id: u32,
    /// It took something out that must not be left in a saved file, signed or not.
    whole: bool,
}

/// A page as the reader sees it: its object, its box in the page's own space and its quarter turns clockwise.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Page {
    pub id: Id,
    /// x0, y0, x1, y1 with y up.
    pub area: [f64; 4],
    pub turns: u8,
}

impl Page {
    /// The size it shows at, in points.
    #[must_use]
    pub fn size(&self) -> (f64, f64) {
        let (w, h) = (self.area[2] - self.area[0], self.area[3] - self.area[1]);
        if self.turns % 2 == 1 { (h, w) } else { (w, h) }
    }

    /// A shown point (origin top left, y down) in the page's own space.
    #[must_use]
    pub fn to_page(&self, x: f64, y: f64) -> (f64, f64) {
        let [x0, y0, x1, y1] = self.area;
        match self.turns {
            1 => (x0 + y, y0 + x),
            2 => (x1 - x, y0 + y),
            3 => (x1 - y, y1 - x),
            _ => (x0 + x, y1 - y),
        }
    }

    /// The way back.
    #[must_use]
    pub fn to_shown(&self, x: f64, y: f64) -> (f64, f64) {
        let [x0, y0, x1, y1] = self.area;
        match self.turns {
            1 => (y - y0, x - x0),
            2 => (x1 - x, y - y0),
            3 => (y1 - y, x1 - x),
            _ => (x - x0, y1 - y),
        }
    }

    /// A shown area as a rectangle of the page: x0, y0, x1, y1 with y up.
    #[must_use]
    pub fn rect_to_page(&self, r: [f64; 4]) -> [f64; 4] {
        sorted(self.to_page(r[0], r[1]), self.to_page(r[2], r[3]))
    }

    #[must_use]
    pub fn rect_to_shown(&self, r: [f64; 4]) -> [f64; 4] {
        sorted(self.to_shown(r[0], r[1]), self.to_shown(r[2], r[3]))
    }

    /// The matrix of a form that is drawn upright for the reader, `w` x `h` as shown: it turns with the page.
    #[must_use]
    pub fn upright(&self, w: f64, h: f64) -> [f64; 6] {
        match self.turns {
            1 => [0.0, 1.0, -1.0, 0.0, h, 0.0],
            2 => [-1.0, 0.0, 0.0, -1.0, w, h],
            3 => [0.0, -1.0, 1.0, 0.0, 0.0, w],
            _ => [1.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        }
    }
}

fn sorted((ax, ay): (f64, f64), (bx, by): (f64, f64)) -> [f64; 4] {
    [ax.min(bx), ay.min(by), ax.max(bx), ay.max(by)]
}

pub struct Doc {
    file: Qpdf,
    base: Snapshot,
    /// The file as it came is not `base`: it was damaged or locked, and `base` is its repaired, open form.
    rewritten: bool,
    /// The file as it came, when a password opened it: a save gives the new one the same lock.
    locked: Option<Qpdf>,
    /// The bytes as they came when `base` has others, and what opened them.
    came: Option<(Snapshot, Vec<u8>)>,
    trailer: Dict,
    /// The offset the last cross-reference part starts at, and whether it is a stream.
    xref: (usize, bool),
    done: Vec<Revision>,
    undone: Vec<Revision>,
    now: Revision,
    cache: RefCell<HashMap<Id, Rc<(Obj, bool)>>>,
    pages: RefCell<Option<Rc<Vec<Page>>>>,
    /// How the fonts asked for so far store Nepali.
    old: RefCell<HashMap<Id, Option<Keys>>>,
    /// What its first pages say in each font, once a font was asked for.
    old_signs: RefCell<HashMap<Id, Rc<str>>>,
    said: RefCell<Option<Rc<Said>>>,
}

const MAX_PAGES: usize = 200_000;

/// The last "startxref": the offset it gives, and whether a cross-reference stream is there.
fn last_xref(bytes: &[u8]) -> Option<(usize, bool)> {
    let tail = bytes.len().saturating_sub(2048);
    let word = b"startxref";
    let at = bytes[tail..].windows(word.len()).rposition(|w| w == word)? + tail + word.len();
    let digits: String =
        bytes[at..].iter().map(|&b| char::from(b)).skip_while(|c| c.is_ascii_whitespace()).take_while(char::is_ascii_digit).collect();
    let offset = digits.parse::<usize>().ok()?;
    let there = bytes.get(offset..)?;
    let there = &there[there.iter().position(|b| !b.is_ascii_whitespace())?..];
    if there.starts_with(b"xref") { Some((offset, false)) } else { there[0].is_ascii_digit().then_some((offset, true)) }
}

impl Doc {
    /// Opens a file. A damaged or locked one is written anew in memory first, so that edits have sound ground.
    ///
    /// # Errors
    /// [`Error::Password`], or what is wrong with the file.
    pub fn open(bytes: Vec<u8>, password: &[u8]) -> Result<Self, Error> {
        let mut base = Snapshot::from(bytes);
        let mut file = Qpdf::open(base.clone(), password)?;
        let mut locked = None;
        let mut came = None;
        let mut xref = last_xref(base.as_ref());
        let rewritten = file.encrypted() || file.repaired() || xref.is_none() || !base.as_ref().starts_with(b"%PDF-");
        if rewritten {
            came = Some((base.clone(), password.to_vec()));
            base = Snapshot::from(file.write(&Write { pack: false, protect: Protect::Open }, None)?);
            let sound = Qpdf::open(base.clone(), b"")?;
            let first = std::mem::replace(&mut file, sound);
            locked = first.encrypted().then_some(first);
            xref = last_xref(base.as_ref());
        }
        let Obj::Dict(trailer) = file.trailer() else { return Err(Error::Broken("no trailer".into())) };
        let next_id = trailer.get("Size").and_then(Obj::int).and_then(|v| u32::try_from(v).ok()).unwrap_or(1).max(1);
        Ok(Self {
            file,
            base,
            rewritten,
            locked,
            came,
            trailer,
            xref: xref.ok_or_else(|| Error::Broken("no cross-reference".into()))?,
            done: Vec::new(),
            undone: Vec::new(),
            now: Revision { next_id, ..Revision::default() },
            cache: RefCell::default(),
            pages: RefCell::default(),
            old: RefCell::default(),
            old_signs: RefCell::default(),
            said: RefCell::default(),
        })
    }

    /// How the font `id` stores Nepali, when it is one from before Unicode.
    #[must_use]
    pub fn old_font(&self, id: Id) -> Option<Keys> {
        if let Some(known) = self.old.borrow().get(&id) {
            return *known;
        }
        let found = legacy::of(self, id);
        self.old.borrow_mut().insert(id, found);
        found
    }

    /// The signs that such a font has in their own places ([`legacy::plain`]).
    pub(crate) fn old_signs(&self, id: Id) -> Rc<str> {
        let known = self.old_signs.borrow().get(&id).cloned();
        known.unwrap_or_else(|| {
            let signs: Rc<str> = legacy::plain_of(self, id).into();
            self.old_signs.borrow_mut().insert(id, Rc::clone(&signs));
            signs
        })
    }

    /// What its first pages say. Read once: every font of a page asks for it.
    pub(crate) fn said(&self) -> Rc<Said> {
        let known = self.said.borrow().clone();
        known.unwrap_or_else(|| {
            let said = Rc::new(legacy::said(self));
            *self.said.borrow_mut() = Some(Rc::clone(&said));
            said
        })
    }

    #[must_use]
    pub const fn encrypted(&self) -> bool {
        self.locked.is_some()
    }

    #[must_use]
    pub const fn trailer(&self) -> &Dict {
        &self.trailer
    }

    // ---- reading ----

    fn changed(&self, number: u32) -> Option<&(u16, Option<Obj>)> {
        std::iter::once(&self.now).chain(self.done.iter().rev()).find_map(|r| r.objects.get(&number))
    }

    /// An object as it is now; a stream comes without the bytes the file has ([`Self::data`]).
    #[must_use]
    pub fn get(&self, id: Id) -> Obj {
        if let Some((generation, object)) = self.changed(id.0) {
            return if *generation == id.1 { object.clone().unwrap_or_default() } else { Obj::Null };
        }
        let known = self.cache.borrow().get(&id).cloned();
        let known = known.unwrap_or_else(|| {
            let read = Rc::new(self.file.object(id));
            self.cache.borrow_mut().insert(id, Rc::clone(&read));
            read
        });
        match &*known {
            (Obj::Dict(dict), true) => Obj::Stream(Stream { dict: dict.clone(), data: None }),
            (object, _) => object.clone(),
        }
    }

    /// Follows references until a value.
    #[must_use]
    pub fn resolve(&self, object: &Obj) -> Obj {
        let mut object = object.clone();
        for _ in 0..32 {
            match object {
                Obj::Ref(id) => object = self.get(id),
                _ => return object,
            }
        }
        Obj::Null
    }

    /// The value under `key`, references followed; null when there is none.
    #[must_use]
    pub fn at(&self, dict: &Dict, key: &str) -> Obj {
        dict.get(key).map(|v| self.resolve(v)).unwrap_or_default()
    }

    #[must_use]
    pub fn dict_at(&self, dict: &Dict, key: &str) -> Dict {
        self.at(dict, key).dict().cloned().unwrap_or_default()
    }

    #[must_use]
    pub fn text_at(&self, dict: &Dict, key: &str) -> Option<String> {
        self.at(dict, key).string().map(decode_text)
    }

    #[must_use]
    pub fn numbers_at(&self, dict: &Dict, key: &str) -> Vec<f64> {
        self.at(dict, key).array().unwrap_or_default().iter().filter_map(|v| self.resolve(v).number()).collect()
    }

    /// The bytes of a stream object. With [`Decode::General`] the general codings are undone.
    #[must_use]
    pub fn data(&self, id: Id, decode: Decode) -> Option<Vec<u8>> {
        match self.changed(id.0) {
            Some((_, Some(Obj::Stream(Stream { dict, data: Some(data) })))) => match decode {
                Decode::None => Some(data.to_vec()),
                Decode::General => self.undo_filters(dict, data),
            },
            // Only its dictionary changed.
            Some((_, Some(Obj::Stream(_)))) | None => self.file.data(id, decode),
            Some(_) => None,
        }
    }

    /// Streams the engine makes are plain or Flate without a predictor.
    fn undo_filters(&self, dict: &Dict, data: &[u8]) -> Option<Vec<u8>> {
        match self.at(dict, "Filter") {
            Obj::Null => Some(data.to_vec()),
            Obj::Name(n) if n == b"FlateDecode" && !dict.has("DecodeParms") => inflate(data),
            _ => None,
        }
    }

    /// Every object there may be.
    pub fn ids(&self) -> impl Iterator<Item = Id> + use<> {
        (1..self.now.next_id).map(|n| (n, 0))
    }

    /// Every object the document still uses.
    #[must_use]
    pub fn reachable(&self) -> Vec<Id> {
        let mut seen: HashSet<Id> = HashSet::new();
        let mut out = Vec::new();
        let mut waiting = Vec::new();
        Obj::Dict(self.trailer.clone()).each_ref(&mut |id| waiting.push(*id));
        while let Some(id) = waiting.pop() {
            if seen.insert(id) {
                out.push(id);
                self.get(id).each_ref(&mut |id| waiting.push(*id));
            }
        }
        out
    }

    /// How many times the file was saved over: each time left the older version inside.
    #[must_use]
    pub fn older_versions(&self) -> usize {
        let mut count: usize = 0;
        let bytes = self.base.as_ref();
        let mut at = bytes.len();
        while let Some(found) = bytes[..at].windows(5).rposition(|w| w == b"%%EOF") {
            count += 1;
            at = found;
            if count > 1000 {
                break;
            }
        }
        // The first part of a file made for the web ends with one too.
        let web = bytes[..bytes.len().min(1024)].windows(11).any(|w| w == b"/Linearized");
        if self.rewritten { 0 } else { count.saturating_sub(1 + usize::from(web)) }
    }

    #[must_use]
    pub fn root_id(&self) -> Id {
        self.trailer.get("Root").and_then(Obj::id).unwrap_or_default()
    }

    #[must_use]
    pub fn root(&self) -> Dict {
        self.get(self.root_id()).dict().cloned().unwrap_or_default()
    }

    /// The pages in order.
    #[must_use]
    pub fn pages(&self) -> Rc<Vec<Page>> {
        if let Some(pages) = &*self.pages.borrow() {
            return Rc::clone(pages);
        }
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        if let Some(tree) = self.root().get("Pages").and_then(Obj::id) {
            self.walk_pages(tree, [None, None, None], &mut seen, &mut out, 0);
        }
        let out = Rc::new(out);
        *self.pages.borrow_mut() = Some(Rc::clone(&out));
        out
    }

    /// A page by its object alone, one the tree does not have yet included.
    pub(crate) fn page_of(&self, id: Id) -> Option<Page> {
        let mut out = Vec::new();
        let page = Obj::Dict(crate::pages::on_its_own(self, id));
        let above = ["MediaBox", "CropBox", "Rotate"].map(|k| page.dict().map(|d| self.at(d, k)).filter(|v| !v.is_null()));
        self.walk_pages(id, above, &mut HashSet::new(), &mut out, 0);
        out.pop()
    }

    fn walk_pages(&self, id: Id, mut above: [Option<Obj>; 3], seen: &mut HashSet<Id>, out: &mut Vec<Page>, depth: usize) {
        if depth > 64 || out.len() >= MAX_PAGES || !seen.insert(id) {
            return;
        }
        let node = self.get(id);
        let Some(dict) = node.dict() else { return };
        for (slot, key) in above.iter_mut().zip(["MediaBox", "CropBox", "Rotate"]) {
            let own = self.at(dict, key);
            if !own.is_null() {
                *slot = Some(own);
            }
        }
        if let Some(kids) = self.at(dict, "Kids").array() {
            for kid in kids.iter().filter_map(Obj::id) {
                self.walk_pages(kid, above.clone(), seen, out, depth + 1);
            }
            return;
        }
        let area = |v: &Option<Obj>| {
            let v: Vec<f64> = v.as_ref()?.array()?.iter().filter_map(|v| self.resolve(v).number()).collect();
            let r = sorted((*v.first()?, *v.get(1)?), (*v.get(2)?, *v.get(3)?));
            (r[2] > r[0] && r[3] > r[1]).then_some(r)
        };
        let media = area(&above[0]).unwrap_or([0.0, 0.0, 612.0, 792.0]);
        let crop = area(&above[1]).map_or(media, |c| {
            let cut = [c[0].max(media[0]), c[1].max(media[1]), c[2].min(media[2]), c[3].min(media[3])];
            if cut[2] > cut[0] && cut[3] > cut[1] { cut } else { media }
        });
        let turns = above[2].as_ref().and_then(Obj::int).unwrap_or(0).rem_euclid(360) / 90;
        out.push(Page { id, area: crop, turns: u8::try_from(turns).unwrap_or(0) });
    }

    // ---- editing ----

    /// Replaces an object, as part of the edit under way.
    pub fn set(&mut self, id: Id, object: impl Into<Obj>) {
        self.now.objects.insert(id.0, (id.1, Some(object.into())));
    }

    /// Takes an object out.
    pub fn free(&mut self, id: Id) {
        self.now.objects.insert(id.0, (id.1, None));
    }

    /// Adds an object.
    pub fn add(&mut self, object: impl Into<Obj>) -> Id {
        let id = (self.now.next_id, 0);
        self.now.next_id += 1;
        self.set(id, object);
        id
    }

    /// Adds a stream, packed when that makes it smaller.
    pub fn add_stream(&mut self, dict: Dict, data: Vec<u8>) -> Id {
        self.add(packed(dict, data))
    }

    /// Changes the dictionary of an object in place.
    pub fn change(&mut self, id: Id, f: impl FnOnce(&mut Dict)) {
        let mut object = self.get(id);
        if let Some(dict) = object.dict_mut() {
            f(dict);
            self.set(id, object);
        }
    }

    /// Copies an object of another document with all it refers to.
    pub fn import(&mut self, from: &Self, object: &Obj) -> Obj {
        let mut copied = HashMap::new();
        self.import_with(from, object, &mut copied)
    }

    /// `import`, for several objects that share parts: `copied` holds what is over already.
    pub fn import_with(&mut self, from: &Self, object: &Obj, copied: &mut HashMap<Id, Id>) -> Obj {
        let mut waiting = Vec::new();
        let mut object = object.clone();
        let mut next = self.now.next_id;
        let mut place = |id: &mut Id, waiting: &mut Vec<(Id, Id)>| {
            *id = *copied.entry(*id).or_insert_with(|| {
                let new = (next, 0);
                next += 1;
                waiting.push((*id, new));
                new
            });
        };
        object.each_ref(&mut |id| place(id, &mut waiting));
        while let Some((old, new)) = waiting.pop() {
            let mut value = from.get(old);
            if let Obj::Stream(s) = &mut value
                && s.data.is_none()
            {
                s.data = Some(Arc::new(from.data(old, Decode::None).unwrap_or_default()));
            }
            value.each_ref(&mut |id| place(id, &mut waiting));
            self.now.objects.insert(new.0, (0, Some(value)));
        }
        self.now.next_id = next;
        object
    }

    /// Ends the edit under way; `pages` show it. False when nothing changed.
    pub fn commit(&mut self, pages: Vec<u32>) -> bool {
        if self.now.objects.is_empty() {
            return false;
        }
        let next_id = self.now.next_id;
        let mut revision = std::mem::take(&mut self.now);
        revision.pages = pages;
        self.done.push(revision);
        self.undone.clear();
        self.now.next_id = next_id;
        *self.pages.borrow_mut() = None;
        true
    }

    /// `commit`, of an edit that took something out for good: a save after it writes the file anew, even one that was signed.
    pub fn commit_whole(&mut self, pages: Vec<u32>) -> bool {
        self.now.whole = true;
        let done = self.commit(pages);
        self.now.whole = false;
        done
    }

    /// The pages that show the last edit.
    #[must_use]
    pub fn touched(&self) -> Vec<u32> {
        self.done.last().map(|r| r.pages.clone()).unwrap_or_default()
    }

    /// Drops the edit under way.
    pub fn rollback(&mut self) {
        self.now.objects.clear();
        self.now.next_id = self.next_id();
        *self.pages.borrow_mut() = None;
    }

    fn next_id(&self) -> u32 {
        let first = || self.trailer.get("Size").and_then(Obj::int).and_then(|v| u32::try_from(v).ok()).unwrap_or(1).max(1);
        self.done.last().map_or_else(first, |r| r.next_id)
    }

    /// How many edits the document holds.
    #[must_use]
    pub fn edits(&self) -> usize {
        self.done.len()
    }

    /// Takes the last edit back; the pages it showed on.
    pub fn undo(&mut self) -> Option<Vec<u32>> {
        self.rollback();
        let revision = self.done.pop()?;
        let pages = revision.pages.clone();
        self.undone.push(revision);
        self.now.next_id = self.next_id();
        *self.pages.borrow_mut() = None;
        Some(pages)
    }

    pub fn redo(&mut self) -> Option<Vec<u32>> {
        self.rollback();
        let revision = self.undone.pop()?;
        let pages = revision.pages.clone();
        self.done.push(revision);
        self.now.next_id = self.next_id();
        *self.pages.borrow_mut() = None;
        Some(pages)
    }

    // ---- writing ----

    /// The file as it came with its password, or with every edit after its bytes when it needs none.
    #[must_use]
    pub fn as_came(&self) -> (Snapshot, &[u8]) {
        self.came.as_ref().map_or_else(|| (self.current(), &b""[..]), |(bytes, password)| (bytes.clone(), password.as_slice()))
    }

    /// Someone signed the file as it came, whether that still holds or not.
    #[must_use]
    pub fn signed_once(&self) -> bool {
        self.at(&self.dict_at(&self.root(), "AcroForm"), "SigFlags").int().unwrap_or(0) & 1 != 0
    }

    /// Does something to the document and takes it back: what could be done again still can.
    ///
    /// # Errors
    /// What `f` says.
    pub fn apart<T, E>(&mut self, f: impl FnOnce(&mut Self) -> Result<T, E>) -> Result<T, E> {
        self.rollback();
        let undone = std::mem::take(&mut self.undone);
        let edits = self.done.len();
        let result = f(self);
        self.commit(Vec::new());
        self.done.truncate(edits);
        self.undone = undone;
        self.rollback();
        result
    }

    /// Someone signed the file with a certificate: only an update after the signed bytes keeps that sound.
    #[must_use]
    pub fn signed(&self) -> bool {
        !self.rewritten && self.signed_once()
    }

    /// The document with every edit as one update after the file's own bytes: what the page reader draws from.
    #[must_use]
    pub fn current(&self) -> Snapshot {
        self.with(&BTreeMap::new())
    }

    /// `current` with a few objects more.
    fn with(&self, last: &BTreeMap<u32, (u16, Option<Obj>)>) -> Snapshot {
        let mut objects: BTreeMap<u32, &(u16, Option<Obj>)> = BTreeMap::new();
        for r in &self.done {
            objects.extend(r.objects.iter().map(|(n, o)| (*n, o)));
        }
        objects.extend(last.iter().map(|(n, o)| (*n, o)));
        if objects.is_empty() {
            return self.base.clone();
        }
        let base = self.base.as_ref();
        let mut out = Vec::with_capacity(base.len() + (64 << 10));
        out.extend_from_slice(base);
        if !out.ends_with(b"\n") {
            out.push(b'\n');
        }
        // Offsets by number; `None`: free.
        let mut rows: BTreeMap<u32, (u16, Option<usize>)> = BTreeMap::new();
        for (&number, (generation, object)) in &objects {
            let Some(object) = object else {
                rows.insert(number, (*generation, None));
                continue;
            };
            rows.insert(number, (*generation, Some(out.len())));
            out.extend_from_slice(format!("{number} {generation} obj\n").as_bytes());
            if let Obj::Stream(s) = object {
                let kept = s.data.as_ref().map_or_else(
                    || Arc::new(self.file.data((number, *generation), Decode::None).unwrap_or_default()),
                    Arc::clone,
                );
                Obj::Dict(s.dict.clone().with("Length", i64::try_from(kept.len()).unwrap_or(0))).write(&mut out);
                out.extend_from_slice(b"\nstream\n");
                out.extend_from_slice(&kept);
                out.extend_from_slice(b"\nendstream");
            } else {
                object.write(&mut out);
            }
            out.extend_from_slice(b"\nendobj\n");
        }
        self.write_xref(&rows, &mut out);
        Snapshot::from(out)
    }

    fn write_xref(&self, rows: &BTreeMap<u32, (u16, Option<usize>)>, out: &mut Vec<u8>) {
        let start = out.len();
        let mut trailer = Dict::new();
        for key in ["Root", "Info", "ID"] {
            if let Some(v) = self.trailer.get(key) {
                trailer.set(key, v.clone());
            }
        }
        trailer.set("Prev", i64::try_from(self.xref.0).unwrap_or(0));
        let mut rows = rows.clone();
        let size = self.next_id();
        if !self.xref.1 {
            trailer.set("Size", size);
            out.extend_from_slice(b"xref\n");
            for run in runs(&rows) {
                out.extend_from_slice(format!("{} {}\n", run[0], run.len()).as_bytes());
                for n in run {
                    let (generation, at) = rows[&n];
                    out.extend_from_slice(match at {
                        Some(at) => format!("{at:010} {generation:05} n \n"),
                        None => format!("0000000000 {:05} f \n", generation.saturating_add(1)),
                    }.as_bytes());
                }
            }
            out.extend_from_slice(b"trailer\n");
            Obj::Dict(trailer).write(out);
        } else {
            // A file with cross-reference streams goes on with one: older readers follow only one kind.
            rows.insert(size, (0, Some(start)));
            let mut index = Vec::new();
            let mut data = Vec::new();
            for run in runs(&rows) {
                index.push(Obj::from(run[0]));
                index.push(Obj::Int(i64::try_from(run.len()).unwrap_or(0)));
                for n in run {
                    let (generation, at) = rows[&n];
                    data.push(u8::from(at.is_some()));
                    data.extend_from_slice(&(at.unwrap_or(0) as u64).to_be_bytes());
                    data.extend_from_slice(&if at.is_some() { generation } else { generation.saturating_add(1) }.to_be_bytes());
                }
            }
            trailer.set("Type", "XRef");
            trailer.set("Size", size + 1);
            trailer.set("W", vec![Obj::Int(1), Obj::Int(8), Obj::Int(2)]);
            trailer.set("Index", index);
            trailer.set("Length", i64::try_from(data.len()).unwrap_or(0));
            out.extend_from_slice(format!("{size} 0 obj\n").as_bytes());
            Obj::Dict(trailer).write(out);
            out.extend_from_slice(b"\nstream\n");
            out.extend_from_slice(&data);
            out.extend_from_slice(b"\nendstream\nendobj");
        }
        out.extend_from_slice(format!("\nstartxref\n{start}\n%%EOF\n").as_bytes());
    }

    /// The document as a file of its own. Without a signature to keep, only what is in use goes in: what an edit
    /// replaced or took out is not in the file any more.
    ///
    /// # Errors
    /// What libqpdf says.
    pub fn save(&self, how: &Write<'_>) -> Result<Vec<u8>, Error> {
        if self.signed() && how.protect == Protect::Keep && self.updates() {
            return Ok(self.current().as_ref().to_vec());
        }
        self.save_whole(how)
    }

    /// The document written anew, whatever signatures that ends.
    ///
    /// # Errors
    /// What libqpdf says.
    pub fn save_whole(&self, how: &Write<'_>) -> Result<Vec<u8>, Error> {
        // A seal of older bytes would only show as broken.
        let gone = if self.signed_once() { crate::seal::emptied(self) } else { BTreeMap::new() };
        self.anew(how, &gone)
    }

    /// Nothing was taken out for good, so the older bytes may stay.
    pub(crate) fn updates(&self) -> bool {
        !self.done.iter().any(|r| r.whole)
    }

    pub(crate) fn anew(&self, how: &Write<'_>, last: &BTreeMap<u32, (u16, Option<Obj>)>) -> Result<Vec<u8>, Error> {
        Qpdf::open(self.with(last), b"")?.write(how, self.locked.as_ref())
    }
}

/// The numbers in runs that follow each other.
fn runs<T>(rows: &BTreeMap<u32, T>) -> Vec<Vec<u32>> {
    let mut out: Vec<Vec<u32>> = Vec::new();
    for &n in rows.keys() {
        match out.last_mut() {
            Some(run) if run.last().is_some_and(|&l| l + 1 == n) => run.push(n),
            _ => out.push(vec![n]),
        }
    }
    out
}

/// A stream with its data packed when that makes it smaller.
#[must_use]
pub fn packed(mut dict: Dict, data: Vec<u8>) -> Stream {
    use std::io::Write as _;
    if !dict.has("Filter") {
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::new(6));
        if z.write_all(&data).is_ok()
            && let Ok(small) = z.finish()
            && small.len() + 20 < data.len()
        {
            dict.set("Filter", "FlateDecode");
            return Stream { dict, data: Some(Arc::new(small)) };
        }
    }
    Stream { dict, data: Some(Arc::new(data)) }
}

/// The most one stream may unpack to: a few kilobytes can claim gigabytes.
pub(crate) const MAX_INFLATED: u64 = 512 << 20;

pub(crate) fn inflate(data: &[u8]) -> Option<Vec<u8>> {
    inflate_up_to(data, MAX_INFLATED)
}

fn inflate_up_to(data: &[u8], limit: u64) -> Option<Vec<u8>> {
    use std::io::Read as _;
    let mut out = Vec::new();
    flate2::read::ZlibDecoder::new(data).take(limit + 1).read_to_end(&mut out).ok()?;
    (out.len() as u64 <= limit).then_some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_stream_that_unpacks_past_the_limit_is_refused() {
        let Some(small) = packed(Dict::default(), vec![0; 4096]).data else { panic!("no data") };
        assert_eq!(inflate_up_to(&small, 4096), Some(vec![0; 4096]));
        assert_eq!(inflate_up_to(&small, 4095), None);
    }
}
