//! The chapters of a document: its own list of them (the outline), changed as a whole, and one made from the headings
//! that stand on its pages.

use crate::doc::{Doc, Page};
use crate::edit::change::pieces;
use crate::edit::layout::{Block, Layout, read as read_page};
use crate::indic;
use crate::letters::letters;
use crate::object::{Dict, Id, Obj};
use crate::pages::{explicit, goes_to};
use std::collections::{HashMap, HashSet};

/// Kept from a file; more is cut.
const MOST: usize = 20_000;
const DEEPEST: u32 = 32;

#[derive(Clone, Debug, PartialEq)]
pub struct Chapter {
    /// What the document has for it; none for a new one. An old one keeps all that is not changed here: its colour,
    /// what it does when it is pressed.
    pub own: Option<Id>,
    /// 0 is the top.
    pub depth: u32,
    pub title: String,
    /// The page, and how far from its top as it shows, when it goes to a place there.
    pub at: Option<(usize, Option<f64>)>,
}

/// The chapters in reading order.
#[must_use]
pub fn read(doc: &Doc) -> Vec<Chapter> {
    let all = doc.pages();
    let pages: HashMap<Id, usize> = all.iter().enumerate().map(|(i, p)| (p.id, i)).collect();
    let mut out = Vec::new();
    let mut seen = HashSet::new();
    // What is still to be read: a chapter and how deep it is, the next one last.
    let mut left: Vec<(Id, u32)> = doc.dict_at(&doc.root(), "Outlines").get("First").and_then(Obj::id).map(|id| (id, 0)).into_iter().collect();
    while let Some((id, depth)) = left.pop() {
        if !seen.insert(id) || out.len() == MOST {
            continue;
        }
        let Some(dict) = doc.get(id).dict().cloned() else { continue };
        left.extend(dict.get("Next").and_then(Obj::id).map(|id| (id, depth)));
        if depth < DEEPEST {
            left.extend(dict.get("First").and_then(Obj::id).map(|id| (id, depth + 1)));
        }
        let at = goes_to(doc, &dict).and_then(|page| pages.get(&page).copied()).map(|page| (page, from_top(doc, &dict, &all[page])));
        out.push(Chapter { own: Some(id), depth, title: doc.text_at(&dict, "Title").unwrap_or_default(), at });
    }
    out
}

/// How far down its page a chapter goes, when it says so.
pub(crate) fn from_top(doc: &Doc, dict: &Dict, page: &Page) -> Option<f64> {
    let place = match doc.at(dict, "Dest") {
        Obj::Null => doc.at(&doc.dict_at(dict, "A"), "D"),
        place => place,
    };
    let place = explicit(doc, &place)?;
    let place: Vec<Obj> = place.array()?.iter().map(|o| doc.resolve(o)).collect();
    let number = |i: usize| place.get(i).and_then(Obj::number);
    let (x, y) = match place.get(1)?.name()? {
        b"XYZ" => (number(2).unwrap_or(page.area[0]), number(3)?),
        b"FitH" | b"FitBH" => (page.area[0], number(2)?),
        b"FitR" => (number(2)?, number(5)?),
        _ => return None,
    };
    let (_, down) = page.to_shown(x, y);
    Some(down.clamp(0.0, page.size().1))
}

/// Gives the document these chapters in place of all it has. One that is not there any more goes, with what it alone
/// has. False when one names what is not in the document; then nothing changed.
pub fn write(doc: &mut Doc, chapters: &[Chapter]) -> bool {
    let pages = doc.pages();
    let before = read(doc);
    let old: HashMap<Id, &Chapter> = before.iter().filter_map(|c| Some((c.own?, c))).collect();
    let mut used = HashSet::new();
    let fits = chapters.iter().all(|c| c.at.is_none_or(|(p, _)| p < pages.len()) && c.own.is_none_or(|id| old.contains_key(&id) && used.insert(id)));
    if !fits || chapters.len() > MOST {
        return false;
    }
    let root = doc.root_id();
    let top = doc.root().get("Outlines").and_then(Obj::id);
    for id in old.keys().filter(|id| !used.contains(id)) {
        doc.free(*id);
    }
    if chapters.is_empty() {
        if let Some(top) = top {
            doc.free(top);
        }
        doc.change(root, |d| drop(d.remove("Outlines")));
        doc.commit(Vec::new());
        return true;
    }
    let top = top.unwrap_or_else(|| {
        let id = doc.add(Dict::new().with("Type", "Outlines"));
        doc.change(root, |d| d.set("Outlines", Obj::Ref(id)));
        id
    });
    let ids: Vec<Id> = chapters.iter().map(|c| c.own.unwrap_or_else(|| doc.add(Dict::new()))).collect();
    // Whose child each is: never more than one step deeper than the one before it.
    let mut parents: Vec<Option<usize>> = Vec::new();
    let mut open: Vec<usize> = Vec::new();
    for (i, c) in chapters.iter().enumerate() {
        open.truncate(c.depth.min(DEEPEST) as usize);
        parents.push(open.last().copied());
        open.push(i);
    }
    let mut kids: HashMap<Option<usize>, Vec<usize>> = HashMap::new();
    for (i, parent) in parents.iter().enumerate() {
        kids.entry(*parent).or_default().push(i);
    }
    // How many show under each when it is open: the last ones first, so that those below are counted.
    let shut = |doc: &Doc, id: Id| doc.get(id).dict().and_then(|d| d.get("Count")).and_then(Obj::int).is_some_and(|n| n < 0);
    // A long list starts with its first level only.
    let long = chapters.len() > 40;
    let mut shows = vec![0i64; chapters.len()];
    let mut closed = vec![false; chapters.len()];
    for i in (0..chapters.len()).rev() {
        closed[i] = chapters[i].own.map_or(long, |id| shut(doc, id));
        shows[i] = kids.get(&Some(i)).into_iter().flatten().map(|&k| 1 + if closed[k] { 0 } else { shows[k] }).sum();
    }
    for (i, c) in chapters.iter().enumerate() {
        let known = c.own.and_then(|id| old.get(&id)).copied();
        let family = &kids[&parents[i]];
        let near = family.iter().position(|&k| k == i).unwrap_or(0);
        let under = kids.get(&Some(i));
        let link = |k: Option<&usize>| k.map(|&k| Obj::Ref(ids[k]));
        let parts = [
            ("Parent", Some(Obj::Ref(parents[i].map_or(top, |p| ids[p])))),
            ("Prev", link(near.checked_sub(1).and_then(|n| family.get(n)))),
            ("Next", link(family.get(near + 1))),
            ("First", link(under.and_then(|k| k.first()))),
            ("Last", link(under.and_then(|k| k.last()))),
            ("Count", (shows[i] > 0).then(|| Obj::Int(if closed[i] { -shows[i] } else { shows[i] }))),
        ];
        let goes = (known.is_none_or(|k| k.at != c.at)).then(|| c.at.map(|at| place(&pages, at)));
        doc.change(ids[i], |d| {
            for (key, value) in parts {
                match value {
                    Some(value) => d.set(key, value),
                    None => drop(d.remove(key)),
                }
            }
            if known.is_none_or(|k| k.title != c.title) {
                d.set("Title", Obj::text(&c.title));
            }
            if let Some(to) = goes {
                d.remove("A");
                d.remove("SE");
                match to {
                    Some(to) => d.set("Dest", to),
                    None => drop(d.remove("Dest")),
                }
            }
        });
    }
    let first = &kids[&None];
    let count: i64 = first.iter().map(|&k| 1 + if closed[k] { 0 } else { shows[k] }).sum();
    let ends = (ids[first[0]], ids[first[first.len() - 1]]);
    doc.change(top, |d| {
        d.set("First", Obj::Ref(ends.0));
        d.set("Last", Obj::Ref(ends.1));
        d.set("Count", count);
    });
    doc.commit(Vec::new());
    true
}

/// The page with this place at the top of the window, as large as it was.
pub(crate) fn place(pages: &[Page], (page, down): (usize, Option<f64>)) -> Obj {
    let page = &pages[page];
    let (x, y) = page.to_page(0.0, down.unwrap_or(0.0));
    let round = |v: f64| Obj::Real((v * 100.0).round() / 100.0);
    Obj::Array(vec![Obj::Ref(page.id), "XYZ".into(), round(x), round(y), Obj::Null])
}

/// How the letters of a heading look: half points of size, bold, and all of it in capitals.
type Look = (i64, bool, bool);

struct Found {
    page: usize,
    /// From the top of the page to over its first line, and to under its last.
    down: f64,
    ends: f64,
    size: f64,
    look: Look,
    text: String,
    /// How deep its number says it is: 1 for "3.", 2 for "3.1".
    number: Option<u32>,
    /// On a cover, or a list of contents, before the text begins.
    front: bool,
}

/// Makes chapters from the headings on the pages: lines that are larger or bolder than the text, and no more of them than
/// a text has headings. The pages are looked at one by one, since a long document takes some seconds.
#[derive(Default)]
pub struct Headings {
    /// How many letters each size has, by half points and bold.
    sizes: HashMap<(i64, bool), usize>,
    all: Vec<Found>,
    /// Which pages have the same words at the same height: at the head of many pages they are no heading.
    again: HashMap<(String, i64), HashSet<usize>>,
    /// Lists of contents, and pages with hardly a word: covers, and what stands between parts.
    lists: HashSet<usize>,
    bare: HashSet<usize>,
}

impl Headings {
    /// Looks at the page of this number.
    pub fn look(&mut self, doc: &Doc, index: usize) {
        let pages = doc.pages();
        let Some(page) = pages.get(index) else { return };
        let layout = read_page(doc, page);
        let mut words = None;
        let (mut own, mut lines, mut numbers) = (0, 0, Vec::new());
        for block in &layout.blocks {
            for part in pieces(&layout, block) {
                *self.sizes.entry((half(part.look.size), part.look.bold)).or_default() += count(&part.text);
                own += count(&part.text);
            }
            lines += block.lines.len();
            numbers.extend(block.lines.iter().filter_map(|l| ends_in_page(&l.text())));
            if let Some(mut found) = one(&layout, block, page, index) {
                if found.text.chars().any(|c| ('\u{900}'..'\u{980}').contains(&c)) {
                    let words = words.get_or_insert_with(|| indic::words(doc, &letters(doc, page)));
                    let said = in_words(block, page, words);
                    found.text = if block.sign.contains(char::is_alphanumeric) { format!("{} {said}", block.sign.trim()) } else { said };
                }
                self.again.entry((plain(&found.text), rough(found.down))).or_default().insert(index);
                self.all.push(found);
            }
        }
        // A list of contents: many of its lines end in the number of a page, and the numbers go up.
        let up = numbers.windows(2).filter(|n| n[0] <= n[1]).count();
        if numbers.len() > 4 && numbers.len() * 4 > lines && (up + 1) * 5 >= numbers.len() * 4 {
            self.lists.insert(index);
        }
        if own < 300 {
            self.bare.insert(index);
        }
    }

    /// What was found on the pages looked at.
    #[must_use]
    pub fn chapters(self) -> Vec<Chapter> {
        let Self { sizes, mut all, again, lists, bare } = self;
        let Some((&(body, thick), _)) = sizes.iter().max_by_key(|(k, n)| (**n, -k.0)) else { return Vec::new() };
        let letters: usize = sizes.values().sum();
        all.retain(|f| {
            let (size, bold, capitals) = f.look;
            let stands_out = size * 100 >= body * 112 || (size * 100 >= body * 96 && ((bold && !thick) || (capitals && f.number.is_some())));
            let near = rough(f.down);
            let on: HashSet<usize> = (near - 1..=near + 1).filter_map(|n| again.get(&(plain(&f.text), n))).flatten().copied().collect();
            stands_out && on.len() < 3
        });
        // Of those pages only what is largest.
        let mut largest: HashMap<usize, (i64, usize)> = HashMap::new();
        for (i, f) in all.iter().enumerate().filter(|(_, f)| lists.contains(&f.page) || bare.contains(&f.page)) {
            let held = largest.entry(f.page).or_insert((f.look.0, i));
            if f.look.0 > held.0 {
                *held = (f.look.0, i);
            }
        }
        let mut i = 0;
        all.retain(|f| {
            i += 1;
            // Where a list of contents goes on over pages, its first has the title.
            let goes_on = lists.contains(&f.page) && f.page > 0 && lists.contains(&(f.page - 1));
            largest.get(&f.page).is_none_or(|(_, at)| *at == i - 1 && !goes_on)
        });
        // Before the text begins: each stands by itself.
        let begins = all.iter().position(|f| !largest.contains_key(&f.page)).unwrap_or(all.len());
        for (i, f) in all.iter_mut().enumerate() {
            f.front = i < begins || lists.contains(&f.page);
        }
        joined(&mut all);
        counted(&mut all);
        listed(&mut all);
        // A look that much of the text has, or that fills its pages, is not that of headings.
        let mut looks: HashMap<Look, (usize, usize, HashSet<usize>)> = HashMap::new();
        for f in &all {
            let held = looks.entry(f.look).or_default();
            held.0 += 1;
            held.1 += count(&f.text);
            held.2.insert(f.page);
        }
        looks.retain(|_, (many, long, on)| *many <= 6 * on.len() && *long * 5 <= letters);
        all.retain(|f| looks.contains_key(&f.look));
        levels(&all)
    }
}

/// The number of a page that a line ends in, or is.
fn ends_in_page(text: &str) -> Option<u32> {
    let text = text.trim_end();
    let digits: Vec<u32> = text.chars().rev().map_while(digit).collect();
    let before = text.chars().rev().nth(digits.len());
    let whole = before.is_none_or(|c| !matches!(c, ',' | '/' | '-' | '%' | '(' | '.') || (c == '.' && text.contains("..")));
    ((1..=4).contains(&digits.len()) && whole).then(|| digits.iter().rev().fold(0, |n, d| n * 10 + d))
}

fn digit(c: char) -> Option<u32> {
    match c {
        '०'..='९' => Some(c as u32 - '०' as u32),
        c => c.to_digit(10),
    }
}

/// The words of a block, those in Devanagari as they are read from what they draw: many files part them where a sign
/// stands, or tell a sign wrong.
fn in_words(block: &Block, page: &Page, words: &indic::Words) -> String {
    let mut out: Vec<String> = Vec::new();
    for line in &block.lines {
        // Each with where it starts and ends across the page.
        let mut row: Vec<(f64, f64, String, bool)> = line
            .words
            .iter()
            .map(|w| {
                let at = page.rect_to_shown(crate::edit::layout::page_box(block.turn, [w.x0(), line.y, w.x1(), line.y + 0.5 * line.size]));
                (at[0], at[2], w.text(), w.close)
            })
            .collect();
        let at = page.rect_to_shown(crate::edit::layout::page_box(block.turn, [line.x0, line.y, line.x1, line.y + 0.5 * line.size]));
        for word in &words.all {
            let area = word.syllables.iter().map(|(_, a)| *a).reduce(crate::edit::trace::joined);
            let Some(a) = area.filter(|a| a[1] < at[3] && a[3] > at[1] && a[0] < at[2] && a[2] > at[0]) else { continue };
            let middle = (at[1] + at[3]) / 2.0;
            if middle < a[1] || middle > a[3] {
                continue;
            }
            let text: String = word.syllables.iter().map(|(t, _)| t.as_str()).collect();
            let within = |w: &(f64, f64, String, bool)| (w.1.min(a[2]) - w.0.max(a[0])) > 0.5 * (w.1 - w.0).min(a[2] - a[0]);
            row.retain(|w| !within(w));
            row.push((a[0], a[2], text, !word.apart));
        }
        row.sort_by(|a, b| a.0.total_cmp(&b.0));
        let mut end = f64::MAX;
        for (from, to, text, close) in row {
            let close = close && from - end < 0.12 * line.size;
            end = to;
            match out.last_mut() {
                Some(last) if close => last.push_str(&text),
                _ => out.push(text),
            }
        }
    }
    out.join(" ")
}

fn count(text: &str) -> usize {
    text.chars().filter(|c| c.is_alphanumeric()).count()
}

/// Its letters alone, so that numbers that go on do not tell two apart.
fn plain(text: &str) -> String {
    text.chars().filter(|c| c.is_alphabetic()).flat_map(char::to_lowercase).collect()
}

#[allow(clippy::cast_possible_truncation)]
fn rough(down: f64) -> i64 {
    (down / 6.0).round() as i64
}

/// "Example 3", "Table 12", "Proof:": what a text counts by itself, or says again and again, is no chapter.
fn counted(all: &mut Vec<Found>) {
    let kind = |f: &Found| {
        let mut words = f.text.split(' ');
        let first = words.next().unwrap_or_default().to_lowercase();
        let numbered = words.next().is_some_and(|w| w.starts_with(char::is_numeric));
        if numbered && !counts(&first) && first.chars().any(char::is_alphabetic) { Some(first) } else { None }
    };
    let mut kinds: HashMap<String, usize> = HashMap::new();
    let mut same: HashMap<String, usize> = HashMap::new();
    for f in all.iter() {
        if let Some(k) = kind(f) {
            *kinds.entry(k).or_default() += 1;
        }
        *same.entry(plain(&f.text)).or_default() += 1;
    }
    all.retain(|f| kind(f).is_none_or(|k| kinds[&k] < 4) && (same[&plain(&f.text)] < 4 || only_counts(&f.text)));
}

/// A list of contents says the headings that come after it: those on its page are not they.
fn listed(all: &mut Vec<Found>) {
    let last: HashMap<String, usize> = all.iter().map(|f| (plain(&f.text), f.page)).collect();
    let later = |f: &Found| last[&plain(&f.text)] > f.page;
    let mut many: HashMap<usize, usize> = HashMap::new();
    for f in all.iter().filter(|f| later(f)) {
        *many.entry(f.page).or_default() += 1;
    }
    let keep: Vec<bool> = all.iter().map(|f| !later(f) || many[&f.page] < 3).collect();
    let mut keep = keep.into_iter();
    all.retain(|_| keep.next().unwrap_or(true));
}

#[allow(clippy::cast_possible_truncation)]
fn half(size: f64) -> i64 {
    (size * 2.0).round() as i64
}

/// The block as a heading, when it can be one.
fn one(layout: &Layout, block: &Block, page: &Page, index: usize) -> Option<Found> {
    if block.cell.is_some() || block.lines.len() > 3 {
        return None;
    }
    let line = block.lines.first()?;
    // Only what stands upright for the reader.
    let (a, b) = (block.place(line.x0, line.y), block.place(line.x1, line.y));
    let (a, b) = (page.to_shown(a.0, a.1), page.to_shown(b.0, b.1));
    if b.0 <= a.0 || (b.1 - a.1).abs() > 0.02 * (b.0 - a.0) {
        return None;
    }
    // With its number, which stands apart as that of a list.
    let sign = if block.sign.contains(char::is_alphanumeric) { block.sign.as_str() } else { "" };
    let text = format!("{sign} {}", block.text());
    let text = text.split_whitespace().collect::<Vec<_>>().join(" ");
    let letters = text.chars().filter(|c| c.is_alphabetic()).count();
    let long = text.chars().count();
    if letters < 2 || long > 160 || letters * 2 < text.chars().filter(|c| !c.is_whitespace()).count() {
        return None;
    }
    // A sentence, or a line of a list of contents.
    let end = text.chars().next_back()?;
    if (matches!(end, '.' | ',' | ';' | '।') && text.split(' ').count() > 3) || text.contains("....") || text.contains(". . .") || text.contains("……") {
        return None;
    }
    let parts = pieces(layout, block);
    let (mut size, mut bold) = (0.0f64, true);
    for part in parts.iter().filter(|p| p.text.chars().any(char::is_alphabetic)) {
        size = size.max(part.look.size);
        bold &= part.look.bold;
    }
    let capitals = !text.chars().any(char::is_lowercase) && text.chars().filter(|c| c.is_uppercase()).count() > 3;
    let area = page.rect_to_shown(block.area());
    Some(Found { page: index, down: area[1], ends: area[3], size, look: (half(size), bold, capitals), number: number(&text), text, front: false })
}

/// How deep the number before a heading says it is.
fn number(text: &str) -> Option<u32> {
    let first = text.split(' ').next()?;
    let plain = first.trim_end_matches(['.', ')', ':']);
    let parts: Vec<&str> = plain.split('.').collect();
    let counts = |p: &&str| !p.is_empty() && p.chars().count() <= 3 && p.chars().all(char::is_numeric);
    if parts.iter().all(counts) && first.chars().count() < text.chars().count() {
        return u32::try_from(parts.len()).ok();
    }
    None
}

/// What parts of a book are called, and what the chapters in them.
const PARTS: [&str; 9] = ["part", "volume", "book", "unit", "भाग", "खण्ड", "खंड", "एकाइ", "partie"];
const CHAPTERS: [&str; 15] = [
    "chapter", "lesson", "appendix", "annex", "schedule", "article", "अध्याय", "परिच्छेद", "अनुसूची", "अनुबंध", "परिशिष्ट", "पाठ", "chapitre", "annexe", "kapitel",
];

fn counts(word: &str) -> bool {
    PARTS.contains(&word) || CHAPTERS.contains(&word) || matches!(word, "section" | "दफा")
}

/// A part or a chapter by its first word.
fn called(text: &str, names: &[&str]) -> bool {
    let mut words = text.split([' ', '-', ':', '–']).filter(|w| !w.is_empty());
    words.next().is_some_and(|w| names.contains(&w.to_lowercase().as_str())) && words.next().is_some()
}

/// "Chapter 3" with nothing but its number.
fn only_counts(text: &str) -> bool {
    let mut words = text.split([' ', '-', ':', '–']).filter(|w| !w.is_empty());
    let kind = words.next().is_some_and(|w| counts(&w.to_lowercase()));
    kind && words.next().is_some_and(|w| w.chars().count() <= 8) && words.next().is_none()
}

/// A heading in two parts, "Chapter 3" over its name, is one.
fn joined(all: &mut Vec<Found>) {
    let mut out: Vec<Found> = Vec::new();
    for f in all.drain(..) {
        if let Some(last) = out.last_mut()
            && last.page == f.page
            && f.down >= last.ends - 0.5 * f.size
            && f.down - last.ends < 3.0 * f.size.max(last.size)
            && (only_counts(&last.text) || (last.look == f.look && f.number.is_none() && f.down - last.ends < 0.7 * f.size && last.text.chars().count() + f.text.chars().count() < 160))
        {
            let between = if only_counts(&last.text) { ": " } else { " " };
            last.text = format!("{}{between}{}", last.text.trim_end_matches([':', '-', ' ']), f.text);
            last.ends = f.ends;
            // It counts as the larger of the two.
            last.look = last.look.max(f.look);
            continue;
        }
        out.push(f);
    }
    *all = out;
}

/// How deep each one is: by what it is called or its number where it has one, by its look where not.
fn levels(all: &[Found]) -> Vec<Chapter> {
    let many = |names: &[&str]| all.iter().filter(|f| !f.front && called(&f.text, names)).count() > 1;
    let (parts, chapters) = (many(&PARTS), many(&CHAPTERS));
    // The level of what is named a chapter, and the look most of them have.
    let base = u32::from(parts && chapters);
    let named = parts || chapters;
    let is_part = |f: &Found| parts && called(&f.text, &PARTS);
    let is_chapter = |f: &Found| chapters && called(&f.text, &CHAPTERS);
    let mut theirs: HashMap<Look, usize> = HashMap::new();
    for f in all.iter().filter(|f| !f.front && (is_chapter(f) || (!chapters && is_part(f)))) {
        *theirs.entry(f.look).or_default() += 1;
    }
    let least = theirs.into_iter().max_by_key(|(look, n)| (*n, *look)).map(|(look, _)| look);
    let mut looks: Vec<Look> =
        all.iter().filter(|f| !f.front && !is_part(f) && !is_chapter(f)).map(|f| f.look).filter(|l| least.is_none_or(|least| *l < least)).collect();
    looks.sort_unstable_by(|a, b| b.cmp(a));
    looks.dedup();
    // The title of the whole on its first page is over nothing.
    if let Some(&top) = looks.first() {
        let mut with = all.iter().filter(|f| f.look == top);
        if let (Some(title), None) = (with.next(), with.next())
            && title.page == 0 && title.number.is_none() && all.len() > 3
        {
            looks.remove(0);
        }
    }
    // Two looks that are nearly one: a size apart by half a point, or capitals here and there.
    let mut rank: HashMap<Look, u32> = HashMap::new();
    let mut level = if named { base + 1 } else { 0 };
    let mut last: Option<Look> = None;
    for look in looks {
        if let Some(l) = last
            && (l.0 - look.0 > 1 || l.1 != look.1)
        {
            level += 1;
        }
        rank.insert(look, level);
        last = Some(look);
    }
    let mut out: Vec<Chapter> = Vec::new();
    for f in all {
        let by_look = rank.get(&f.look).copied();
        let depth = if f.front || is_part(f) {
            0
        } else if is_chapter(f) {
            base
        } else {
            match (f.number, by_look) {
                (Some(1), _) if named => base + 1,
                (Some(n), _) if named => base + n - 1,
                (Some(n), Some(by_look)) => n - 1 + if n == 1 { by_look.min(1) } else { 0 },
                (Some(n), None) => n - 1,
                (None, by_look) => by_look.unwrap_or(if named { base } else { 0 }),
            }
        };
        let most = out.last().map_or(0, |c| c.depth + 1);
        out.push(Chapter { own: None, depth: depth.min(3).min(most), title: f.text.clone(), at: Some((f.page, Some((f.down - 6.0).max(0.0)))) });
        if out.len() == MOST {
            break;
        }
    }
    out
}
