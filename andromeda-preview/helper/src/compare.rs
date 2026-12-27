//! Compare: where two versions of a document differ. The words of both are read as the pages show them and compared
//! whatever page or line they stand on; then each page is drawn as both have it, for all that is not words. In a process
//! of its own that holds the two, so the windows keep drawing.

use crate::copy::drawn;
use crate::decode::{letters, paint, push_rect, sealed};
use crate::edit::{len, read_all};
use crate::hide::over;
use crate::old::Old;
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, Msg, OP_COMPARE_LOOKED, OP_COMPARED, OP_SAVED};
use crate::select::{Area, Letters};
use crate::turn::Turn;
use andromeda_pdf::differ::{Kind, Piece, differ};
use andromeda_pdf::doc::Doc;
use rustix::fd::OwnedFd;
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::ops::Range;
use std::rc::Rc;

/// Past this the two do not fit in the sandbox's memory.
const MOST: u64 = 256 << 20;
const MOST_CHANGES: usize = 1 << 14;
/// Bytes of a change's words that are told.
const MOST_SAID: usize = 400;
/// Pixels per point of the drawings that are compared.
const SCALE: f64 = 1.5;
/// How far a word may be from where it was and still stand in the same place, in points.
const PLACE: f64 = 1.5;
/// The part of a page's height at the top and at the bottom where its number and the like stand.
const EDGE: f64 = 0.11;
/// Places on one page that look different; more of them are the whole page.
const MOST_LOOKS: usize = 60;

struct Word {
    said: String,
    page: usize,
    areas: Vec<Area>,
    /// How well a part begins with it: 2 after the end of a sentence, 1 at the start of a line.
    starts: u8,
}

/// One version.
pub struct Side {
    doc: poppler::Document,
    /// The words in reading order, page after page, without those of `edge`.
    words: Vec<Word>,
    /// What stands at the edge of many pages, once.
    edge: Vec<Word>,
    /// Where that is on every page: it is no change of the page.
    masks: Vec<Vec<Area>>,
    pictures: RefCell<HashMap<usize, Rc<Vec<Shot>>>>,
    rims: Rims,
}

/// The lines at the top or the bottom of a page, by what they say with every number as one sign: page and words.
type Rims = BTreeMap<(bool, String), Vec<(usize, Range<usize>)>>;

/// The same word on both sides, by its place in `words`.
type Pair = (usize, usize);

pub struct Comparing {
    old: Side,
    new: Side,
    pages: Vec<(Option<usize>, Option<usize>)>,
    same: Vec<Pair>,
}

/// A word as it is compared: how a letter is stored, joined and what kind of dash or quote it is doesn't count.
fn plain(word: &str) -> String {
    let folded = glib::normalize(word, glib::NormalizeMode::AllCompose);
    let mut out = String::with_capacity(folded.len());
    let all: Vec<char> = folded.chars().collect();
    for (i, &c) in all.iter().enumerate() {
        match c {
            '\u{ad}' | '\u{200b}'..='\u{200f}' | '\u{feff}' => {}
            '-' | '\u{2010}' | '\u{2011}' => {
                let joins = i > 0 && all[i - 1].is_alphabetic() && all.get(i + 1).is_none_or(|n| n.is_alphabetic());
                if !joins {
                    out.push('-');
                }
            }
            '\u{2012}'..='\u{2015}' | '\u{2212}' => out.push('-'),
            '\u{2018}' | '\u{2019}' | '\u{201a}' | '\u{2032}' | '`' => out.push('\''),
            '\u{201c}'..='\u{201f}' | '\u{2033}' | '«' | '»' => out.push('"'),
            '०'..='९' => out.extend(char::from_digit(u32::from(c) - u32::from('०'), 10)),
            c => out.push(c),
        }
    }
    out
}

/// Written without spaces: each letter is a word.
fn alone(c: char) -> bool {
    matches!(u32::from(c), 0x0e00..=0x0eff | 0x1000..=0x109f | 0x1780..=0x17ff | 0x3040..=0x30ff | 0x3400..=0x9fff | 0xf900..=0xfaff | 0x20000..=0x3ffff)
}

fn words(read: &Letters, page: usize, out: &mut Vec<Word>, lines: &mut Vec<(usize, Range<usize>)>) {
    let text = read.chars();
    let mut open = false; // the last word ends in a hyphen at the end of its line
    for row in read.rows() {
        let from = out.len();
        let mut at = row.start;
        while at < row.end {
            if text[at].is_whitespace() {
                at += 1;
                continue;
            }
            let end = if alone(text[at]) { at + 1 } else { (at..row.end).find(|&i| text[i].is_whitespace() || alone(text[i])).unwrap_or(row.end) };
            let said: String = text[at..end].iter().collect();
            let areas = read.tight(at..end);
            if open && said.starts_with(char::is_lowercase) && let Some(last) = out.last_mut() {
                last.said.push_str(&said);
                last.areas.extend(areas);
            } else if !areas.is_empty() {
                let ended = out.last().is_none_or(|w| w.said.ends_with(['.', '!', '?', ':', ';', '।', '。', '؟']));
                let starts = if ended { 2 } else { u8::from(at == row.start || out.len() == from) };
                out.push(Word { said, page, areas, starts });
            }
            open = false;
            at = end;
        }
        open = out.len() > from && out.last().is_some_and(|w| w.said.chars().count() > 2 && w.said.ends_with(['-', '\u{2010}', '\u{ad}']));
        if out.len() > from {
            lines.push((page, from..out.len()));
        }
    }
}

impl Side {
    fn open(fd: Option<OwnedFd>) -> Result<Self, u32> {
        let bytes = read_all(&std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?), MOST)?;
        let doc = drawn(&bytes, None)?;
        let engine = Doc::open(bytes, b"").ok();
        let mut old = Old::default();
        let (mut all, mut lines) = (Vec::new(), Vec::new());
        let count = usize::try_from(doc.n_pages()).map_err(|_| ERR_DECODE)?;
        // An old font is known only once enough of it was read, so what the first pages say is read again.
        for i in 0..count.min(8) {
            _ = doc.page(i32::try_from(i).map_err(|_| ERR_RANGE)?).and_then(|p| letters(&p, &mut old, Default::default));
        }
        let mut sizes = Vec::with_capacity(count);
        for i in 0..count {
            let page = doc.page(i32::try_from(i).map_err(|_| ERR_RANGE)?).ok_or(ERR_DECODE)?;
            sizes.push(page.size());
            if let Some((read, _)) = letters(&page, &mut old, || engine.as_ref().map(|e| crate::decode::words(e, u32::try_from(i).unwrap_or(u32::MAX))).unwrap_or_default()) {
                words(&read, i, &mut all, &mut lines);
            }
            if !page.annot_mapping().is_empty() && let Some(read) = engine.as_ref().and_then(|e| over(e, i)) {
                words(&read, i, &mut all, &mut Vec::new());
            }
        }
        let mut side = Self { doc, words: all, edge: Vec::new(), masks: vec![Vec::new(); count], pictures: RefCell::default(), rims: Rims::new() };
        side.find_rims(lines, &sizes);
        Ok(side)
    }

    /// Whether a page has words that can be read.
    fn speaks(&self, page: usize) -> bool {
        let from = self.words.partition_point(|w| w.page < page);
        !self.masks[page].is_empty() || self.words.get(from).is_some_and(|w| w.page == page)
    }

    fn page(&self, index: usize) -> Result<poppler::Page, u32> {
        self.doc.page(i32::try_from(index).map_err(|_| ERR_RANGE)?).ok_or(ERR_DECODE)
    }

    fn find_rims(&mut self, lines: Vec<(usize, Range<usize>)>, sizes: &[(f64, f64)]) {
        for line in lines {
            let ([x0, y0, x1, y1], last) = (self.words[line.1.start].areas[0], self.words[line.1.end - 1].areas[0]);
            let (w, h) = sizes[line.0];
            let at = if y1 - y0 <= (x1 - x0) * 1.5 {
                f64::midpoint(y0, y1) / h.max(1.0)
            } else {
                // On a page that was turned its top is at the right, and at the left when the lines go up.
                let across = f64::midpoint(x0, x1) / w.max(1.0);
                if last[1] < y0 { across } else { 1.0 - across }
            };
            if !(EDGE..=1.0 - EDGE).contains(&at) {
                let mut said = String::new();
                for c in self.words[line.1.clone()].iter().flat_map(|w| [plain(&w.said), " ".into()]).collect::<String>().chars() {
                    if !c.is_ascii_digit() {
                        said.push(c);
                    } else if !said.ends_with('#') {
                        said.push('#');
                    }
                }
                self.rims.entry((at < EDGE, said)).or_default().push(line);
            }
        }
    }

    /// Every number in these lines is the same on all pages or counts with them. The last row of a long table is no rim.
    fn counts(&self, held: &[(usize, Range<usize>)]) -> bool {
        let numbers = |line: &(usize, Range<usize>)| -> Vec<i64> {
            let said: String = self.words[line.1.clone()].iter().flat_map(|w| [plain(&w.said), " ".into()]).collect();
            said.split(|c: char| !c.is_ascii_digit()).filter(|n| !n.is_empty()).map(|n| n.parse().unwrap_or(-1)).collect()
        };
        let first = (held[0].0, numbers(&held[0]));
        held.iter().all(|line| {
            let here = numbers(line);
            let on = i64::try_from(line.0).unwrap_or(0) - i64::try_from(first.0).unwrap_or(0);
            here.len() == first.1.len() && (0..here.len()).all(|k| {
                let still = |l: &(usize, Range<usize>)| numbers(l).get(k) == first.1.get(k);
                here[k] == first.1[k] + on || held.iter().all(still)
            })
        })
    }

    /// Those that many pages have.
    fn common_rims(&self) -> impl Iterator<Item = (bool, String)> + '_ {
        self.rims.iter().filter(|(_, held)| {
            let pages: HashSet<usize> = held.iter().map(|l| l.0).collect();
            pages.len() >= 3 && pages.len() * 10 >= self.masks.len() * 3 && self.counts(held)
        }).map(|(key, _)| key.clone())
    }

    /// Lines at the edge of many pages are compared once. Without that a page more changes the number on each after it.
    fn take_edges(&mut self, common: &HashSet<(bool, String)>) {
        let mut gone = HashSet::new();
        let mut kept: Vec<(usize, usize)> = Vec::new(); // the first line of each and the words of it that never change
        for (_, held) in self.rims.iter().filter(|(key, _)| common.contains(key)) {
            for (page, range) in held {
                gone.extend(range.clone());
                let mask = &mut self.masks[*page];
                mask.extend(self.words[range.clone()].iter().flat_map(|w| w.areas.iter().copied()));
            }
            let first = &held[0].1;
            for k in 0..first.len() {
                let said = &self.words[first.start + k].said;
                // The number of all pages is no change of its own.
                if plain(said) == self.masks.len().to_string() {
                    continue;
                }
                if held.iter().all(|l| self.words[l.1.start + k].said == *said) {
                    kept.push((first.start, first.start + k));
                }
            }
        }
        let once: HashSet<usize> = kept.iter().map(|k| k.1).collect();
        let mut stay = Vec::with_capacity(self.words.len());
        for (i, word) in std::mem::take(&mut self.words).into_iter().enumerate() {
            if once.contains(&i) {
                self.edge.push(word);
            } else if !gone.contains(&i) {
                stay.push(word);
            }
        }
        self.words = stay;
    }
}

fn numbers<'a>(known: &mut HashMap<String, u32>, words: &'a [Word]) -> impl Iterator<Item = u32> + use<'a> {
    let out: Vec<u32> = words.iter().map(|w| {
        let next = u32::try_from(known.len()).unwrap_or(u32::MAX);
        *known.entry(plain(&w.said)).or_insert(next)
    }).collect();
    out.into_iter()
}

fn median(mut all: Vec<f64>) -> f64 {
    all.sort_unstable_by(f64::total_cmp);
    all.get(all.len() / 2).copied().unwrap_or(0.0)
}

fn join(a: Area, b: Area) -> Area {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

/// The boxes of some words, those beside each other in a line as one.
fn boxes(words: &[&Word]) -> Vec<(usize, Area)> {
    let mut out: Vec<(usize, Area)> = Vec::new();
    for word in words {
        for area in &word.areas {
            if let Some((page, last)) = out.last_mut() {
                let tall = (last[3] - last[1]).max(area[3] - area[1]);
                let level = (f64::midpoint(last[1], last[3]) - f64::midpoint(area[1], area[3])).abs() < 0.4 * tall;
                if *page == word.page && level && area[0] - last[2] < 1.2 * tall && last[0] - area[2] < 1.2 * tall {
                    *last = join(*last, *area);
                    continue;
                }
            }
            out.push((word.page, *area));
        }
    }
    out
}

/// Where nothing stands on one side: right behind the word before it, or before the first.
fn gap(words: &[Word], at: usize) -> Vec<(usize, Area)> {
    let behind = at.checked_sub(1).and_then(|i| words.get(i)).and_then(|w| Some((w.page, *w.areas.last()?))).map(|(p, a)| (p, [a[2] + 1.0, a[1], a[2] + 1.0, a[3]]));
    let ahead = || words.get(at).and_then(|w| Some((w.page, *w.areas.first()?))).map(|(p, a)| (p, [a[0] - 1.0, a[1], a[0] - 1.0, a[3]]));
    behind.or_else(ahead).into_iter().collect()
}

/// What is left of a change without the words at its ends that only have their spaces elsewhere: some fonts make a reader
/// see one inside a Nepali word.
fn without_spaces(old: &[Word], new: &[Word], piece: &Piece) -> Piece {
    let ends = |a: &mut Range<usize>, b: &mut Range<usize>, front: bool| {
        while a.start < a.end && b.start < b.end {
            let word = |words: &[Word], r: &Range<usize>, k: usize| plain(&words[if front { r.start + k } else { r.end - 1 - k }].said);
            let add = |to: &mut String, more: String| if front { to.push_str(&more) } else { to.insert_str(0, &more) };
            let (mut x, mut y) = (word(old, a, 0), word(new, b, 0));
            let (mut i, mut j) = (1, 1);
            while x != y && i + j < 12 {
                if x.len() < y.len() && i < a.len() {
                    add(&mut x, word(old, a, i));
                    i += 1;
                } else if y.len() < x.len() && j < b.len() {
                    add(&mut y, word(new, b, j));
                    j += 1;
                } else {
                    return;
                }
            }
            if x != y {
                return;
            }
            if front {
                (a.start, b.start) = (a.start + i, b.start + j);
            } else {
                (a.end, b.end) = (a.end - i, b.end - j);
            }
        }
    };
    let (mut a, mut b) = (piece.old.clone(), piece.new.clone());
    ends(&mut a, &mut b, true);
    ends(&mut a, &mut b, false);
    Piece { kind: piece.kind, old: a, new: b }
}

struct Change {
    kind: u32,
    sides: [(Vec<(usize, Area)>, String); 2],
}

fn told(words: &[&Word]) -> String {
    let mut out = words.iter().map(|w| w.said.as_str()).collect::<Vec<_>>().join(" ");
    if out.len() > MOST_SAID {
        out.truncate(out.floor_char_boundary(MOST_SAID));
        out.push('…');
    }
    out
}

const CHANGED: u32 = 0;
const MOVED: u32 = 1;

impl Comparing {
    fn new(mut old: Side, mut new: Side) -> Self {
        let common: HashSet<_> = old.common_rims().chain(new.common_rims()).collect();
        old.take_edges(&common);
        new.take_edges(&common);
        Self { old, new, pages: Vec::new(), same: Vec::new() }
    }

    /// Which page of the one is which of the other: by the words they share, and by their order where there are none.
    fn pair_pages(&mut self) {
        let (n, m) = (self.old.masks.len(), self.new.masks.len());
        let mut votes: BTreeMap<(usize, usize), usize> = BTreeMap::new();
        for &(a, b) in &self.same {
            *votes.entry((self.new.words[b].page, self.old.words[a].page)).or_default() += 1;
        }
        let mut best: Vec<(usize, usize, usize)> = votes.into_iter().map(|((b, a), v)| (v, a, b)).collect();
        best.sort_unstable_by(|x, y| y.cmp(x));
        let mut fixed: BTreeMap<usize, usize> = BTreeMap::new(); // new to old, both rising
        for (_, a, b) in best {
            let below = fixed.range(..b).next_back().is_none_or(|(_, &p)| p < a);
            let above = fixed.range(b + 1..).next().is_none_or(|(_, &p)| p > a);
            if below && above && !fixed.contains_key(&b) {
                fixed.insert(b, a);
            }
        }
        let (mut a, mut b) = (0, 0);
        for (&q, &p) in fixed.iter().chain([(&m, &n)]) {
            // Between two that are known, by their order; the rest has no other side.
            for k in 0..(p - a).max(q - b) {
                self.pages.push(((a + k < p).then_some(a + k), (b + k < q).then_some(b + k)));
            }
            if q < m {
                self.pages.push((Some(p), Some(q)));
            }
            (a, b) = (p + 1, q + 1);
        }
    }

    /// How far the words of a pair of pages moved, and whether nearly all of them stand where they stood.
    fn shift(&self, a: usize, b: usize) -> Option<([f64; 2], bool)> {
        let from = self.same.partition_point(|s| self.new.words[s.1].page < b);
        let both = self.same[from..].iter().take_while(|s| self.new.words[s.1].page == b).filter(|s| self.old.words[s.0].page == a);
        let by: Vec<[f64; 2]> = both.map(|s| {
            let (x, y) = (self.old.words[s.0].areas[0], self.new.words[s.1].areas[0]);
            [y[0] - x[0], y[1] - x[1]]
        }).collect();
        if by.is_empty() {
            return None;
        }
        let mid = [median(by.iter().map(|d| d[0]).collect()), median(by.iter().map(|d| d[1]).collect())];
        let still = by.iter().filter(|d| (d[0] - mid[0]).abs() < PLACE && (d[1] - mid[1]).abs() < PLACE).count();
        // Lines and pictures do not go along with words that moved further.
        let near = mid.iter().all(|d| d.abs() < 2.0 * PLACE);
        Some((mid, near && still * 10 >= by.len() * 8))
    }

    /// Compares the words.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    fn words(&mut self) -> Result<(Msg, Option<OwnedFd>), u32> {
        let mut known = HashMap::new();
        let old: Vec<u32> = numbers(&mut known, &self.old.words).collect();
        let new: Vec<u32> = numbers(&mut known, &self.new.words).collect();
        let begins = |words: &[Word]| -> Vec<u8> { words.iter().map(|w| w.starts).collect() };
        let mut pieces = differ(&old, &new, [&begins(&self.old.words), &begins(&self.new.words)]);
        for p in pieces.iter_mut().filter(|p| p.kind == Kind::Changed) {
            *p = without_spaces(&self.old.words, &self.new.words, p);
        }
        for p in pieces.iter().filter(|p| p.kind == Kind::Same) {
            self.same.extend(p.old.clone().zip(p.new.clone()));
        }
        self.pair_pages();

        // A page that came back from a scanner is a picture: how it looks is compared, not its words with none.
        let scanned: Vec<(usize, usize)> = self.pages.iter().filter_map(|p| Some((p.0?, p.1?))).filter(|&(a, b)| self.old.speaks(a) != self.new.speaks(b)).collect();
        // Words that stand where they stood and are only read in another order are the same.
        let to_new: HashMap<usize, (usize, [f64; 2])> = self.pages.iter().filter_map(|p| Some((p.0?, (p.1?, self.shift(p.0?, p.1?).map_or([0.0; 2], |s| s.0))))).collect();
        let loose = || pieces.iter().filter(|p| p.kind != Kind::Same);
        let mut places: HashMap<(u32, usize), Vec<usize>> = HashMap::new();
        for i in loose().flat_map(|p| p.new.clone()) {
            places.entry((new[i], self.new.words[i].page)).or_default().push(i);
        }
        let (mut left, mut right) = (HashSet::new(), HashSet::new());
        left.extend(loose().flat_map(|p| p.old.clone()).filter(|&i| scanned.iter().any(|p| p.0 == self.old.words[i].page)));
        right.extend(loose().flat_map(|p| p.new.clone()).filter(|&i| scanned.iter().any(|p| p.1 == self.new.words[i].page)));
        for i in loose().flat_map(|p| p.old.clone()) {
            let word = &self.old.words[i];
            let Some((page, by)) = to_new.get(&word.page) else { continue };
            let near = |&j: &usize| {
                let (x, y) = (word.areas[0], self.new.words[j].areas[0]);
                !right.contains(&j) && (y[0] - x[0] - by[0]).abs() < 2.0 * PLACE && (y[1] - x[1] - by[1]).abs() < 2.0 * PLACE
            };
            if let Some(j) = places.get(&(old[i], *page)).and_then(|all| all.iter().copied().find(near)) {
                left.insert(i);
                right.insert(j);
                self.same.push((i, j));
            }
        }

        let mut changes: Vec<Change> = Vec::new();
        let mut anchors: Vec<[f64; 4]> = Vec::new();
        for p in &pieces {
            if p.kind == Kind::Same {
                for (a, b) in p.old.clone().zip(p.new.clone()) {
                    let at = |w: &Word| [w.page as f64, w.areas[0][1]];
                    let ([pa, ya], [pb, yb]) = (at(&self.old.words[a]), at(&self.new.words[b]));
                    let further = |was: (f64, f64), now: (f64, f64)| now.0 > was.0 || (now.0 == was.0 && now.1 > was.1 + 8.0);
                    if anchors.last().is_none_or(|l| further((l[0], l[1]), (pa, ya)) && further((l[2], l[3]), (pb, yb))) {
                        anchors.push([pa, ya, pb, yb]);
                    }
                }
                continue;
            }
            let gone: Vec<&Word> = p.old.clone().filter(|i| !left.contains(i)).map(|i| &self.old.words[i]).collect();
            let come: Vec<&Word> = p.new.clone().filter(|i| !right.contains(i)).map(|i| &self.new.words[i]).collect();
            if gone.is_empty() && come.is_empty() {
                continue;
            }
            // Where a page is laid out as it was, the place where nothing stands is the same one.
            let across = |areas: &[(usize, Area)], to_new: bool| -> Option<Vec<(usize, Area)>> {
                let &(page, r) = areas.first()?;
                let pair = self.pages.iter().find(|q| if to_new { q.0 == Some(page) } else { q.1 == Some(page) })?;
                let (by, true) = self.shift(pair.0?, pair.1?)? else { return None };
                let [dx, dy] = if to_new { by } else { by.map(|d| -d) };
                Some(vec![(if to_new { pair.1? } else { pair.0? }, [r[0] + dx, r[1] + dy, r[0] + dx, r[3] + dy])])
            };
            changes.push(Change {
                kind: if p.kind == Kind::Moved { MOVED } else { CHANGED },
                sides: [
                    (if gone.is_empty() { across(&boxes(&come), false).unwrap_or_else(|| gap(&self.old.words, p.old.start)) } else { boxes(&gone) }, told(&gone)),
                    (if come.is_empty() { across(&boxes(&gone), true).unwrap_or_else(|| gap(&self.new.words, p.new.start)) } else { boxes(&come) }, told(&come)),
                ],
            });
        }
        let (a, b): (Vec<u32>, Vec<u32>) = (numbers(&mut known, &self.old.edge).collect(), numbers(&mut known, &self.new.edge).collect());
        let heard = |side: &Side| (0..side.masks.len()).any(|p| side.speaks(p));
        let both = heard(&self.old) && heard(&self.new);
        for p in differ(&a, &b, [&[], &[]]).iter().filter(|p| both && p.kind == Kind::Changed) {
            let gone: Vec<&Word> = self.old.edge[p.old.clone()].iter().collect();
            let come: Vec<&Word> = self.new.edge[p.new.clone()].iter().collect();
            changes.push(Change { kind: CHANGED, sides: [
                (if gone.is_empty() { gap(&self.old.edge, p.old.start) } else { boxes(&gone) }, told(&gone)),
                (if come.is_empty() { gap(&self.new.edge, p.new.start) } else { boxes(&come) }, told(&come)),
            ] });
        }
        changes.truncate(MOST_CHANGES);
        self.same.sort_unstable_by_key(|s| s.1);

        let mut out = Vec::new();
        let put = |out: &mut Vec<u8>, v: u32| out.extend_from_slice(&v.to_le_bytes());
        #[allow(clippy::cast_possible_truncation)]
        for change in &changes {
            put(&mut out, change.kind);
            for (areas, said) in &change.sides {
                put(&mut out, u32::try_from(areas.len()).unwrap_or(0));
                put(&mut out, len(said));
                for (page, [x0, y0, x1, y1]) in areas {
                    put(&mut out, *page as u32);
                    push_rect(&mut out, *x0, *y0, *x1, *y1);
                }
                out.extend_from_slice(said.as_bytes());
            }
        }
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        for [pa, ya, pb, yb] in &anchors {
            for (page, y) in [(pa, ya), (pb, yb)] {
                put(&mut out, *page as u32);
                out.extend_from_slice(&(*y as f32).to_le_bytes());
            }
        }
        for (a, b) in &self.pages {
            for page in [a, b] {
                put(&mut out, page.and_then(|p| u32::try_from(p).ok()).unwrap_or(u32::MAX));
            }
        }
        let count = |n: usize| u32::try_from(n).unwrap_or(0);
        let msg = Msg::new(OP_COMPARED, count(changes.len()), count(anchors.len()), count(self.pages.len()), 0);
        Ok((msg, if out.is_empty() { None } else { Some(sealed("preview-compare", &out)?) }))
    }

    /// Takes in one version: the older first.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without a file, `ERR_DECODE` for one that cannot be read.
    pub fn open(held: &mut Option<Opening>, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let side = Side::open(fd)?;
        *held = Some(match held.take() {
            Some(Opening::Old(old)) => Opening::Both(Box::new(Self::new(*old, side))),
            _ => Opening::Old(Box::new(side)),
        });
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// # Errors
    /// `ERR_RANGE` for a pair of pages that is not there, `ERR_DECODE` for a page that cannot be drawn.
    pub fn reply(&mut self, looks: Option<u32>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let Some(index) = looks else { return self.words() };
        let found = self.look(index as usize)?;
        let mut out = Vec::new();
        for sides in &found {
            for [x0, y0, x1, y1] in sides {
                push_rect(&mut out, *x0, *y0, *x1, *y1);
            }
        }
        let count = u32::try_from(found.len()).unwrap_or(0);
        Ok((Msg::new(OP_COMPARE_LOOKED, index, count, 0, 0), if found.is_empty() { None } else { Some(sealed("preview-looks", &out)?) }))
    }
}

/// Before the second version came, and after.
pub enum Opening {
    Old(Box<Side>),
    Both(Box<Comparing>),
}

/// A page in pixels at `SCALE`, blue, green, red and one unused a pixel.
struct Drawing {
    w: usize,
    h: usize,
    data: Vec<u8>,
}

impl Drawing {
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    fn of(page: &poppler::Page, scale: f64) -> Result<Self, u32> {
        let (pw, ph) = page.size();
        if pw.max(ph) > 2400.0 {
            return Err(ERR_RANGE); // a poster: its words are compared
        }
        let (w, h) = ((pw * scale).ceil().max(1.0) as u32, (ph * scale).ceil().max(1.0) as u32);
        let mut surface = paint(page, Turn::default(), scale, 0, 0, w, h)?;
        let stride = usize::try_from(surface.stride()).map_err(|_| ERR_DECODE)?;
        let (w, h) = (w as usize, h as usize);
        let held = surface.data().map_err(|_| ERR_DECODE)?;
        let mut data = Vec::with_capacity(w * h * 4);
        for row in held.chunks_exact(stride).take(h) {
            data.extend_from_slice(&row[..w * 4]);
        }
        Ok(Self { w, h, data })
    }

    fn at(&self, x: isize, y: isize) -> [u8; 3] {
        let (Ok(x), Ok(y)) = (usize::try_from(x), usize::try_from(y)) else { return [255; 3] };
        if x >= self.w || y >= self.h {
            return [255; 3];
        }
        let i = (y * self.w + x) * 4;
        [self.data[i], self.data[i + 1], self.data[i + 2]]
    }

    /// How far a colour is from all that this has within a pixel of a place.
    fn far(&self, x: isize, y: isize, c: [u8; 3]) -> u8 {
        let (mut low, mut high) = ([255_u8; 3], [0_u8; 3]);
        for dy in -1..=1 {
            for dx in -1..=1 {
                let p = self.at(x + dx, y + dy);
                for k in 0..3 {
                    low[k] = low[k].min(p[k]);
                    high[k] = high[k].max(p[k]);
                }
            }
        }
        (0..3).map(|k| low[k].saturating_sub(c[k]).max(c[k].saturating_sub(high[k]))).max().unwrap_or(0)
    }

    /// In grey, a byte a pixel.
    fn grey(&self) -> Grey {
        let shade = |p: &[u8; 4]| u8::try_from((u32::from(p[0]) * 11 + u32::from(p[1]) * 59 + u32::from(p[2]) * 30) / 100).unwrap_or(255);
        Grey { w: self.w, h: self.h, data: self.data.as_chunks::<4>().0.iter().map(shade).collect() }
    }

    /// How dark each row and each column is.
    fn sums(&self) -> [Vec<f64>; 2] {
        let mut out = [vec![0.0; self.h], vec![0.0; self.w]];
        for y in 0..self.h {
            for x in 0..self.w {
                let dark = f64::from(255 - self.data[(y * self.w + x) * 4 + 1]);
                out[0][y] += dark;
                out[1][x] += dark;
            }
        }
        out
    }

    /// A small grey picture of a part.
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    fn small(&self, area: Area) -> Vec<u8> {
        let [x0, y0, x1, y1] = area.map(|v| v * SCALE);
        let mut out = Vec::with_capacity(256);
        for j in 0..16 {
            for i in 0..16 {
                let (mut sum, mut n) = (0_u32, 0_u32);
                let from = |a: f64, b: f64, k: i32| (a + (b - a) * f64::from(k) / 16.0) as isize;
                for y in (from(y0, y1, j)..from(y0, y1, j + 1).max(from(y0, y1, j) + 1)).step_by(2) {
                    for x in (from(x0, x1, i)..from(x0, x1, i + 1).max(from(x0, x1, i) + 1)).step_by(2) {
                        sum += self.at(x, y).iter().map(|&c| u32::from(c)).sum::<u32>();
                        n += 3;
                    }
                }
                out.push(u8::try_from(sum / n.max(1)).unwrap_or(255));
            }
        }
        out
    }
}

/// How far the second of two rows of numbers is behind the first, at most `most`.
#[allow(clippy::cast_precision_loss)]
fn behind(a: &[f64], b: &[f64], most: isize) -> isize {
    let cost = |by: isize| {
        let from = by.max(0).cast_unsigned();
        let both = a.iter().zip(from..).filter_map(|(_, j)| {
            let i = usize::try_from(j.cast_signed() - by).ok()?;
            Some((a.get(i)? - b.get(j)?).abs())
        });
        let (sum, n) = both.fold((0.0, 0_usize), |(s, n), d| (s + d, n + 1));
        sum / n.max(1) as f64
    };
    let still = cost(0);
    let best = (-most..=most).map(|by| (cost(by), by.abs(), by)).min_by(|x, y| x.0.total_cmp(&y.0).then(x.1.cmp(&y.1)));
    best.filter(|(c, _, _)| *c < 0.9 * still).map_or(0, |(_, _, by)| by)
}

/// Where a pixel of the newer page is on the older one: moved, and for scans also a little turned and stretched.
#[derive(Clone, Copy)]
struct Way([[f64; 3]; 2]);

#[allow(clippy::cast_possible_truncation, clippy::cast_precision_loss)]
impl Way {
    fn moved(by: [f64; 2]) -> Self {
        Self([[-by[0], 1.0, 0.0], [-by[1], 0.0, 1.0]])
    }

    fn at(&self, x: f64, y: f64) -> [f64; 2] {
        self.0.map(|[c, i, j]| c + i * x + j * y)
    }

    fn pixel(&self, x: usize, y: usize) -> (isize, isize) {
        let [x, y] = self.at(x as f64, y as f64);
        (x.round() as isize, y.round() as isize)
    }

    /// The other way round.
    fn back(&self) -> Self {
        let [[cx, a, b], [cy, c, d]] = self.0;
        let whole = a * d - b * c;
        let (a, b, c, d) = (d / whole, -b / whole, -c / whole, a / whole);
        Self([[-(a * cx + b * cy), a, b], [-(c * cx + d * cy), c, d]])
    }

    /// How the paper lay when it was scanned again. When hardly anything fits, it lay more than a little crooked.
    fn found(before: &Drawing, now: &Drawing, by: [isize; 2]) -> Self {
        const FITS: f64 = 0.6;
        let start = |degrees: f64| {
            let (sin, cos) = degrees.to_radians().sin_cos();
            let (cx, cy) = (now.w as f64 / 2.0, now.h as f64 / 2.0);
            Self([[cx - cos * cx + sin * cy - by[0] as f64, cos, -sin], [cy - sin * cx - cos * cy - by[1] as f64, sin, cos]])
        };
        let mut best = Self::settled(before, now, start(0.0));
        for degrees in [1.0, -1.0, 2.0, -2.0, 3.0, -3.0, 4.0, -4.0] {
            if best.1 >= FITS {
                break;
            }
            let next = Self::settled(before, now, start(degrees));
            if next.1 > best.1 {
                best = next;
            }
        }
        best.0
    }

    /// From near the right place to it: squares all over the page say where they went, most of them right. With the
    /// share of them that agree in the end.
    fn settled(before: &Drawing, now: &Drawing, mut way: Self) -> (Self, f64) {
        const BLOCK: usize = 48;
        const REACH: isize = 7;
        let places = |[left, top]: [usize; 2]| (top..top + BLOCK).step_by(3).flat_map(move |y| (left..left + BLOCK).step_by(3).map(move |x| (x, y)));
        let grey = |x: usize, y: usize| i32::from(now.data[(y * now.w + x) * 4 + 1]);
        // Squares with something in them to hold on to; close together when little is on the page.
        let squares = |step: usize, least: usize| -> Vec<[usize; 2]> {
            let all = (0..now.h.saturating_sub(BLOCK)).step_by(step).flat_map(|top| (0..now.w.saturating_sub(BLOCK)).step_by(step).map(move |left| [left, top]));
            all.filter(|at| (least..180).contains(&places(*at).filter(|&(x, y)| grey(x, y) < 140).count())).collect()
        };
        let mut held = squares(BLOCK + 16, 12);
        if held.len() < 24 {
            held = squares(BLOCK / 3, 6);
        }
        if held.len() < 3 {
            return (way, 1.0);
        }
        let mut share = 0.0;
        for _ in 0..3 {
            let mut votes: Vec<[f64; 4]> = Vec::new();
            for &[left, top] in &held {
                    let (cx, cy) = way.pixel(left + BLOCK / 2, top + BLOCK / 2);
                    let here: Vec<(i32, isize, isize)> = places([left, top]).map(|(x, y)| { let (ox, oy) = way.pixel(x, y); (grey(x, y), ox, oy) }).collect();
                    let cost = |dx: isize, dy: isize| -> i32 { here.iter().map(|(g, x, y)| (g - i32::from(before.at(x + dx, y + dy)[1])).abs()).sum() };
                    let best = (-REACH..=REACH).flat_map(|dy| (-REACH..=REACH).map(move |dx| (dx, dy))).map(|(dx, dy)| (cost(dx, dy), dx * dx + dy * dy, dx, dy)).min();
                    if let Some((_, _, dx, dy)) = best {
                        votes.push([(left + BLOCK / 2) as f64, (top + BLOCK / 2) as f64, (cx + dx) as f64, (cy + dy) as f64]);
                    }
            }
            let all = votes.clone();
            // Those that went another way than most are left out, then the rest say it again.
            for _ in 0..4 {
                let Some(fitted) = Self::fit(&votes) else { return (way, 0.0) };
                way = fitted;
                let off = |v: &[f64; 4]| { let [x, y] = fitted.at(v[0], v[1]); (x - v[2]).abs().max((y - v[3]).abs()) };
                let most = (2.5 * median(votes.iter().map(off).collect())).max(0.8);
                votes.retain(|v| off(v) <= most);
                if votes.len() < 6 {
                    break;
                }
            }
            let fits = |v: &&[f64; 4]| { let [x, y] = way.at(v[0], v[1]); (x - v[2]).abs().max((y - v[3]).abs()) < 1.2 };
            share = all.iter().filter(fits).count() as f64 / all.len() as f64;
        }
        (way, share)
    }

    /// Least squares.
    fn fit(votes: &[[f64; 4]]) -> Option<Self> {
        let mut m = [[0.0; 3]; 3];
        let mut r = [[0.0; 3]; 2];
        for v in votes {
            let row = [1.0, v[0], v[1]];
            for i in 0..3 {
                for j in 0..3 {
                    m[i][j] += row[i] * row[j];
                }
                r[0][i] += row[i] * v[2];
                r[1][i] += row[i] * v[3];
            }
        }
        let det = |m: &[[f64; 3]; 3]| {
            m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])
        };
        let whole = det(&m);
        if whole.abs() < 1.0 {
            return None;
        }
        let solve = |r: &[f64; 3]| [0, 1, 2].map(|k| {
            let mut with = m;
            for i in 0..3 {
                with[i][k] = r[i];
            }
            det(&with) / whole
        });
        let way = Self([solve(&r[0]), solve(&r[1])]);
        let turned = way.0[0][2].abs().max(way.0[1][1].abs()).max((way.0[0][1] - 1.0).abs()).max((way.0[1][2] - 1.0).abs());
        (turned < 0.08).then_some(way)
    }
}

/// Side of the squares that differences are gathered in, in pixels.
const TILE: usize = 6;

impl Comparing {
    /// The parts of a pair of pages that look different and are not words that changed: the box on each side.
    fn look(&self, index: usize) -> Result<Vec<[Area; 2]>, u32> {
        let &(a, b) = self.pages.get(index).ok_or(ERR_RANGE)?;
        let (Some(a), Some(b)) = (a, b) else { return Ok(self.pictures(index)) };
        let (left, right) = (self.old.page(a)?, self.new.page(b)?);
        let (Ok(before), Ok(now)) = (Drawing::of(&left, SCALE), Drawing::of(&right, SCALE)) else { return Ok(Vec::new()) };
        // A page that was turned looks different all over, once.
        let whole = |page: &poppler::Page| {
            let (w, h) = page.size();
            [0.0, 0.0, w, h]
        };
        let (was, is) = (whole(&left), whole(&right));
        if (was[2] - was[3]).abs() > 1.0 && (was[2] - is[3]).abs() < 1.0 && (was[3] - is[2]).abs() < 1.0 {
            return Ok(vec![[was, is]]);
        }
        let silent = !self.old.speaks(a) || !self.new.speaks(b);
        #[allow(clippy::cast_possible_truncation, clippy::cast_precision_loss)]
        let (by, still) = match self.shift(a, b) {
            Some((by, still)) => ([(by[0] * SCALE).round() as isize, (by[1] * SCALE).round() as isize], still),
            None => {
                // Scans never lie quite the same.
                let ([ra, ca], [rb, cb]) = (before.sums(), now.sums());
                ([behind(&ca, &cb, 24), behind(&ra, &rb, 24)], silent)
            }
        };
        if !still {
            return Ok(self.pictures(index));
        }
        if silent {
            let close = |page: &poppler::Page| Drawing::of(page, FINE).map(|d| d.grey());
            // The page as it was printed is the one to measure by.
            if self.new.speaks(b) {
                let found = scans(&close(&right)?, &close(&left)?, &Way::found(&now, &before, by.map(|v| -v)));
                return Ok(found.into_iter().map(|[x, y]| [y, x]).collect());
            }
            return Ok(scans(&close(&left)?, &close(&right)?, &Way::found(&before, &now, by)));
        }
        Ok(self.differences((a, b), by, &before, &now))
    }

    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
    fn differences(&self, (a, b): (usize, usize), by: [isize; 2], before: &Drawing, now: &Drawing) -> Vec<[Area; 2]> {
        let (w, h) = (now.w, now.h);
        const MOST: u8 = 40;
        let mut off = vec![false; w * h];
        for y in 0..h {
            for x in 0..w {
                let (x1, y1) = (x.cast_signed(), y.cast_signed());
                let (x0, y0) = (x1 - by[0], y1 - by[1]);
                let (n, o) = (now.at(x1, y1), before.at(x0, y0));
                off[y * w + x] = n != o && (before.far(x0, y0, n) > MOST || now.far(x1, y1, o) > MOST);
            }
        }
        let pixels = |area: &Area, by: [isize; 2]| -> [usize; 4] {
            let edge = |v: f64, grow: f64, by: isize, most: usize| ((v * SCALE + grow).round() as isize + by).clamp(0, most.cast_signed()).cast_unsigned();
            [edge(area[0], -3.0, by[0], w), edge(area[1], -3.0, by[1], h), edge(area[2], 3.0, by[0], w), edge(area[3], 3.0, by[1], h)]
        };
        let clear = |off: &mut Vec<bool>, [x0, y0, x1, y1]: [usize; 4]| {
            for y in y0..y1.max(y0) {
                off[y * w + x0..y * w + x1.max(x0)].fill(false);
            }
        };
        let same: HashMap<usize, usize> = self.same.iter().map(|s| (s.1, s.0)).collect();
        let stays: HashSet<usize> = self.same.iter().map(|s| s.0).collect();
        // Words that changed or moved are told already; so is what stands at the edge.
        let mut quiet: Vec<[usize; 4]> = Vec::new();
        for (i, word) in self.new.words.iter().enumerate().filter(|(_, w)| w.page == b) {
            let was = same.get(&i).map(|&j| &self.old.words[j]).filter(|o| o.page == a);
            let still = was.is_some_and(|o| {
                let (x, y) = (o.areas[0], word.areas[0]);
                ((y[0] - x[0]) * SCALE - by[0] as f64).abs() < 2.0 && ((y[1] - x[1]) * SCALE - by[1] as f64).abs() < 2.0
            });
            let here: Vec<[usize; 4]> = word.areas.iter().map(|r| pixels(r, [0; 2])).collect();
            if still {
                quiet.extend(here);
            } else {
                here.into_iter().for_each(|r| clear(&mut off, r));
                was.into_iter().flat_map(|o| &o.areas).for_each(|r| clear(&mut off, pixels(r, by)));
            }
        }
        for (_, word) in self.old.words.iter().enumerate().filter(|(i, w)| w.page == a && !stays.contains(i)) {
            word.areas.iter().for_each(|r| clear(&mut off, pixels(r, by)));
        }
        self.new.masks[b].iter().for_each(|r| clear(&mut off, pixels(r, [0; 2])));
        self.old.masks[a].iter().for_each(|r| clear(&mut off, pixels(r, by)));
        // Many words that only look different are another font for all: that is no change of what the page says.
        let restyled = |&[x0, y0, x1, y1]: &[usize; 4]| {
            let many = (y0..y1).map(|y| off[y * w + x0..y * w + x1.max(x0)].iter().filter(|d| **d).count()).sum::<usize>();
            many * 25 > (x1 - x0) * (y1 - y0)
        };
        if quiet.iter().filter(|r| restyled(r)).count() * 5 > quiet.len() {
            quiet.into_iter().for_each(|r| clear(&mut off, r));
        }

        gathered(&off, (w, h), SCALE, 9, &Way::moved(by.map(|v| v as f64)))
    }

    /// The pictures of a page, each with a small one of its own.
    #[allow(unsafe_code)]
    fn pictures_of(side: &Side, index: usize) -> Rc<Vec<Shot>> {
        use glib::translate::ToGlibPtr;
        if let Some(known) = side.pictures.borrow().get(&index) {
            return known.clone();
        }
        let all = || -> Result<Vec<Shot>, u32> {
            let page = side.page(index)?;
            let mappings = page.image_mapping();
            if mappings.is_empty() {
                return Ok(Vec::new());
            }
            let drawing = Drawing::of(&page, SCALE)?;
            Ok(mappings.iter().take(64).filter_map(|mapping| {
                let raw: *const poppler::ffi::PopplerImageMapping = mapping.to_glib_none().0;
                // SAFETY: `mapping` owns a valid PopplerImageMapping.
                let r = unsafe { (*raw).area };
                let area = [r.x1.min(r.x2), r.y1.min(r.y2), r.x1.max(r.x2), r.y1.max(r.y2)];
                (area[2] - area[0] > 12.0 && area[3] - area[1] > 12.0).then(|| Shot { area, small: drawing.small(area) })
            }).collect())
        };
        let found = Rc::new(all().unwrap_or_default());
        side.pictures.borrow_mut().insert(index, found.clone());
        found
    }

    /// Where the text runs differently, only the pictures are compared: one that the other version has nowhere near. One
    /// about as large that is also only on its side is what it was.
    fn pictures(&self, index: usize) -> Vec<[Area; 2]> {
        let near = |new: bool, page: Option<usize>| -> Vec<(usize, Rc<Vec<Shot>>)> {
            let side = if new { &self.new } else { &self.old };
            let of = |k: usize| self.pages.get(k).and_then(|p| if new { p.1 } else { p.0 });
            let around = (index.saturating_sub(3)..=index + 3).filter_map(of);
            let mut out: Vec<_> = around.map(|p| (p, Self::pictures_of(side, p))).collect();
            out.sort_by_key(|(p, _)| Some(*p) != page);
            out
        };
        let (a, b) = self.pages[index];
        let (old, new) = (near(false, a), near(true, b));
        let alone = |shot: &Shot, others: &[(usize, Rc<Vec<Shot>>)]| !others.iter().any(|(_, all)| all.iter().any(|o| shot.like(o)));
        let only = |page: Option<usize>, own: &[(usize, Rc<Vec<Shot>>)], others: &[(usize, Rc<Vec<Shot>>)]| -> Vec<Area> {
            own.iter().filter(|(p, _)| Some(*p) == page).flat_map(|(_, all)| all.iter()).filter(|s| alone(s, others)).map(|s| s.area).collect()
        };
        let mut gone = only(a, &old, &new);
        let nowhere = [0.0; 4];
        let mut out: Vec<[Area; 2]> = Vec::new();
        for area in only(b, &new, &old) {
            let size = |r: &Area| [r[2] - r[0], r[3] - r[1]];
            let was = gone.iter().position(|o| {
                let ([w, h], [ow, oh]) = (size(&area), size(o));
                (w - ow).abs() < 0.15 * w && (h - oh).abs() < 0.15 * h
            });
            out.push([was.map_or(nowhere, |i| gone.remove(i)), area]);
        }
        out.extend(gone.into_iter().map(|area| [area, nowhere]));
        out
    }
}

/// A picture on a page, and what it looks like in 16 x 16.
struct Shot {
    area: Area,
    small: Vec<u8>,
}

impl Shot {
    fn like(&self, other: &Self) -> bool {
        let far = |a: &[u8], b: &[u8]| a.iter().zip(b).map(|(x, y)| u32::from(x.abs_diff(*y))).sum::<u32>();
        far(&self.small, &other.small) < 256 * 6 && self.small.iter().zip(&other.small).all(|(x, y)| x.abs_diff(*y) < 70)
    }
}

/// A page in grey.
struct Grey {
    w: usize,
    h: usize,
    data: Vec<u8>,
}

impl Grey {
    fn at(&self, x: isize, y: isize) -> u8 {
        match (usize::try_from(x), usize::try_from(y)) {
            (Ok(x), Ok(y)) if x < self.w && y < self.h => self.data[y * self.w + x],
            _ => 255,
        }
    }

    /// Between the pixels.
    #[allow(clippy::cast_possible_truncation)]
    fn between(&self, x: f64, y: f64) -> f64 {
        let (left, top) = (x.floor(), y.floor());
        let (fx, fy) = (x - left, y - top);
        let v = |dx: isize, dy: isize| f64::from(self.at(left as isize + dx, top as isize + dy));
        (v(0, 0) * (1.0 - fx) + v(1, 0) * fx) * (1.0 - fy) + (v(0, 1) * (1.0 - fx) + v(1, 1) * fx) * fy
    }

    /// As blurred as a scanner makes it, so that a sharp page and a scan of it look alike.
    fn soft(&self) -> Self {
        let mut data = self.data.clone();
        for y in 1..self.h.saturating_sub(1) {
            for x in 1..self.w.saturating_sub(1) {
                let row = |y: usize| self.data[y * self.w + x - 1..=y * self.w + x + 1].iter().map(|v| u32::from(*v)).sum::<u32>();
                data[y * self.w + x] = u8::try_from((row(y - 1) + row(y) + row(y + 1)) / 9).unwrap_or(255);
            }
        }
        Self { w: self.w, h: self.h, data }
    }

    /// What stands on the page: the box of every letter, and squares of what is larger, which are told apart. In pixels.
    fn shapes(&self) -> Vec<([usize; 4], bool)> {
        const INK: u8 = 170;
        const SQUARE: usize = 24;
        let mut seen: Vec<bool> = self.data.iter().map(|v| *v > INK).collect();
        let mut out = Vec::new();
        let mut squares = HashSet::new();
        for first in 0..seen.len() {
            if std::mem::replace(&mut seen[first], true) {
                continue;
            }
            let (mut waiting, mut held, mut all) = (vec![first], [usize::MAX, usize::MAX, 0, 0], Vec::new());
            while let Some(i) = waiting.pop() {
                let (x, y) = (i % self.w, i / self.w);
                held = [held[0].min(x), held[1].min(y), held[2].max(x + 1), held[3].max(y + 1)];
                all.push(i);
                for j in y.saturating_sub(1)..(y + 2).min(self.h) {
                    for k in x.saturating_sub(1)..(x + 2).min(self.w) {
                        if !std::mem::replace(&mut seen[j * self.w + k], true) {
                            waiting.push(j * self.w + k);
                        }
                    }
                }
            }
            let (w, h) = (held[2] - held[0], held[3] - held[1]);
            let shadow = held[0] == 0 || held[1] == 0 || held[2] == self.w || held[3] == self.h;
            if w.max(h) < 5 || shadow {
                continue; // dust, and the edge of the glass
            }
            if w.max(h) <= SQUARE * 3 / 2 {
                out.push((held, false));
            } else {
                squares.extend(all.into_iter().map(|i| (i % self.w / SQUARE, i / self.w / SQUARE)));
            }
        }
        out.extend(squares.into_iter().map(|(x, y)| ([x * SQUARE, y * SQUARE, ((x + 1) * SQUARE).min(self.w), ((y + 1) * SQUARE).min(self.h)], true)));
        out
    }
}

/// Pixels per point of scans that are compared: enough to tell a 3 from an 8 in small print.
const FINE: f64 = 3.0;

/// How alike a part of a page and its place on the other are, 1 for the same: ink and paper may be lighter or darker.
#[allow(clippy::cast_precision_loss)]
fn alike(this: &Grey, part: [usize; 4], other: &Grey, way: &Way, last: &mut (f64, f64)) -> f64 {
    const REACH: i32 = 4;
    const ROOM: usize = 3;
    const FLAT: f64 = 14.0;
    const EDGE: f64 = 9.0;
    /// A dot has no shape to go by, only whether it is there.
    const DOT: usize = 9;
    // What lay past the edge of the glass can't be on the other.
    let corners = [way.at(part[0] as f64, part[1] as f64), way.at(part[2] as f64, part[3] as f64)];
    if corners.iter().any(|[x, y]| *x < EDGE || *y < EDGE || *x > other.w as f64 - EDGE || *y > other.h as f64 - EDGE) {
        return 1.0;
    }
    let [x0, y0, x1, y1] = [part[0].saturating_sub(ROOM), part[1].saturating_sub(ROOM), (part[2] + ROOM).min(this.w), (part[3] + ROOM).min(this.h)];
    let here: Vec<([f64; 2], f64)> =
        (y0..y1).flat_map(|y| (x0..x1).map(move |x| (x, y))).map(|(x, y)| (way.at(x as f64, y as f64), f64::from(this.data[y * this.w + x]))).collect();
    let n = here.len() as f64;
    let mean = here.iter().map(|h| h.1).sum::<f64>() / n;
    let spread = here.iter().map(|h| (h.1 - mean).powi(2)).sum::<f64>();
    // A part of a picture without anything to hold on to: only how dark it is can differ.
    let level = |all: &mut dyn Iterator<Item = f64>| {
        let (sum, squares) = all.fold((0.0, 0.0), |(s, q), v| (s + v, q + v * v));
        (sum / n, (squares / n - (sum / n).powi(2)).max(0.0).sqrt())
    };
    let (was, is) = (level(&mut here.iter().map(|([x, y], _)| other.between(*x, *y))), level(&mut here.iter().map(|h| h.1)));
    if was.1.max(is.1) < FLAT {
        return if (was.0 - is.0).abs() < 70.0 { 1.0 } else { 0.0 };
    }
    if (part[2] - part[0]).max(part[3] - part[1]) < DOT {
        let there = here.iter().map(|([x, y], _)| other.between(*x, *y)).fold(255.0, f64::min);
        let dot = here.iter().map(|h| h.1).fold(255.0, f64::min);
        return if there < dot + 45.0 || there < was.0 - 12.0 { 1.0 } else { 0.0 };
    }
    let like = |dx: f64, dy: f64| {
        let (mut sum, mut squares, mut both) = (0.0, 0.0, 0.0);
        for ([x, y], v) in &here {
            let o = other.between(x + dx, y + dy);
            sum += o;
            squares += o * o;
            both += o * (v - mean);
        }
        let there = squares - sum * sum / n;
        if there < n * 16.0 { 0.0 } else { both / (there * spread).sqrt().max(1.0) }
    };
    let best = |around: (f64, f64), step: f64, reach: i32| {
        let places = (-reach..=reach).flat_map(|j| (-reach..=reach).map(move |i| (around.0 + f64::from(i) * step, around.1 + f64::from(j) * step)));
        places.map(|(x, y)| (like(x, y), (x, y))).max_by(|a, b| a.0.total_cmp(&b.0)).unwrap_or((0.0, around))
    };
    // Paper is never quite flat, but a letter lies as far off as the one before it, or nearly.
    let (score, near) = best(*last, 0.5, 1);
    if score > 0.93 {
        *last = near;
        return score;
    }
    let (_, wide) = best((0.0, 0.0), 1.0, REACH);
    let (other, near) = best(wide, 0.5, 1);
    if other > 0.9 {
        *last = near;
    }
    score.max(other)
}

/// Where two scans of a page differ, or a scan and the page it was printed from: what stands on one has to stand on the
/// other too, letter by letter.
#[allow(clippy::cast_precision_loss, clippy::cast_possible_truncation)]
fn scans(before: &Grey, now: &Grey, way: &Way) -> Vec<[Area; 2]> {
    const ENOUGH: usize = 3000;
    if before.w == now.w && before.data == now.data {
        return Vec::new();
    }
    // Measured with every digit in place of every other, 9 to 12 points large, scanned roughly: the same digit is 0.85
    // alike or more, another one less. Lines and pictures keep less of themselves.
    let same = |square: bool| if square { 0.75 } else { 0.855 };
    let k = FINE / SCALE;
    let way = Way(way.0.map(|[c, i, j]| [c * k, i, j]));
    let back = way.back();
    let (old, new) = (before.soft(), now.soft());
    let mut off = vec![false; now.w * now.h];
    let mut mark = |[x0, y0, x1, y1]: [f64; 4]| {
        let within = |v: f64, most: usize| v.round().clamp(0.0, most as f64) as usize;
        for y in within(y0, now.h)..within(y1, now.h) {
            off[y * now.w..][within(x0, now.w)..within(x1, now.w).max(within(x0, now.w))].fill(true);
        }
    };
    let mut wrong = 0;
    let mut last = (0.0, 0.0);
    for (part, square) in now.shapes() {
        if wrong <= ENOUGH && alike(&new, part, &old, &way, &mut last) < same(square) {
            mark(part.map(|v| v as f64));
            wrong += 1;
        }
    }
    let mut last = (0.0, 0.0);
    for (part, square) in before.shapes() {
        if wrong <= ENOUGH && alike(&old, part, &new, &back, &mut last) < same(square) {
            let [x0, y0, x1, y1] = part.map(|v| v as f64);
            let ([a, b], [c, d]) = (back.at(x0, y0), back.at(x1, y1));
            mark([a, b, c, d]);
            wrong += 1;
        }
    }
    if wrong > ENOUGH {
        mark([0.0, 0.0, now.w as f64, now.h as f64]); // another page
    }
    gathered(&off, (now.w, now.h), FINE, 12, &way)
}

/// The letters that differ in one word, or in two side by side, are one place, not a box each.
fn in_one_line(mut places: Vec<[f64; 4]>) -> Vec<[f64; 4]> {
    places.sort_by(|a, b| a[0].total_cmp(&b[0]));
    let mut out: Vec<[f64; 4]> = Vec::new();
    for p in places {
        let beside = |o: &&mut [f64; 4]| {
            let low = (o[3] - o[1]).min(p[3] - p[1]);
            o[3].min(p[3]) - o[1].max(p[1]) >= low / 2.0 && p[0] - o[2] < 10.0 && (o[3] - o[1]).max(p[3] - p[1]) < 24.0
        };
        if let Some(o) = out.iter_mut().find(beside) {
            *o = [o[0].min(p[0]), o[1].min(p[1]), o[2].max(p[2]), o[3].max(p[3])];
        } else {
            out.push(p);
        }
    }
    out.sort_by(|a, b| a[1].total_cmp(&b[1]));
    out
}

/// Squares with differences, and those near them, are one place: its box on the older and on the newer page.
#[allow(clippy::cast_precision_loss)]
fn gathered(off: &[bool], (w, h): (usize, usize), scale: f64, least: u32, way: &Way) -> Vec<[Area; 2]> {
    let (tw, th) = (w.div_ceil(TILE), h.div_ceil(TILE));
    let mut tiles = vec![0_u32; tw * th];
    let mut ink = vec![[usize::MAX, usize::MAX, 0, 0]; tw * th];
    let grow = |a: [usize; 4], b: [usize; 4]| [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])];
    for (i, _) in off.iter().enumerate().filter(|(_, d)| **d) {
        let (x, y) = (i % w, i / w);
        let t = (y / TILE) * tw + x / TILE;
        tiles[t] += 1;
        ink[t] = grow(ink[t], [x, y, x + 1, y + 1]);
    }
    let mut seen = vec![false; tw * th];
    let mut out = Vec::new();
    for first in 0..tiles.len() {
        if tiles[first] < 2 || seen[first] {
            continue;
        }
        seen[first] = true;
        let (mut waiting, mut held, mut many) = (vec![first], [usize::MAX, usize::MAX, 0, 0], 0);
        while let Some(t) = waiting.pop() {
            let (x, y) = (t % tw, t / tw);
            held = grow(held, ink[t]);
            many += tiles[t];
            for j in y.saturating_sub(2)..(y + 3).min(th) {
                for i in x.saturating_sub(2)..(x + 3).min(tw) {
                    let n = j * tw + i;
                    if tiles[n] >= 2 && !seen[n] {
                        seen[n] = true;
                        waiting.push(n);
                    }
                }
            }
        }
        if many >= least {
            let area = held.map(|v| v as f64 / scale);
            out.push(area);
        }
    }
    out = in_one_line(out);
    if out.len() > MOST_LOOKS {
        out = vec![[0.0, 0.0, w as f64 / scale, h as f64 / scale]];
    }
    let back = |x: f64, y: f64| way.at(x * scale, y * scale).map(|v| v / scale);
    out.into_iter().map(|r| {
        let ([x0, y0], [x1, y1]) = (back(r[0], r[1]), back(r[2], r[3]));
        [[x0, y0, x1, y1], r]
    }).collect()
}
