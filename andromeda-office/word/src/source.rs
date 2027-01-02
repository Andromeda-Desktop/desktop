//! The file itself. What a person changes is changed in its XML, at its own place and nowhere else, so everything that
//! nobody touched is written back byte for byte, the parts that the engine knows nothing of included.

use crate::xml::{self, Tree, characters, escaped};
use wordcraft_doc::bidi::{is_complex_script, is_rtl_script};
use std::io::{Cursor, Read, Write};
use std::ops::Range;
use zip::{CompressionMethod, ZipArchive, ZipWriter, write::SimpleFileOptions};

/// An object of the engine's model (a picture, a field, a bookmark) stands in a paragraph's text as this.
pub const OBJECT: char = '\u{fffc}';
/// The most of a part that is read.
const MAX_PART: u64 = 256 << 20;
/// How many ways are tried to match a paragraph's fields with what the model says.
const MAX_TRIES: u32 = 256;

/// One thing that a look changes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Set {
    /// An element with this value, or an empty one for plain yes; None: without it.
    Element(&'static str, Option<String>),
    /// Some attributes of an element, whose others stay.
    Attributes(&'static str, Vec<(&'static str, Option<String>)>),
    /// No list, though the style has one.
    NoList,
}

/// A change of the XML: at `start`, `new` bytes stand now where `old` stood.
#[derive(Clone, Debug)]
struct Change {
    start: usize,
    old: String,
    new: usize,
}

/// How to take changes back: what stood where, the last one first, and where the paragraphs were.
#[derive(Debug)]
pub struct Back {
    changes: Vec<Change>,
    places: Vec<Option<Range<usize>>>,
}

impl Back {
    /// Adds what was changed after it.
    pub fn join(&mut self, later: Self) {
        self.changes.extend(later.changes);
    }
}

/// What text that was put in looks like.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Lean {
    /// The character before it.
    Before,
    /// The first of those it took the place of.
    First,
    /// The character after it.
    After,
    /// The paragraph's end.
    End,
}

/// How the letters of a run read: Word keeps a font, a size and a weight of their own for each kind.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Script {
    Plain,
    /// Devanagari, Thai and others whose letters join or change.
    Complex,
    /// Arabic, Hebrew.
    Right,
}

impl Script {
    fn of(c: char) -> Option<Self> {
        if is_rtl_script(c) {
            Some(Self::Right)
        } else if is_complex_script(c) {
            Some(Self::Complex)
        } else if c.is_alphanumeric() {
            Some(Self::Plain)
        } else {
            None
        }
    }
}

/// What came of putting text into a paragraph.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Put {
    /// The new text by kinds of letters, in bytes. None: as what it leans on.
    pub parts: Vec<(usize, Option<Script>)>,
    /// The marks among what was taken out, which stay: where they were, in characters.
    pub kept: Vec<usize>,
    pub lean: Lean,
    /// Where the new text went, in characters of the old.
    pub at: usize,
    /// Whether the model can follow by itself. Not beside marks whose places in the file are not known, and not where
    /// letters of another kind were put in: the document is read again then.
    pub sure: bool,
}

pub struct Source {
    file: Vec<u8>,
    /// The name of the part with the body.
    part: String,
    xml: String,
    prefix: String,
    /// Where each paragraph is, by the number it got when the file was read; a new one gets the next. None: it is gone.
    places: Vec<Option<Range<usize>>>,
    /// The changes since somebody last asked for them.
    log: Vec<Change>,
    changed: bool,
}

/// What a character of a paragraph's text is in the XML.
#[derive(Clone, Debug, PartialEq, Eq)]
enum Place {
    /// A letter in a `w:t`, and its bytes.
    Letter(usize, Range<usize>),
    /// A tab, a break or another element that stands for one character.
    Whole(usize),
    /// A picture, a field or a note, and the elements it is made of.
    Object(usize, usize),
    /// A mark that shows nothing, like where a bookmark begins; None: one that could not be told from others near it.
    Mark(Option<usize>),
}

impl Place {
    /// The last element of it.
    fn element(&self) -> Option<usize> {
        match *self {
            Place::Letter(e, _) | Place::Whole(e) | Place::Object(_, e) => Some(e),
            Place::Mark(e) => e,
        }
    }
}

/// New text and where it goes in a paragraph's XML.
struct New {
    at: usize,
    with: String,
    parts: Vec<(usize, Option<Script>)>,
    lean: Lean,
    /// Where it is among the characters of the paragraph.
    index: usize,
}

/// The order in which Word wants what a run looks like.
const RUN_ORDER: [&str; 39] = [
    "rStyle", "rFonts", "b", "bCs", "i", "iCs", "caps", "smallCaps", "strike", "dstrike", "outline", "shadow", "emboss", "imprint",
    "noProof", "snapToGrid", "vanish", "webHidden", "color", "spacing", "w", "kern", "position", "sz", "szCs", "highlight", "u", "effect",
    "bdr", "shd", "fitText", "vertAlign", "rtl", "cs", "em", "lang", "eastAsianLayout", "specVanish", "oMath",
];
/// The same of a paragraph.
pub(crate) const PARAGRAPH_ORDER: [&str; 36] = [
    "pStyle", "keepNext", "keepLines", "pageBreakBefore", "framePr", "widowControl", "numPr", "suppressLineNumbers", "pBdr", "shd", "tabs",
    "suppressAutoHyphens", "kinsoku", "wordWrap", "overflowPunct", "topLinePunct", "autoSpaceDE", "autoSpaceDN", "bidi", "adjustRightInd",
    "snapToGrid", "spacing", "ind", "contextualSpacing", "mirrorIndents", "suppressOverlap", "jc", "textDirection", "textAlignment",
    "textboxTightWrap", "outlineLvl", "divId", "cnfStyle", "rPr", "sectPr", "pPrChange",
];

/// A paragraph read as XML, with the place of each character of its text.
struct Held {
    at: Range<usize>,
    tree: Tree,
    places: Vec<Place>,
}

impl Held {
    /// Whether the places of the objects right before and after `at` are known.
    fn sure(&self, at: usize) -> bool {
        let known = |p: &&Place| !matches!(p, Place::Letter(..) | Place::Whole(_));
        let (before, after) = self.places.split_at(at.min(self.places.len()));
        let mut near = before.iter().rev().take_while(known).chain(after.iter().take_while(known));
        near.all(|p| *p != Place::Mark(None))
    }
}

enum Token {
    Letter(char, Place),
    Object(usize, usize),
    Mark(Option<usize>),
    /// A field: its first and last element and what its result says.
    Field(usize, usize, Vec<Token>),
}

fn part_of(archive: &mut ZipArchive<Cursor<&[u8]>>, name: &str) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    archive.by_name(name).ok()?.take(MAX_PART + 1).read_to_end(&mut out).ok()?;
    (out.len() as u64 <= MAX_PART).then_some(out)
}

/// The part that holds the body, as the package says.
fn body_part(archive: &mut ZipArchive<Cursor<&[u8]>>) -> Option<String> {
    let rels = String::from_utf8(part_of(archive, "_rels/.rels")?).ok()?;
    let mut rest = rels.as_str();
    while let Some(at) = rest.find("<Relationship ").or_else(|| rest.find("<Relationship\n")) {
        let tag = &rest[at..at + rest[at..].find('>')? + 1];
        let value = |name: &str| xml::attributes(tag).find(|(n, _)| *n == name).map(|(_, v)| v);
        if value("Type").is_some_and(|t| t.ends_with("/officeDocument")) {
            return value("Target").map(|t| t.trim_start_matches('/').to_owned());
        }
        rest = &rest[at + tag.len()..];
    }
    None
}

impl Source {
    /// Takes a .docx in hand. None for one that the engine may open but that can't be changed in place, as when it is
    /// locked.
    #[must_use]
    pub fn open(file: &[u8]) -> Option<Self> {
        let mut archive = ZipArchive::new(Cursor::new(file)).ok()?;
        let part = body_part(&mut archive)?;
        let xml = String::from_utf8(part_of(&mut archive, &part)?).ok()?;
        let prefix = xml::word_prefix(&xml)?;
        let places = xml::paragraphs(&xml, &prefix).into_iter().map(Some).collect();
        Some(Self { file: file.to_vec(), part, xml, prefix, places, log: Vec::new(), changed: false })
    }

    #[must_use]
    pub fn changed(&self) -> bool {
        self.changed
    }

    /// The body's XML as it is now.
    #[must_use]
    pub fn xml(&self) -> &str {
        &self.xml
    }

    /// The file with the changes: every other part is copied as it is packed.
    ///
    /// # Errors
    /// When the package can't be written.
    pub fn save(&self) -> std::io::Result<Vec<u8>> {
        if !self.changed {
            return Ok(self.file.clone());
        }
        let mut from = ZipArchive::new(Cursor::new(self.file.as_slice()))?;
        let mut to = ZipWriter::new(Cursor::new(Vec::with_capacity(self.file.len() + self.file.len() / 8)));
        for i in 0..from.len() {
            let entry = from.by_index_raw(i)?;
            if entry.name().is_ok_and(|n| n == self.part.as_str()) {
                let time = entry.last_modified().unwrap_or_default();
                let options = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated).last_modified_time(time);
                to.start_file(self.part.as_str(), options)?;
                to.write_all(self.xml.as_bytes())?;
            } else {
                to.raw_copy_file(entry)?;
            }
        }
        Ok(to.finish()?.into_inner())
    }

    /// Whether the paragraph's text can be told apart in the file, so that it can be changed.
    #[must_use]
    pub fn knows(&self, nth: u32, text: &str) -> bool {
        self.held(nth, text).is_some()
    }

    fn held(&self, nth: u32, text: &str) -> Option<Held> {
        let at = self.places.get((nth as usize).checked_sub(1)?)?.clone()?;
        let piece = &self.xml[at.clone()];
        let tree = Tree::read(piece, &self.prefix)?;
        let text: Vec<char> = text.chars().collect();
        let places = matched(&tokens(piece, &tree), &text)?;
        Some(Held { at, tree, places })
    }

    /// Where the paragraphs are, for [`Self::back`].
    #[must_use]
    pub fn mark(&mut self) -> Back {
        self.log.clear();
        Back { changes: Vec::new(), places: self.places.clone() }
    }

    /// Adds to `back` the changes since.
    pub fn since(&mut self, back: &mut Back) {
        back.changes.append(&mut self.log);
    }

    /// Takes the changes of `back` back, and says how to make them again.
    pub fn back(&mut self, back: Back) -> Back {
        let mut again = Vec::with_capacity(back.changes.len());
        for change in back.changes.into_iter().rev() {
            let range = change.start..change.start + change.new;
            again.push(Change { start: change.start, old: self.xml[range.clone()].to_owned(), new: change.old.len() });
            self.xml.replace_range(range, &change.old);
        }
        self.changed = true;
        Back { changes: again, places: std::mem::replace(&mut self.places, back.places) }
    }

    /// Puts `with` in place of `range` of the body, and keeps count of where the paragraphs are.
    fn put(&mut self, range: Range<usize>, with: &str) {
        self.log.push(Change { start: range.start, old: self.xml[range.clone()].to_owned(), new: with.len() });
        self.xml.replace_range(range.clone(), with);
        #[allow(clippy::cast_possible_wrap)]
        let by = with.len() as isize - range.len() as isize;
        for place in self.places.iter_mut().flatten() {
            if place.start >= range.end {
                place.start = place.start.saturating_add_signed(by);
            }
            if place.end >= range.end {
                place.end = place.end.saturating_add_signed(by);
            }
        }
        self.changed = true;
    }

    fn name(&self, local: &str) -> String {
        if self.prefix.is_empty() { local.to_owned() } else { format!("{}:{local}", self.prefix) }
    }

    /// Text as it goes into a run that is open in a `w:t`: tabs and breaks are elements of their own.
    fn run_text(&self, text: &str) -> String {
        let t = self.name("t");
        let mut out = String::new();
        for c in text.chars() {
            let element = match c {
                '\t' => format!("<{}/>", self.name("tab")),
                '\n' => format!("<{}/>", self.name("br")),
                '\u{c}' => format!("<{} {}=\"page\"/>", self.name("br"), self.name("type")),
                '\u{e}' => format!("<{} {}=\"column\"/>", self.name("br"), self.name("type")),
                '\u{2011}' => format!("<{}/>", self.name("noBreakHyphen")),
                '\u{ad}' => format!("<{}/>", self.name("softHyphen")),
                OBJECT => continue,
                c => {
                    out.push_str(&escaped(c.encode_utf8(&mut [0; 4])));
                    continue;
                }
            };
            out.push_str(&format!("</{t}>{element}<{t} xml:space=\"preserve\">"));
        }
        out
    }

    /// Puts `new` in place of the characters `from..to` of a paragraph that says `text`, and tells what came of it.
    /// None, with nothing changed, where the file doesn't let that be told apart.
    pub fn replace(&mut self, nth: u32, text: &str, from: usize, to: usize, new: &str) -> Option<Put> {
        self.open_up(nth);
        let held = self.held(nth, text)?;
        if from > to || to > held.places.len() {
            return None;
        }
        let (all, tree) = (&held.tree.all, &held.tree);
        let put = if new.is_empty() { None } else { Some(self.new_text(&held, from, to, new)?) };
        // The elements that go whole, and the letters that go out of one that stays.
        let mut gone = vec![false; all.len()];
        let mut letters: Vec<Range<usize>> = Vec::new();
        let mut kept = Vec::new();
        for (i, place) in held.places.iter().enumerate().take(to).skip(from) {
            match place {
                Place::Letter(e, bytes) => {
                    gone[*e] = true;
                    match letters.last_mut() {
                        Some(last) if last.end == bytes.start => last.end = bytes.end,
                        _ => letters.push(bytes.clone()),
                    }
                }
                Place::Whole(e) => gone[*e] = true,
                Place::Object(first, last) if first == last => gone[*first] = true,
                Place::Object(first, last) => {
                    let (start, end) = (all[*first].start, all[*last].end);
                    for (i, e) in all.iter().enumerate() {
                        let in_run = e.parent.is_some_and(|p| all[p].name == "w:r") && e.name != "w:rPr";
                        gone[i] |= in_run && e.start >= start && e.end <= end;
                    }
                }
                Place::Mark(_) => kept.push(i),
            }
        }
        for (i, place) in held.places.iter().enumerate() {
            if let Place::Letter(e, _) = place
                && !(from..to).contains(&i)
            {
                gone[*e] = false;
            }
        }
        if let Some(New { at, .. }) = &put {
            // New text goes into it.
            for (i, e) in all.iter().enumerate() {
                gone[i] &= !(e.inner <= *at && *at <= e.close && !e.single());
            }
        }
        // A run with nothing left goes, and so does what held only that run.
        for i in (1..all.len()).rev() {
            let holds = matches!(all[i].name.as_str(), "w:r" | "w:hyperlink" | "w:ins" | "w:del" | "w:smartTag" | "w:moveTo" | "w:moveFrom");
            let mut inside = all[i].kids.iter().filter(|&&k| !all[k].name.ends_with("Pr")).peekable();
            let beside = put.as_ref().is_some_and(|n| all[i].inner <= n.at && n.at <= all[i].close);
            gone[i] |= holds && !beside && inside.peek().is_some() && inside.all(|&k| gone[k]);
        }
        let mut changes: Vec<(Range<usize>, String)> = Vec::new();
        for i in (0..all.len()).filter(|&i| gone[i]) {
            if !tree.up(i).skip(1).any(|p| gone[p]) {
                changes.push((all[i].start..all[i].end, String::new()));
            }
        }
        let whole: Vec<Range<usize>> = changes.iter().map(|(r, _)| r.clone()).collect();
        letters.retain(|l| !whole.iter().any(|w| w.start <= l.start && l.end <= w.end));
        changes.extend(letters.into_iter().map(|l| (l, String::new())));
        let mut out = Put { parts: Vec::new(), kept, lean: Lean::End, at: from, sure: held.sure(from) && held.sure(to) };
        if let Some(New { at, with, parts, lean, index }) = put {
            out.sure &= parts.iter().all(|(_, script)| script.is_none());
            (out.parts, out.lean, out.at) = (parts, lean, index);
            match changes.iter_mut().find(|(r, _)| r.start == at && !whole.contains(r)) {
                Some((_, w)) => *w = with,
                None => changes.push((at..at, with)),
            }
        }
        changes.sort_by_key(|(r, _)| std::cmp::Reverse((r.start, r.end)));
        for (range, with) in changes {
            self.put(held.at.start + range.start..held.at.start + range.end, &with);
        }
        self.keep_spaces(nth);
        Some(out)
    }

    /// Where new text goes in the piece, what it is there, and what it looks like: it goes into the text of the letter
    /// before it, else of the one after, else beside what stands there, else into a run of its own.
    fn new_text(&self, held: &Held, from: usize, to: usize, new: &str) -> Option<New> {
        let (all, tree, places) = (&held.tree.all, &held.tree, &held.places);
        let piece = &self.xml[held.at.clone()];
        let within = |e: usize, names: &[&str]| tree.up(e).filter(|&e| names.contains(&all[e].name.as_str())).last();
        let struck = |e: usize| within(e, &["w:del", "w:moveFrom"]).is_some();
        let link = |place: Option<&Place>| place.and_then(Place::element).and_then(|e| within(e, &["w:hyperlink"]));
        let before = from.checked_sub(1).and_then(|i| places.get(i));
        let (first, after) = (places.get(from).filter(|_| to > from), places.get(to));
        // At the edge of a link it is not part of the link.
        let same = |place: Option<&Place>, other: Option<&Place>| link(place).is_none() || link(place) == link(other);
        let look_of = |e: Option<usize>| e.map_or("", |p| &piece[all[p].start..all[p].end]);
        let lean = |place: Option<&Place>, end: bool, lean: Lean| -> Option<New> {
            let (e, at, letter) = match place? {
                Place::Letter(e, bytes) => (*e, if end { bytes.end } else { bytes.start }, piece[bytes.clone()].chars().next()),
                Place::Whole(e) => (*e, if end { all[*e].end } else { all[*e].start }, None),
                _ => return None,
            };
            let run = all[e].parent.filter(|&r| all[r].name == "w:r" && !struck(e))?;
            let open = &piece[all[run].start..all[run].inner];
            let (with, parts) = self.typed(new, open, look_of(tree.child(run, "w:rPr")), letter, matches!(place?, Place::Letter(..)));
            Some(New { at, with, parts, lean, index: from })
        };
        if (same(first, before) || same(first, after))
            && let Some(new) = lean(first, false, Lean::First)
        {
            return Some(new);
        }
        if same(before, after)
            && let Some(new) = lean(before, true, Lean::Before)
        {
            return Some(new);
        }
        if same(after, before)
            && let Some(new) = lean(after, false, Lean::After)
        {
            return Some(new);
        }
        let (t, r) = (self.name("t"), self.name("r"));
        let run = |look: &str, at: usize, lean: Lean, index: usize| {
            let (with, parts) = self.typed(new, &format!("<{r}>"), look, None, true);
            New { at, with: format!("<{r}>{look}<{t} xml:space=\"preserve\">{with}</{t}></{r}>"), parts, lean, index }
        };
        let mark = self.mark_look(piece, tree);
        // The last thing before it that has a place.
        if let Some((i, e)) = (0..from).rev().find_map(|i| Some((i, places[i].element()?))) {
            let own = tree.up(e).find(|&e| all[e].name == "w:r");
            let leaves = !same(before, after);
            let mut outer = own.unwrap_or(e);
            while let Some(p) = all[outer].parent.filter(|&p| {
                let name = all[p].name.as_str();
                matches!(name, "w:r" | "w:del" | "w:moveFrom" | "w:fldSimple") || (leaves && name == "w:hyperlink")
            }) {
                outer = p;
            }
            return Some(match own {
                Some(own) if !leaves => run(look_of(tree.child(own, "w:rPr")), all[outer].end, Lean::Before, i + 1),
                _ => run(&mark, all[outer].end, Lean::End, i + 1),
            });
        }
        let own = all.first().filter(|o| !o.single())?;
        let at = tree.child(0, "w:pPr").map_or(own.inner, |l| all[l].end);
        Some(run(&mark, at, Lean::End, 0))
    }

    /// The look of a paragraph's end, as a run has it: without what is said of the end alone.
    fn mark_look(&self, piece: &str, tree: &Tree) -> String {
        let Some(look) = tree.child(0, "w:pPr").and_then(|p| tree.child(p, "w:rPr")) else { return String::new() };
        let all = &tree.all;
        let mut out = piece[all[look].start..all[look].end].to_owned();
        for &k in all[look].kids.iter().rev() {
            if matches!(all[k].name.as_str(), "w:ins" | "w:del" | "w:moveFrom" | "w:moveTo" | "w:rPrChange") {
                out.replace_range(all[k].start - all[look].start..all[k].end - all[look].start, "");
            }
        }
        out
    }

    /// New text as it goes into a run that begins with the tag `open` and looks as `look` says, beside the letter `by`.
    /// Letters of another kind get runs of their own. `inside`: it goes into a text, not between two elements.
    fn typed(&self, new: &str, open: &str, look: &str, by: Option<char>, inside: bool) -> (String, Vec<(usize, Option<Script>)>) {
        let (t, r) = (self.name("t"), self.name("r"));
        let is = |name: &str| {
            Tree::read(look, &self.prefix).and_then(|t| t.child(0, name).map(|e| look[t.all[e].start..t.all[e].end].to_owned())).is_some_and(|tag| {
                !xml::attributes(&tag).any(|(n, v)| n.ends_with("val") && matches!(v, "0" | "false" | "off"))
            })
        };
        let own = if is("w:rtl") {
            Script::Right
        } else if is("w:cs") {
            Script::Complex
        } else {
            Script::Plain
        };
        // Letters that the file keeps in a plain run stay together with new ones of their kind.
        let loose = by.and_then(Script::of).filter(|&s| s != Script::Plain && own == Script::Plain);
        let kind = |c: char| Script::of(c).map(|s| if loose == Some(s) { Script::Plain } else { s });
        let mut parts: Vec<(String, Script)> = Vec::new();
        for c in new.chars() {
            let last = parts.last().map_or(own, |p| p.1);
            // Digits and signs go with what is before them.
            let script = if c.is_ascii_digit() && last != Script::Plain { last } else { kind(c).unwrap_or(last) };
            match parts.last_mut() {
                Some((text, s)) if *s == script => text.push(c),
                _ => parts.push((c.to_string(), script)),
            }
        }
        let preserve = format!("<{t} xml:space=\"preserve\">");
        let mut out = if inside { String::new() } else { preserve.clone() };
        let mut told = Vec::new();
        for (text, script) in &parts {
            let said = self.run_text(text);
            if *script == own {
                out.push_str(&said);
            } else {
                let plain = self.with(&self.with(look, "rPr", "cs", None), "rPr", "rtl", None);
                let other = match script {
                    Script::Plain => plain,
                    Script::Complex => self.with(&plain, "rPr", "cs", Some(&format!("<{}/>", self.name("cs")))),
                    Script::Right => self.with(&plain, "rPr", "rtl", Some(&format!("<{}/>", self.name("rtl")))),
                };
                out.push_str(&format!("</{t}></{r}><{r}>{other}{preserve}{said}</{t}></{r}>{open}{look}{preserve}"));
            }
            told.push((text.len(), (*script != own).then_some(*script)));
        }
        if !inside {
            out.push_str(&format!("</{t}>"));
        }
        (out, told)
    }

    /// `props`, a `w:rPr` or `w:pPr` as the file has it or nothing, with its element `name` as `new` says; None: without it.
    fn with(&self, props: &str, holder: &str, name: &str, new: Option<&str>) -> String {
        let order: &[&str] = if holder == "rPr" { &RUN_ORDER } else { &PARAGRAPH_ORDER };
        let place = |n: &str| n.strip_prefix("w:").and_then(|n| order.iter().position(|o| *o == n)).unwrap_or(order.len());
        let tag = self.name(holder);
        let Some(tree) = Tree::read(props, &self.prefix).filter(|t| !t.all[0].single()) else {
            return new.map_or_else(|| props.to_owned(), |new| format!("<{tag}>{new}</{tag}>"));
        };
        let mut out = props.to_owned();
        let full = format!("w:{name}");
        let at = tree.all[0].kids.iter().find(|&&k| place(&tree.all[k].name) >= place(&full)).map_or(tree.all[0].close, |&k| tree.all[k].start);
        let end = tree.child(0, &full).map_or(at, |k| tree.all[k].end);
        let at = tree.child(0, &full).map_or(at, |k| tree.all[k].start);
        out.replace_range(at..end, new.unwrap_or_default());
        out
    }

    /// Opens a paragraph that is written as one tag, `<w:p/>`.
    fn open_up(&mut self, nth: u32) {
        let Some(at) = (nth as usize).checked_sub(1).and_then(|n| self.places.get(n).cloned().flatten()) else { return };
        if self.xml[at.clone()].ends_with("/>") && Tree::read(&self.xml[at.clone()], &self.prefix).is_some_and(|t| t.all[0].single()) {
            let close = format!("></{}>", self.name("p"));
            self.put(at.end - 2..at.end, &close);
        }
    }

    /// Ends the paragraph after its first `at` characters. The rest goes on in a new one, whose number comes back, with
    /// whether the model can follow by itself and whether the new one shows nothing yet
    /// and so goes on looking as the text before it.
    pub fn split(&mut self, nth: u32, text: &str, at: usize) -> Option<(u32, bool, bool)> {
        self.open_up(nth);
        let held = self.held(nth, text)?;
        let piece = self.xml[held.at.clone()].to_owned();
        let all = &held.tree.all;
        let own = all.first()?;
        let looks = held.tree.child(0, "w:pPr");
        let sure = held.sure(at);
        let p = self.name("p");
        // The looks of the paragraph go on, and where a section ends stays with the last one.
        let look = looks.map_or("", |l| &piece[all[l].start..all[l].end]);
        let ends = looks.and_then(|l| held.tree.child(l, "w:sectPr")).map(|s| all[s].start..all[s].end);
        let last = held.places.get(..at)?.iter().rev().find(|p| p.element().is_some());
        let (cut, within) = match last {
            Some(Place::Letter(e, bytes)) => (bytes.end, Some(*e)),
            Some(Place::Whole(e) | Place::Object(_, e) | Place::Mark(Some(e))) => (all[*e].end, all[*e].parent),
            _ => (looks.map_or(own.inner, |l| all[l].end), None),
        };
        // What is open there closes and opens again.
        let (mut closing, mut opening) = (String::new(), String::new());
        for e in within.into_iter().flat_map(|e| held.tree.up(e)).take_while(|&e| e != 0) {
            let element = &all[e];
            if matches!(element.name.as_str(), "w:sdt" | "w:sdtContent" | "w:fldSimple") {
                return None;
            }
            closing.push_str(&piece[element.close..element.end]);
            let style = held.tree.child(e, "w:rPr").map_or("", |r| &piece[all[r].start..all[r].end]);
            opening = format!("{}{style}{opening}", &piece[element.start..element.inner]);
        }
        let mut look = if at > 0 { self.without_drop_cap(look) } else { look.to_owned() };
        let mut empty = held.places[at..].iter().all(|p| matches!(p, Place::Mark(_)));
        let run = last.and_then(Place::element).and_then(|e| held.tree.up(e).find(|&e| all[e].name == "w:r"));
        empty &= run.is_some();
        if empty && let Some(run) = run {
            // What is typed there goes on as it was before.
            let as_run = held.tree.child(run, "w:rPr").map(|r| self.without_link(&piece[all[r].start..all[r].end]));
            look = self.with(&look, "pPr", "rPr", as_run.as_deref());
        }
        let between = format!("{closing}</{p}><{p}>{look}{opening}");
        let from = held.at.start;
        self.put(from + cut..from + cut, &between);
        let middle = from + cut + closing.len() + p.len() + 3;
        let end = self.places[nth as usize - 1].clone()?.end;
        self.places[nth as usize - 1] = Some(from..middle);
        self.places.push(Some(middle..end));
        if let Some(ends) = ends {
            self.put(from + ends.start..from + ends.end, "");
        }
        let new = u32::try_from(self.places.len()).ok()?;
        self.keep_spaces(nth);
        self.keep_spaces(new);
        Some((new, sure, empty))
    }

    /// Takes out what is between two paragraphs of one place, tables too. What opens or closes there but not both stays,
    /// and so do marks. None: not possible; else whether anything was there.
    pub fn clear_between(&mut self, first: u32, second: u32) -> Option<bool> {
        let place = |n: u32| (n as usize).checked_sub(1).and_then(|n| self.places.get(n).cloned().flatten());
        let (Some(a), Some(b)) = (place(first), place(second)) else { return None };
        if a.end > b.start {
            return None;
        }
        let range = a.end..b.start;
        let stays = xml::unpaired(&self.xml[range.clone()], &self.prefix);
        for place in &mut self.places {
            if place.as_ref().is_some_and(|p| p.start >= range.start && p.end <= range.end) {
                *place = None;
            }
        }
        let any = !range.is_empty();
        if any {
            self.put(range, &stays);
        }
        Some(any)
    }

    /// Counts the paragraphs anew, as they are when the file is read again.
    pub fn count_again(&mut self) {
        self.places = xml::paragraphs(&self.xml, &self.prefix).into_iter().map(Some).collect();
    }

    /// Takes the paragraph `second` into the end of `first`. `looks`: the paragraph looks as the second did.
    pub fn join(&mut self, first: u32, second: u32, looks: bool) -> bool {
        let place = |n: u32| (n as usize).checked_sub(1).and_then(|n| self.places.get(n).cloned().flatten());
        let (Some(a), Some(b)) = (place(first), place(second)) else { return false };
        if a.end > b.start {
            return false;
        }
        let (head, tail) = (self.xml[a.clone()].to_owned(), self.xml[b.clone()].to_owned());
        let (Some(x), Some(y)) = (Tree::read(&head, &self.prefix), Tree::read(&tail, &self.prefix)) else { return false };
        let p = self.name("p");
        let (ppr, sect) = (self.name("pPr"), self.name("sectPr"));
        let part = |piece: &str, tree: &Tree, e: Option<usize>| e.map_or(String::new(), |e| piece[tree.all[e].start..tree.all[e].end].to_owned());
        let (lx, ly) = (x.child(0, "w:pPr"), y.child(0, "w:pPr"));
        // The looks of one of them, and the end of a section only where the second had it.
        let (from, tree, which) = if looks { (&tail, &y, ly) } else { (&head, &x, lx) };
        let mut look = part(from, tree, which);
        if let Some(s) = which.and_then(|l| tree.child(l, "w:sectPr")) {
            look = look.replacen(&part(from, tree, Some(s)), "", 1);
        }
        let ends = part(&tail, &y, ly.and_then(|l| y.child(l, "w:sectPr")));
        if !ends.is_empty() {
            debug_assert!(ends.contains(&sect));
            look = match look.rfind(&format!("</{ppr}>")) {
                // Before a change that is tracked, which comes last.
                Some(close) => {
                    let at = look.rfind(&format!("<{}", self.name("pPrChange"))).unwrap_or(close);
                    format!("{}{ends}{}", &look[..at], &look[at..])
                }
                None => format!("<{ppr}>{ends}</{ppr}>"),
            };
        }
        let inside = |piece: &str, tree: &Tree, l: Option<usize>| {
            let own = &tree.all[0];
            if own.single() { String::new() } else { piece[l.map_or(own.inner, |l| tree.all[l].end)..own.close].to_owned() }
        };
        let open = head[..x.all[0].inner].trim_end_matches('>').trim_end_matches('/').to_owned();
        let whole = format!("{open}>{look}{}{}</{p}>", inside(&head, &x, lx), inside(&tail, &y, ly));
        // What the second held inside it, like a text box, comes along, and its order stays.
        let mut order: Vec<usize> = (0..self.places.len()).filter(|&i| i != second as usize - 1 && self.places[i].is_some()).collect();
        order.sort_by_key(|&i| self.places[i].as_ref().map(|r| (r.start, std::cmp::Reverse(r.end))));
        self.put(b, "");
        self.places[second as usize - 1] = None;
        self.put(a, &whole);
        let found = xml::paragraphs(&self.xml, &self.prefix);
        if order.len() == found.len() {
            for (i, r) in order.into_iter().zip(found) {
                self.places[i] = Some(r);
            }
        }
        true
    }

    fn without_link(&self, look: &str) -> String {
        let style = Tree::read(look, &self.prefix).and_then(|t| t.child(0, "w:rStyle").map(|s| look[t.all[s].start..t.all[s].end].to_owned()));
        let linked = style.is_some_and(|s| xml::attributes(&s).any(|(n, v)| n.ends_with("val") && v.contains("yperlink")));
        if linked { self.with(look, "rPr", "rStyle", None) } else { look.to_owned() }
    }

    fn without_drop_cap(&self, look: &str) -> String {
        let held = Tree::read(look, &self.prefix);
        let frame = held.as_ref().and_then(|t| t.child(0, "w:framePr").map(|f| t.all[f].start..t.all[f].end));
        match frame {
            Some(f) if look[f.clone()].contains("dropCap") => format!("{}{}", &look[..f.start], &look[f.end..]),
            _ => look.to_owned(),
        }
    }

    /// Gives the characters `from..to` of a paragraph another look; the whole of it: its end too.
    pub fn look(&mut self, nth: u32, text: &str, from: usize, to: usize, sets: &[Set]) -> bool {
        if to > from {
            // The runs end where the look does.
            for at in [to, from] {
                if !self.cut(nth, text, at) {
                    return false;
                }
            }
        }
        let Some(held) = self.held(nth, text) else { return false };
        let (all, tree) = (&held.tree.all, &held.tree);
        let piece = self.xml[held.at.clone()].to_owned();
        let mut runs = Vec::new();
        for place in &held.places[from..to] {
            let (first, last) = match place {
                Place::Letter(e, _) | Place::Whole(e) => (*e, *e),
                Place::Object(first, last) => (*first, *last),
                Place::Mark(_) => continue,
            };
            // A field's runs are all between its ends; a picture has runs of its own that are not meant.
            let run = |e: usize| tree.up(e).find(|&e| all[e].name == "w:r");
            let (Some(a), Some(b)) = (run(first), run(last)) else { continue };
            runs.extend((a..=b).filter(|&e| all[e].name == "w:r" && (a == b && e == a || a != b && tree.up(e).skip(1).all(|p| all[p].name != "w:r"))));
        }
        runs.sort_unstable();
        runs.dedup();
        for &run in runs.iter().rev() {
            let old = tree.child(run, "w:rPr").map_or(all[run].inner..all[run].inner, |p| all[p].start..all[p].end);
            let new = self.set(&piece[old.clone()], "rPr", sets);
            self.put(held.at.start + old.start..held.at.start + old.end, &new);
        }
        let whole = held.places[..from].iter().chain(&held.places[to..]).all(|p| matches!(p, Place::Mark(_)));
        if whole {
            self.open_up(nth);
            let Some(at) = self.places[nth as usize - 1].clone() else { return false };
            let piece = self.xml[at.clone()].to_owned();
            let Some(tree) = Tree::read(&piece, &self.prefix) else { return false };
            let own = tree.child(0, "w:pPr").map_or(tree.all[0].inner..tree.all[0].inner, |p| tree.all[p].start..tree.all[p].end);
            let props = &piece[own.clone()];
            let end = Tree::read(props, &self.prefix).and_then(|t| t.child(0, "w:rPr").map(|r| props[t.all[r].start..t.all[r].end].to_owned()));
            let end = self.set(&end.unwrap_or_default(), "rPr", sets);
            let new = self.with(props, "pPr", "rPr", Some(&end));
            self.put(at.start + own.start..at.start + own.end, &new);
        }
        true
    }

    /// Gives a paragraph another look.
    pub fn paragraph_look(&mut self, nth: u32, sets: &[Set]) -> bool {
        self.open_up(nth);
        let Some(at) = (nth as usize).checked_sub(1).and_then(|n| self.places.get(n).cloned().flatten()) else { return false };
        let piece = self.xml[at.clone()].to_owned();
        let Some(tree) = Tree::read(&piece, &self.prefix) else { return false };
        let own = tree.child(0, "w:pPr").map_or(tree.all[0].inner..tree.all[0].inner, |p| tree.all[p].start..tree.all[p].end);
        let new = self.set(&piece[own.clone()], "pPr", sets);
        self.put(at.start + own.start..at.start + own.end, &new);
        true
    }

    fn set(&self, props: &str, holder: &str, sets: &[Set]) -> String {
        sets.iter().fold(props.to_owned(), |props, set| match set {
            Set::Element(name, None) => self.with(&props, holder, name, None),
            Set::NoList => {
                let (list, id) = (self.name("numPr"), self.name("numId"));
                self.with(&props, holder, "numPr", Some(&format!("<{list}><{id} {}=\"0\"/></{list}>", self.name("val"))))
            }
            Set::Element(name, Some(value)) => {
                let value = if value.is_empty() { String::new() } else { format!(" {}=\"{}\"", self.name("val"), escaped(value)) };
                self.with(&props, holder, name, Some(&format!("<{}{value}/>", self.name(name))))
            }
            Set::Attributes(name, values) => {
                let full = format!("w:{name}");
                let now = Tree::read(&props, &self.prefix).and_then(|t| t.child(0, &full).map(|e| props[t.all[e].start..t.all[e].end].to_owned()));
                let mut out = format!("<{}", self.name(name));
                let set = |n: &str| values.iter().any(|(v, _)| self.name(v) == n);
                for (n, v) in now.iter().flat_map(|tag| xml::attributes(tag)).filter(|(n, _)| !set(n)) {
                    out.push_str(&format!(" {n}=\"{v}\""));
                }
                for (n, v) in values {
                    if let Some(v) = v {
                        out.push_str(&format!(" {}=\"{}\"", self.name(n), escaped(v)));
                    }
                }
                let bare = !out.contains('=');
                out.push_str("/>");
                self.with(&props, holder, name, (!bare).then_some(out.as_str()))
            }
        })
    }

    /// Ends a run before the character `at`, when that is within one.
    fn cut(&mut self, nth: u32, text: &str, at: usize) -> bool {
        let Some(held) = self.held(nth, text) else { return false };
        let (all, tree) = (&held.tree.all, &held.tree);
        let (Some(before), Some(after)) = (at.checked_sub(1).and_then(|i| held.places.get(i)), held.places.get(at)) else { return true };
        let (within, cut) = match (before, after) {
            (Place::Letter(a, bytes), Place::Letter(b, _)) if a == b => (Some(*a), bytes.end),
            (_, Place::Letter(e, _) | Place::Whole(e) | Place::Object(e, _)) => (None, all[*e].start),
            _ => return true,
        };
        let inner = |p: &Place| match p {
            Place::Object(first, _) => Some(*first),
            p => p.element(),
        };
        let (Some(a), Some(b)) = (before.element(), inner(after)) else { return true };
        let run = |e: usize| all[e].parent.filter(|&r| all[r].name == "w:r");
        let (Some(run), true) = (run(b), run(a) == run(b)) else { return true };
        let piece = &self.xml[held.at.clone()];
        let look = tree.child(run, "w:rPr").map_or("", |p| &piece[all[p].start..all[p].end]);
        let (open, close) = (&piece[all[run].start..all[run].inner], &piece[all[run].close..all[run].end]);
        let between = match within {
            Some(t) => format!("{}{close}{open}{look}{}", &piece[all[t].close..all[t].end], &piece[all[t].start..all[t].inner]),
            None => format!("{close}{open}{look}"),
        };
        self.put(held.at.start + cut..held.at.start + cut, &between);
        self.keep_spaces(nth);
        true
    }

    /// Marks the texts of a paragraph that begin or end with a space, and takes out the empty ones.
    fn keep_spaces(&mut self, nth: u32) {
        let Some(at) = self.places.get(nth as usize - 1).cloned().flatten() else { return };
        let Some(tree) = Tree::read(&self.xml[at.clone()], &self.prefix) else { return };
        for element in tree.all.iter().rev().filter(|e| matches!(e.name.as_str(), "w:t" | "w:delText") && !e.single()) {
            let (start, end) = (at.start + element.start, at.start + element.end);
            let said = &self.xml[at.start + element.inner..at.start + element.close];
            if said.is_empty() {
                // And its run, when there is nothing else in it.
                let run = element.parent.filter(|&r| {
                    tree.all[r].name == "w:r" && tree.all[r].kids.iter().all(|&k| tree.all[k].start == element.start || tree.all[k].name == "w:rPr")
                });
                let range = run.map_or(start..end, |r| at.start + tree.all[r].start..at.start + tree.all[r].end);
                self.put(range, "");
                continue;
            }
            let open = &self.xml[start..at.start + element.inner];
            if (said.starts_with(char::is_whitespace) || said.ends_with(char::is_whitespace)) && !open.contains("xml:space") {
                let name = at.start + element.inner - 1;
                self.put(name..name, " xml:space=\"preserve\"");
            }
        }
    }
}

/// What a paragraph holds, in order.
fn tokens(piece: &str, tree: &Tree) -> Vec<Token> {
    let mut read = Reading { piece, tree, out: Vec::new(), fields: Vec::new() };
    read.inside(0);
    // A field that ends in another paragraph, or began in one before.
    while let Some((_, _, held)) = read.fields.pop() {
        let into: &mut Vec<Token> = read.held();
        into.push(Token::Mark(None));
        into.extend(held);
    }
    read.out
}

struct Reading<'a> {
    piece: &'a str,
    tree: &'a Tree,
    out: Vec<Token>,
    /// The fields that are open: where each began, whether its result has, and what that says.
    fields: Vec<(usize, bool, Vec<Token>)>,
}

impl Reading<'_> {
    fn held(&mut self) -> &mut Vec<Token> {
        match self.fields.last_mut() {
            Some((_, _, held)) => held,
            None => &mut self.out,
        }
    }

    fn inside(&mut self, of: usize) {
        for at in self.tree.all[of].kids.clone() {
            self.element(at);
        }
    }

    fn element(&mut self, at: usize) {
        let element = &self.tree.all[at];
        let letter = |c: char| Token::Letter(c, Place::Whole(at));
        // A field's code is not text.
        let code = self.fields.last().is_some_and(|(_, result, _)| !result);
        match element.name.as_str() {
            "w:r" | "w:hyperlink" | "w:ins" | "w:del" | "w:moveTo" | "w:moveFrom" | "w:smartTag" | "w:customXml" | "w:dir" | "w:bdo" => self.inside(at),
            "w:sdt" => {
                if let Some(content) = self.tree.child(at, "w:sdtContent") {
                    self.held().push(Token::Mark(None));
                    self.inside(content);
                    self.held().push(Token::Mark(None));
                }
            }
            "w:fldSimple" => {
                self.fields.push((at, true, Vec::new()));
                self.inside(at);
                if let Some((_, _, held)) = self.fields.pop() {
                    self.held().push(Token::Field(at, at, held));
                }
            }
            "w:fldChar" => {
                let tag = &self.piece[element.start..element.inner];
                match xml::attributes(tag).find(|(n, _)| n.ends_with("fldCharType")).map(|(_, v)| v) {
                    Some("begin") => self.fields.push((at, false, Vec::new())),
                    Some("separate") => {
                        if let Some((_, result, held)) = self.fields.last_mut() {
                            *result = true;
                            held.clear();
                        }
                    }
                    Some("end") => match self.fields.pop() {
                        Some((first, _, held)) => self.held().push(Token::Field(first, at, held)),
                        None => self.out.push(Token::Mark(None)),
                    },
                    _ => {}
                }
            }
            _ if code => {}
            "w:t" | "w:delText" => {
                let letters = characters(self.piece, element.inner..element.close);
                let all = letters.into_iter().filter(|(c, _)| !c.is_control() || *c == '\t' || *c == '\n');
                let into = self.held();
                into.extend(all.map(|(c, bytes)| Token::Letter(c, Place::Letter(at, bytes))));
            }
            "w:tab" => self.held().push(letter('\t')),
            "w:cr" => self.held().push(letter('\n')),
            "w:noBreakHyphen" => self.held().push(letter('\u{2011}')),
            "w:softHyphen" => self.held().push(letter('\u{ad}')),
            "w:br" => {
                let tag = &self.piece[element.start..element.inner];
                let kind = xml::attributes(tag).find(|(n, _)| n.ends_with("type")).map(|(_, v)| v);
                self.held().push(letter(match kind {
                    Some("page") => '\u{c}',
                    Some("column") => '\u{e}',
                    _ => '\n',
                }));
            }
            "w:sym" => {
                let tag = &self.piece[element.start..element.inner];
                let code = xml::attributes(tag).find(|(n, _)| n.ends_with("char")).and_then(|(_, v)| u32::from_str_radix(v, 16).ok());
                if let Some(c) = code.and_then(char::from_u32) {
                    self.held().push(letter(c));
                }
            }
            "w:drawing" | "w:pict" | "w:object" | "w:ruby" | "w:footnoteReference" | "w:endnoteReference" | "w:ptab" | "w:pgNum" | "m:oMath"
            | "mc:AlternateContent" => self.held().push(Token::Object(at, at)),
            "m:oMathPara" => self.inside(at),
            "w:bookmarkStart" | "w:bookmarkEnd" | "w:commentRangeStart" | "w:commentRangeEnd" | "w:permStart" | "w:permEnd" | "w:commentReference" => {
                self.held().push(Token::Mark(Some(at)));
            }
            _ => {}
        }
    }
}

fn fields(tokens: &[Token]) -> u32 {
    tokens.iter().map(|t| if let Token::Field(_, _, held) = t { 1 + fields(held) } else { 0 }).sum()
}

/// The place of each character of `text`, where the file and the model say the same.
fn matched(tokens: &[Token], text: &[char]) -> Option<Vec<Place>> {
    let ways = 1u32.checked_shl(fields(tokens)).unwrap_or(MAX_TRIES).min(MAX_TRIES);
    (0..ways).find_map(|way| {
        let mut m = Match { text, at: 0, way, fields: 0, places: vec![Place::Mark(None); text.len()], between: Vec::new() };
        (m.all(tokens) && m.end()).then_some(m.places)
    })
}

struct Match<'a> {
    text: &'a [char],
    at: usize,
    /// For each field a bit: whether its result is text (0) or the field is one object.
    way: u32,
    fields: u32,
    places: Vec<Place>,
    /// The objects and marks of the file since the last letter.
    between: Vec<Place>,
}

impl Match<'_> {
    /// Gives the objects of the model up to the next letter their places, when there are as many in the file.
    fn objects(&mut self) {
        let from = self.at;
        while self.text.get(self.at) == Some(&OBJECT) {
            self.at += 1;
        }
        let count = self.at - from;
        let between = std::mem::take(&mut self.between);
        if between.len() == count {
            self.places[from..self.at].clone_from_slice(&between);
        } else {
            // The marks that the model left out.
            let shown: Vec<Place> = between.into_iter().filter(|p| !matches!(p, Place::Mark(_))).collect();
            if shown.len() == count {
                self.places[from..self.at].clone_from_slice(&shown);
            }
        }
    }

    fn all(&mut self, tokens: &[Token]) -> bool {
        tokens.iter().all(|token| match token {
            Token::Letter(c, place) => {
                self.objects();
                let same = self.text.get(self.at).is_some_and(|t| t == c);
                if same {
                    self.places[self.at] = place.clone();
                    self.at += 1;
                }
                same
            }
            Token::Object(first, last) => {
                self.between.push(Place::Object(*first, *last));
                true
            }
            Token::Mark(e) => {
                self.between.push(Place::Mark(*e));
                true
            }
            Token::Field(first, last, held) => {
                let whole = self.way.checked_shr(self.fields).unwrap_or(0) & 1 == 1;
                self.fields += 1;
                if whole {
                    self.between.push(Place::Object(*first, *last));
                    return true;
                }
                self.all(held)
            }
        })
    }

    fn end(&mut self) -> bool {
        self.objects();
        self.at == self.text.len()
    }
}
