//! Words in Devanagari as a page draws them. Most programs store them glyph by glyph in the order they are drawn, and
//! what a file says each glyph stands for is often wrong: the sign before a letter is named after that letter ("मिलाइ"
//! says "ममलाइ"). But a font's own tables tell from which letters each of its glyphs is made. Where they were left out,
//! the order of the glyphs in the usual fonts tells it. The words are then read back from what is drawn.

use crate::akruti::{self, Layout};
use crate::doc::Doc;
use crate::legacy::{self, Keys};
use crate::letters::{Letter, Letters};
use std::collections::HashMap;
use std::sync::LazyLock;

/// The hook over a letter: an r before it. It is drawn after the letter and its signs.
const HOOK: char = '\u{e000}';
const HALF: char = '\u{94d}'; // the sign that leaves a letter without its vowel
const JOIN: char = '\u{200d}';
const DOT: char = '\u{93c}';
const FIRST: char = '\u{93f}'; // drawn before the letters it is said after
const RA: char = '\u{930}';

/// A letter or a sign of a word; digits and full stops are not.
fn part(c: char) -> bool {
    matches!(c, '\u{900}'..='\u{963}' | '\u{971}'..='\u{97f}' | HOOK | JOIN)
}

fn letter(c: char) -> bool {
    matches!(c, '\u{904}'..='\u{939}' | '\u{958}'..='\u{961}' | '\u{972}'..='\u{97f}')
}

/// The dots and rings at the end of a syllable.
fn last(c: char) -> bool {
    matches!(c, '\u{900}'..='\u{903}')
}

// ---- what a font's own tables say ----

struct Table<'a>(&'a [u8]);

impl<'a> Table<'a> {
    fn n(&self, at: usize) -> Option<usize> {
        Some(usize::from(u16::from_be_bytes(*self.0.get(at..)?.first_chunk()?)))
    }

    fn long(&self, at: usize) -> Option<usize> {
        usize::try_from(u32::from_be_bytes(*self.0.get(at..)?.first_chunk()?)).ok()
    }

    fn from(&self, at: usize) -> Option<Self> {
        Some(Self(self.0.get(at..)?))
    }

    /// The table whose place, counted from this one, stands at `at`.
    fn at(&self, at: usize) -> Option<Self> {
        self.from(self.n(at)?)
    }

    /// The numbers of a list: how many stands at `at`.
    fn list(&self, at: usize) -> Vec<usize> {
        let many = self.n(at).unwrap_or(0);
        (0..many).map_while(|i| self.n(at + 2 + 2 * i)).collect()
    }

    /// A table of the whole font file.
    fn named(font: &'a [u8], name: &[u8; 4]) -> Option<Self> {
        let all = Table(font);
        let at = (0..all.n(4)?).map(|i| 12 + 16 * i).find(|at| font.get(*at..at + 4) == Some(name))?;
        all.from(all.long(at + 8)?)
    }

    /// The glyphs a rule is for, in the order of its list.
    fn covered(&self) -> Vec<usize> {
        match self.n(0) {
            Some(1) => self.list(2),
            Some(2) => (0..self.n(2).unwrap_or(0))
                .map_while(|i| Some(self.n(4 + 6 * i)?..=self.n(6 + 6 * i)?))
                .flatten()
                .take(0x1_0000)
                .collect(),
            _ => Vec::new(),
        }
    }
}

/// The letters of a font by its own list, glyph by glyph.
fn letters_of(font: &[u8]) -> Option<HashMap<usize, String>> {
    let all = Table::named(font, b"cmap")?;
    let mut out = HashMap::new();
    let mut add = |c: usize, glyph: usize| {
        if let Some(c) = u32::try_from(c).ok().and_then(char::from_u32).filter(|_| glyph != 0) {
            out.entry(glyph).or_insert_with(|| c.to_string());
        }
    };
    for i in 0..all.n(2)? {
        let (platform, encoding) = (all.n(4 + 8 * i)?, all.n(6 + 8 * i)?);
        if !(platform == 0 || platform == 3 && matches!(encoding, 1 | 10)) {
            continue;
        }
        let list = all.from(all.long(8 + 8 * i)?)?;
        match list.n(0) {
            Some(4) => {
                let twice = list.n(6)?;
                for k in (0..twice).step_by(2) {
                    let (end, start) = (list.n(14 + k)?, list.n(16 + twice + k)?);
                    let (delta, skip) = (list.n(16 + 2 * twice + k)?, list.n(16 + 3 * twice + k)?);
                    for c in start..=end.min(0xfffe) {
                        let glyph = if skip == 0 {
                            c + delta
                        } else {
                            match list.n(16 + 3 * twice + k + skip + 2 * (c - start)) {
                                Some(0) | None => continue,
                                Some(g) => g + delta,
                            }
                        };
                        add(c, glyph & 0xffff);
                    }
                }
            }
            Some(12) => {
                for k in 0..list.long(12)?.min(10_000) {
                    let (start, end, glyph) = (list.long(16 + 12 * k)?, list.long(20 + 12 * k)?, list.long(24 + 12 * k)?);
                    for c in start..=end.min(start + 0xffff) {
                        add(c, glyph + c - start);
                    }
                }
            }
            _ => {}
        }
    }
    Some(out)
}

struct Rule {
    from: Vec<usize>,
    to: usize,
    /// What an r and the half sign become where the rule is used.
    r: &'static str,
}

/// How the font makes glyphs from others. When it does so is left out: what one is made of is the same everywhere.
fn rules(font: &[u8]) -> Option<Vec<Rule>> {
    const MOST: usize = 200_000;
    let all = Table::named(font, b"GSUB")?;
    let (features, lookups) = (all.at(6)?, all.at(8)?);
    let mut names: HashMap<usize, Vec<&[u8]>> = HashMap::new();
    for i in 0..features.n(0)? {
        let name = features.0.get(2 + 6 * i..6 + 6 * i)?;
        for lookup in features.at(6 + 6 * i)?.list(2) {
            names.entry(lookup).or_default().push(name);
        }
    }
    let mut out = Vec::new();
    for (i, place) in lookups.list(0).into_iter().enumerate() {
        let lookup = lookups.from(place)?;
        let for_what = |all: &[&[u8; 4]]| names.get(&i).is_some_and(|n| n.iter().any(|n| all.iter().any(|a| a.as_slice() == *n)));
        let r = if for_what(&[b"rphf"]) {
            "\u{e000}"
        } else if for_what(&[b"blwf", b"vatu", b"rkrf"]) {
            "\u{94d}\u{930}"
        } else {
            "\u{930}\u{94d}\u{200d}"
        };
        for place in lookup.list(4) {
            let (mut kind, Some(mut rule)) = (lookup.n(0)?, lookup.from(place)) else { continue };
            if kind == 7 {
                let Some(inner) = rule.long(4).and_then(|at| rule.from(at)) else { continue };
                (kind, rule) = (rule.n(2)?, inner);
            }
            let Some(covered) = rule.at(2).map(|c| c.covered()) else { continue };
            let form = rule.n(0);
            match (kind, form) {
                (1, Some(1)) => {
                    let delta = rule.n(4)?;
                    out.extend(covered.iter().map(|g| Rule { from: vec![*g], to: (g + delta) & 0xffff, r }));
                }
                (1, Some(2)) => out.extend(covered.iter().zip(rule.list(4)).map(|(g, to)| Rule { from: vec![*g], to, r })),
                (3, _) => {
                    for (g, set) in covered.iter().zip(rule.list(4)) {
                        let others = rule.from(set).map(|s| s.list(0)).unwrap_or_default();
                        out.extend(others.into_iter().map(|to| Rule { from: vec![*g], to, r }));
                    }
                }
                (4, _) => {
                    for (g, set) in covered.iter().zip(rule.list(4)) {
                        let Some(set) = rule.from(set) else { continue };
                        for one in set.list(0) {
                            let Some((one, many)) = set.from(one).and_then(|o| Some((o.n(0)?, o.n(2)?, o))).map(|(to, many, o)| ((to, o), many)) else { continue };
                            let mut from = vec![*g];
                            from.extend((1..many).map_while(|k| one.1.n(2 + 2 * k)));
                            if from.len() == many {
                                out.push(Rule { from, to: one.0, r });
                            }
                        }
                    }
                }
                _ => {}
            }
            if out.len() > MOST {
                return None;
            }
        }
    }
    Some(out)
}

/// What each glyph is made of, by the font's own tables; none when they are not in it.
fn told(font: &[u8]) -> Option<HashMap<usize, String>> {
    let rules = rules(font)?;
    let mut out = letters_of(font)?;
    // One rule goes on from what another made, a few times at most.
    for _ in 0..8 {
        let known = out.len();
        for rule in &rules {
            if out.contains_key(&rule.to) {
                continue;
            }
            let Some(made) = rule.from.iter().map(|g| out.get(g).map(String::as_str)).collect::<Option<String>>() else { continue };
            if made.len() > 64 {
                continue;
            }
            // The half of a letter with an r below it.
            let made = if made == "\u{930}\u{94d}" { rule.r.to_owned() } else { made.replace("\u{94d}\u{94d}\u{930}", "\u{94d}\u{930}\u{94d}") };
            out.insert(rule.to, made);
        }
        if out.len() == known {
            break;
        }
    }
    Some(out)
}

struct Order {
    /// Fonts that have it.
    names: Vec<&'static str>,
    glyphs: HashMap<usize, String>,
}

/// The orders of glyphs that are known, `data/devanagari.txt`.
static ORDERS: LazyLock<Vec<Order>> = LazyLock::new(|| {
    let mut out: Vec<Order> = Vec::new();
    for line in include_str!("../data/devanagari.txt").lines() {
        if let Some(names) = line.strip_prefix('=') {
            out.push(Order { names: names.split_whitespace().collect(), glyphs: HashMap::new() });
        } else if let (Some((glyph, text)), Some(order)) = (line.split_once(' '), out.last_mut())
            && let Ok(glyph) = glyph.parse()
        {
            order.glyphs.insert(glyph, text.replace('R', "\u{e000}"));
        }
    }
    out
});

/// The order that a font's glyphs are in, by the letters the file names rightly: those that are a glyph of their own. The
/// font's name says it where there are too few of them.
fn order(name: &str, says: &HashMap<usize, &str>) -> Option<&'static HashMap<usize, String>> {
    let fits = |order: &Order| {
        let named = order.names.iter().any(|n| name.rsplit('+').next().is_some_and(|name| name.starts_with(n)));
        let mut plain = says.iter().filter_map(|(g, said)| {
            let known = order.glyphs.get(g).filter(|t| t.chars().count() == 1 && t.chars().all(letter))?;
            Some(said.starts_with(known.as_str()))
        });
        let (right, wrong) = plain.by_ref().fold((0, 0), |(r, w), fits| if fits { (r + 1, w) } else { (r, w + 1) });
        (if named { right >= wrong } else { right >= 5 && right >= 3 * wrong }).then_some((right, named))
    };
    ORDERS.iter().filter_map(|o| Some((fits(o)?, o))).max_by_key(|(fits, _)| *fits).map(|(_, o)| &o.glyphs)
}

/// What the codes of a font draw, for those that are Devanagari or said to be: letters, their halves and signs, in the
/// order they are drawn. `font` is the font's file with the `name`, `glyphs` its codes with the glyph of each, `says` what the PDF says of them. Empty
/// when neither the font nor the order of its glyphs tells.
pub(crate) fn drawn(name: &str, font: &[u8], glyphs: &HashMap<u32, u32>, says: &HashMap<u32, String>) -> HashMap<u32, String> {
    let own = told(font);
    let by_order = if own.is_some() {
        None
    } else {
        let number = |c: &u32| glyphs.get(c).and_then(|g| usize::try_from(*g).ok());
        let said: HashMap<usize, &str> = says.iter().filter_map(|(c, t)| Some((number(c)?, t.as_str()))).collect();
        order(name, &said)
    };
    let Some(known) = own.as_ref().or(by_order) else { return HashMap::new() };
    let mut out: HashMap<u32, String> = HashMap::new();
    for (code, glyph) in glyphs {
        let of_word = |t: &&String| t.chars().next().is_some_and(part);
        let said = says.get(code);
        let made = usize::try_from(*glyph).ok().and_then(|g| known.get(&g)).or(said);
        // No file calls a Devanagari letter by a Latin one: then the font has another glyph there than the others.
        let latin = |t: &str| t.chars().any(|c| c.is_ascii_alphanumeric());
        // A space or a digit only where the file has it for a part of a word.
        if let Some(made) = made.filter(|t| of_word(t) && !said.is_some_and(|s| latin(s)) || said.as_ref().is_some_and(of_word)) {
            out.insert(*code, made.clone());
        }
    }
    out
}

/// The name of a font's list of letters where Hide wrote it: it says what the glyphs draw.
pub(crate) const TOLD: &str = "Andromeda-Drawn";

/// [`drawn`] as such a list has it: the hook is written as any r without its vowel, which stands before no other letter.
pub(crate) fn listed(drawn: &str) -> String {
    drawn.replace(HOOK, "\u{930}\u{94d}")
}

/// What such a list says, as [`drawn`] has it.
pub(crate) fn again(told: &str) -> String {
    let mut out = String::new();
    let mut rest = told;
    while let Some(at) = rest.find("\u{930}\u{94d}") {
        let after = &rest[at + "\u{930}\u{94d}".len()..];
        out.push_str(&rest[..at]);
        let hook = !after.starts_with(|c| letter(c) || c == JOIN) && !out.ends_with(HALF);
        out.push_str(if hook { "\u{e000}" } else { "\u{930}\u{94d}" });
        rest = after;
    }
    out + rest
}

// ---- words ----

/// A syllable of a word, and which of the glyphs draw it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Syllable {
    pub text: String,
    pub glyphs: Vec<usize>,
}

#[derive(Default)]
struct Open {
    hook: bool,
    letters: String,
    first: bool,
    signs: String,
    dots: String,
    glyphs: Vec<usize>,
}

impl Open {
    fn add(&mut self, signs: &str) {
        for c in signs.chars() {
            match c {
                HOOK => self.hook = true,
                FIRST => self.first = true,
                c if last(c) => self.dots.push(c),
                c => self.signs.push(c),
            }
        }
    }

    fn done(self) -> Syllable {
        let mut text = String::new();
        if self.hook {
            text.extend([RA, HALF]);
        }
        text.push_str(&self.letters);
        if self.first {
            text.push(FIRST);
        }
        text.push_str(&self.signs);
        text.push_str(&self.dots);
        Syllable { text, glyphs: self.glyphs }
    }
}

/// The word that `drawn` shows, syllable by syllable: what each glyph is made of, in the order they are drawn.
pub fn read<'a>(drawn: impl Iterator<Item = &'a str>) -> Vec<Syllable> {
    let mut out: Vec<Open> = Vec::new();
    // Signs drawn before their letters, and whether the last syllable still waits for its whole letter.
    let (mut before, mut before_at) = (String::new(), Vec::new());
    let mut waits = false;
    for (i, made) in drawn.enumerate() {
        let Some(c) = made.chars().next() else { continue };
        if c == FIRST {
            before.push_str(made);
            before_at.push(i);
        } else if letter(c) {
            // The letters it draws, then their signs.
            let ends = made.char_indices().find(|(_, c)| !(letter(*c) || matches!(*c, DOT | HALF | JOIN))).map_or(made.len(), |(at, _)| at);
            let (letters, signs) = made.split_at(ends);
            if !waits {
                out.push(Open::default());
            }
            let Some(open) = out.last_mut() else { continue };
            open.letters.push_str(letters);
            open.glyphs.push(i);
            waits = letters.ends_with([HALF, JOIN]) && signs.is_empty();
            open.add(signs);
            if !waits && !before.is_empty() {
                open.add(&std::mem::take(&mut before));
                open.glyphs.append(&mut before_at);
            }
        } else if let Some(open) = out.last_mut() {
            open.glyphs.push(i);
            if c == HALF || c == DOT {
                // An r below the letter, a dot, or a letter without its vowel.
                let below = made.len() > c.len_utf8();
                if c == HALF && below && open.letters.ends_with(HALF) {
                    open.letters.push_str(&made[c.len_utf8()..]);
                } else {
                    open.letters.push_str(made);
                }
                waits = c == HALF && !below;
            } else {
                waits = false;
                open.add(made);
            }
        } else {
            // A sign on nothing.
            out.push(Open { glyphs: vec![i], ..Open::default() });
            if let Some(open) = out.last_mut() {
                open.add(made);
            }
        }
    }
    if !before.is_empty() {
        let mut open = Open { glyphs: before_at, ..Open::default() };
        open.add(&before);
        out.push(open);
    }
    out.into_iter().map(Open::done).collect()
}

/// A word on a page: its syllables, each with its box from the top left of the page as it shows.
#[derive(Clone, Debug, PartialEq)]
pub struct Word {
    /// It runs up or down the page.
    pub upright: bool,
    /// A space is drawn before it.
    pub apart: bool,
    pub syllables: Vec<(String, [f64; 4])>,
}

/// What [`words`] found on a page.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Words {
    pub all: Vec<Word>,
    /// Every letter that the file says is Devanagari is in one of them.
    pub whole: bool,
}

/// Letters that stand one after the other on a line.
struct Run {
    held: Vec<usize>,
    /// Which way the line runs: a sign without a width does not say.
    way: (f64, f64),
    /// Where it ends along that way, and how far the line is from the corner of the page.
    end: f64,
    line: f64,
    apart: bool,
}

impl Run {
    fn place(way: (f64, f64), l: &Letter) -> (f64, f64) {
        (l.x * way.0 + l.y * way.1, l.y * way.0 - l.x * way.1)
    }

    fn way(&self, l: &Letter) -> (f64, f64) {
        let wide = l.dx.hypot(l.dy);
        if wide > 0.01 * l.size { (l.dx / wide, l.dy / wide) } else { self.way }
    }

    fn goes_on(&self, l: &Letter) -> bool {
        const APART: f64 = 0.15; // of the letters' size: a wider gap parts two words
        let ((along, off), its) = (Self::place(self.way, l), self.way(l));
        let turns = (its.0 - self.way.0).abs() + (its.1 - self.way.1).abs() > 0.02;
        !turns && (off - self.line).abs() <= 0.4 * l.size && along - self.end <= APART * l.size && along >= self.end - 2.0 * l.size
    }

    fn add(&mut self, i: usize, l: &Letter) {
        if self.held.is_empty() {
            self.way = self.way(l);
            (self.end, self.line) = Self::place(self.way, l);
        }
        self.end = self.end.max(Self::place(self.way, l).0 + l.dx.hypot(l.dy));
        self.held.push(i);
    }

    /// The word that these syllables make. Its letters go.
    fn word(&mut self, page: &Letters, read: Vec<Syllable>) -> Word {
        let area = |glyphs: &[usize]| {
            let mut area = [f64::MAX, f64::MAX, f64::MIN, f64::MIN];
            for l in glyphs.iter().map(|g| &page.all[self.held[*g]]) {
                for (x, y) in [(l.x, l.y), (l.x + l.dx, l.y + l.dy)] {
                    for up in [0.9 * l.size, -0.25 * l.size] {
                        let (x, y) = (x + up * self.way.1, y - up * self.way.0);
                        area = [area[0].min(x), area[1].min(y), area[2].max(x), area[3].max(y)];
                    }
                }
            }
            area
        };
        let syllables = read.into_iter().map(|s| (s.text, area(&s.glyphs))).collect();
        self.held.clear();
        Word { upright: self.way.1.abs() > self.way.0.abs(), apart: std::mem::take(&mut self.apart), syllables }
    }
}

/// Some of the old fonts with plain digits have brackets where the others have two letters: "(5)" and "5)" are no words.
fn brackets(read: &mut [Syllable]) {
    let digit = |s: Option<&Syllable>| s.is_some_and(|s| s.text.chars().all(|c| ('०'..='९').contains(&c)));
    if read.first().is_some_and(|s| s.text == "ढ") && digit(read.get(1)) {
        read[0].text = "(".to_owned();
    }
    let last = read.len().saturating_sub(1);
    if last > 0 && read[last].text == "ण्" && digit(read.get(last - 1)) {
        read[last].text = ")".to_owned();
    }
}

fn word_part(drawn: &str) -> bool {
    drawn.starts_with(|c| part(c) || matches!(c, '-' | '<' | '>' | '.'))
}

/// The words of a page in Devanagari, as far as their fonts tell what they draw or are from before Unicode, in the order
/// the page draws them.
#[must_use]
pub fn words(doc: &Doc, page: &Letters) -> Words {
    let old: Vec<Option<Keys>> = page.fonts.iter().map(|f| f.resource.id().and_then(|id| doc.old_font(id))).collect();
    let hindi: Vec<Option<&Layout>> = akruti::layouts(doc, page);
    // What a letter draws, by its font's own tables or its layout.
    let drawing = |l: &Letter| match hindi[l.font] {
        Some(layout) => layout.draws(page.says(l).chars().next()?),
        None => page.draws(l),
    };
    let mut out = Vec::new();
    let mut whole = true;
    let mut run = Run { held: Vec::new(), way: (1.0, 0.0), end: 0.0, line: 0.0, apart: false };
    let mut drawn: HashMap<(usize, u32), Vec<(f64, f64)>> = HashMap::new();
    let close = |run: &mut Run, out: &mut Vec<Word>| {
        let Some(first) = run.held.first().map(|i| &page.all[*i]) else { return };
        let mut read = Vec::new();
        if let Some(keys) = old[first.font] {
            // One letter to a code, whatever the file says it is.
            let codes: Vec<char> = run.held.iter().map(|i| page.says(&page.all[*i]).chars().next().unwrap_or('\u{fffd}')).collect();
            let signs = page.fonts[first.font].resource.id().map(|id| doc.old_signs(id)).unwrap_or_default();
            legacy::parted(&codes, keys, &signs, |text, glyphs| read.push(Syllable { text: text.to_owned(), glyphs: glyphs.collect() }));
            read.retain(|s| !s.glyphs.is_empty());
            brackets(&mut read);
        } else if let Some(text) = drawing(first).filter(|t| !word_part(t)) {
            read.push(Syllable { text: text.to_owned(), glyphs: vec![0] });
        } else if let Some(layout) = hindi[first.font] {
            read = layout.read(run.held.iter().filter_map(|i| page.says(&page.all[*i]).chars().next()));
        } else {
            read = self::read(run.held.iter().filter_map(|i| page.draws(&page.all[*i])));
        }
        out.push(run.word(page, read));
    };
    for (i, l) in page.all.iter().enumerate() {
        let is_old = old[l.font].is_some();
        let (known, word) = if is_old {
            let blank = page.says(l).trim().is_empty();
            // A space that is taken back before the next letter parts nothing.
            if blank && page.all.get(i + 1).is_some_and(|n| (n.x - l.x).hypot(n.y - l.y) < (0.15 * l.dx.hypot(l.dy)).max(0.05 * l.size)) {
                continue;
            }
            (!blank, true)
        } else {
            drawing(l).map_or((false, false), |t| (true, word_part(t)))
        };
        if known {
            // Drawn twice, to look bold.
            let places = drawn.entry((l.font, l.code)).or_default();
            if places.iter().rev().take(64).any(|(x, y)| (x - l.x).hypot(y - l.y) < 0.08 * l.size) {
                continue;
            }
            places.push((l.x, l.y));
        }
        let same = run.held.last().is_none_or(|k| {
            let k = page.all[*k].font;
            // Some programs part the letters of one font over two.
            old[k] == old[l.font] && hindi[k].map(std::ptr::from_ref) == hindi[l.font].map(std::ptr::from_ref)
        });
        if !(known && word && same && run.goes_on(l)) {
            close(&mut run, &mut out);
        }
        if known {
            run.add(i, l);
            if !word {
                close(&mut run, &mut out);
            }
        } else {
            run.apart = page.says(l).trim().is_empty();
            whole &= !page.says(l).contains(part);
        }
    }
    close(&mut run, &mut out);
    Words { all: out, whole }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn said(drawn: &[&str]) -> String {
        read(drawn.iter().copied()).into_iter().map(|s| s.text).collect()
    }

    #[test]
    fn words_are_read_back_from_what_is_drawn() {
        assert_eq!(said(&["ि", "म", "ल", "ा", "इ", "ए", "क", "ो"]), "मिलाइएको");
        assert_eq!(said(&["ग", "न", "े", "छ", "\u{e000}"]), "गनेर्छ");
        assert_eq!(said(&["प", "छ", "\u{e000}"]), "पर्छ");
        assert_eq!(said(&["व्", "य", "ि", "क्त", "ल", "ा", "ई"]), "व्यक्तिलाई");
        assert_eq!(said(&["स", "म्", "झ", "न", "ु"]), "सम्झनु");
        assert_eq!(said(&["ि", "न", "श्", "ि", "च", "त"]), "निश्चित");
        assert_eq!(said(&["ि", "स्", "थ", "ि", "त"]), "स्थिति");
        assert_eq!(said(&["का", "य", "\u{e000}क"]), "कार्यक");
    }

    #[test]
    fn signs_stand_in_the_order_they_are_written() {
        assert_eq!(said(&["म", "े\u{e000}ं"]), "र्में");
        assert_eq!(said(&["ह", "ं", "ै"]), "हैं");
        assert_eq!(said(&["ट", "\u{94d}\u{930}", "क"]), "ट्रक");
        assert_eq!(said(&["ग", "र\u{94d}\u{200d}", "य", "ो"]), "गर\u{94d}\u{200d}यो");
        assert_eq!(said(&["ा", "क"]), "ाक");
    }

    #[test]
    fn a_list_keeps_what_is_drawn() {
        for drawn in ["ि", "\u{e000}", "े\u{e000}ं", "र\u{94d}\u{200d}", "\u{94d}\u{930}", "क\u{94d}र", "क\u{94d}र\u{94d}", "र\u{94d}क", " "] {
            assert_eq!(again(&listed(drawn)), drawn);
        }
    }

    #[test]
    fn numbers_in_brackets_are_no_words() {
        let word = |parts: &[&str]| {
            let mut read: Vec<Syllable> = parts.iter().map(|t| Syllable { text: (*t).to_owned(), glyphs: vec![0] }).collect();
            brackets(&mut read);
            read.into_iter().map(|s| s.text).collect::<String>()
        };
        assert_eq!((word(&["ढ", "१", "०", "ण्"]), word(&["५", "ण्"])), ("(१०)".to_owned(), "५)".to_owned()));
        assert_eq!((word(&["ढ", "का"]), word(&["ण्"])), ("ढका".to_owned(), "ण्".to_owned()));
    }

    #[test]
    fn a_font_that_is_no_font_tells_nothing() {
        for junk in [&b""[..], &[0; 12], &[0xff; 300]] {
            assert!(told(junk).is_none());
        }
        assert!(drawn("Font", b"", &HashMap::from([(3, 3)]), &HashMap::from([(3, "क".to_owned())])).is_empty());
    }
}
