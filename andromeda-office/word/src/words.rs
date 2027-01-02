//! What a toolbar asks of a Word file: its styles, how many words it has, words looked for and replaced, several looks at
//! once, and small letters for large ones.

use crate::Word;
use crate::edit::ordered;
use crate::pen::Look;
use crate::source::OBJECT;
use std::ops::Range;
use wordcraft_doc::props::{CharProps, TextColor, Underline};
use wordcraft_doc::styles::StyleKind;
use wordcraft_doc::{Path, Pos, StoryRef};

/// A style of paragraphs, and how its text looks.
#[derive(Clone, Debug, PartialEq)]
pub struct Shown {
    pub id: String,
    pub name: String,
    pub font: String,
    pub size: f32,
    pub bold: bool,
    pub italic: bool,
    pub underline: bool,
    pub color: Option<[u8; 3]>,
}

/// How words are compared.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Like {
    /// Small and large letters are not the same.
    pub case: bool,
    /// Not in the middle of a longer word.
    pub whole: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Case {
    Upper,
    Lower,
    /// The First Letter Of Each Word.
    Words,
    /// The first letter of each sentence.
    Sentence,
}

fn small(c: char) -> char {
    c.to_lowercase().next().unwrap_or(c)
}

/// Where `what` stands in `text`, in bytes.
fn places(text: &str, what: &[char], like: Like) -> Vec<Range<usize>> {
    let letters: Vec<(usize, char)> = text.char_indices().collect();
    let same = |a: char, b: char| a == b || (!like.case && small(a) == small(b));
    let end = |i: usize| letters.get(i).map_or(text.len(), |l| l.0);
    let inside = |i: Option<usize>| i.and_then(|i| letters.get(i)).is_some_and(|l| wordcraft_doc::bidi::is_word_char(l.1));
    let (mut out, mut at) = (Vec::new(), 0);
    while !what.is_empty() && at + what.len() <= letters.len() {
        let fits = letters[at..].iter().zip(what).all(|(l, w)| same(l.1, *w));
        if fits && !(like.whole && (inside(at.checked_sub(1)) || inside(Some(at + what.len())))) {
            out.push(end(at)..end(at + what.len()));
            at += what.len();
        } else {
            at += 1;
        }
    }
    out
}

impl Case {
    /// The same text with other letters. `first`: a sentence or a word begins here.
    fn of(self, text: &str, first: &mut bool) -> String {
        let mut out = String::with_capacity(text.len());
        for c in text.chars() {
            let begins = *first && c.is_alphabetic();
            match self {
                Self::Upper => out.extend(c.to_uppercase()),
                Self::Lower => out.extend(c.to_lowercase()),
                Self::Words | Self::Sentence if begins => out.extend(c.to_uppercase()),
                Self::Words | Self::Sentence => out.extend(c.to_lowercase()),
            }
            *first = match self {
                Self::Words => !c.is_alphanumeric() && !matches!(c, '\'' | '\u{2019}'),
                _ => (*first && !c.is_alphanumeric()) || matches!(c, '.' | '!' | '?' | '\u{964}'),
            };
        }
        out
    }
}

impl Word {
    /// The styles for paragraphs: those a letter or a report is made of first, then as Word's gallery orders them.
    #[must_use]
    pub fn styles(&self) -> Vec<Shown> {
        const FIRST: [&str; 6] = ["normal", "heading 1", "heading 2", "title", "subtitle", "heading 3"];
        let all = &self.doc.styles;
        let mut shown: Vec<_> = all.styles.iter().filter(|s| s.kind == StyleKind::Paragraph && !s.hidden && (s.quick || s.default)).collect();
        shown.sort_by_cached_key(|s| {
            let name = s.name.to_lowercase();
            (FIRST.iter().position(|f| *f == name).unwrap_or(FIRST.len()), !s.default, s.priority.unwrap_or(99), name)
        });
        let plain = CharProps::default();
        let of = |s: &&wordcraft_doc::styles::Style| {
            let c = all.resolve_char(Some(&s.id), &plain);
            Shown {
                id: s.id.clone(),
                name: s.name.clone(),
                font: c.font,
                size: c.size,
                bold: c.bold,
                italic: c.italic,
                underline: c.underline != Underline::None,
                color: if let TextColor::Rgb(c) = c.color { Some([c.0, c.1, c.2]) } else { None },
            }
        };
        shown.iter().map(of).collect()
    }

    /// How many words and how many letters, spaces included, the body has.
    #[must_use]
    pub fn count_words(&self) -> (usize, usize) {
        let mut out = (0, 0);
        for path in self.doc.para_paths(StoryRef::Body) {
            let Some(para) = self.doc.para(StoryRef::Body, &path) else { continue };
            let words = para.text.split(|c: char| c.is_whitespace() || c == OBJECT);
            out.0 += words.filter(|w| w.chars().any(char::is_alphanumeric)).count();
            out.1 += para.text.chars().filter(|c| *c != OBJECT).count();
        }
        out
    }

    /// Gives what is selected several looks in one step.
    pub fn dress(&mut self, looks: &[Look]) -> bool {
        let bare = self.pen.as_ref().is_some_and(super::pen::Pen::bare);
        let (next, now): (Vec<_>, Vec<_>) = looks.iter().partition(|l| bare && !l.of_paragraph());
        for look in &next {
            self.next_look((*look).clone());
        }
        if now.is_empty() {
            return self.writable() && !next.is_empty();
        }
        self.change(false, |paper, at, from| {
            let (a, b) = ordered(at, from);
            for look in now {
                paper.dress(a, b, look)?;
            }
            paper.again()?;
            Some((at.clone(), from.clone()))
        })
    }

    fn found(&self, what: &str, like: Like) -> Vec<(Path, Vec<Range<usize>>)> {
        let what: Vec<char> = what.chars().collect();
        let mut out = Vec::new();
        for path in self.doc.para_paths(StoryRef::Body) {
            let here = self.doc.para(StoryRef::Body, &path).map_or_else(Vec::new, |p| places(&p.text, &what, like));
            if !here.is_empty() {
                out.push((path, here));
            }
        }
        out
    }

    /// Selects the next place that says `what`, from the selection on and round the end; how many there are, and which
    /// of them it is, from 1. None: there is none.
    pub fn seek(&mut self, what: &str, like: Like, back: bool) -> Option<(usize, usize)> {
        let all: Vec<(Pos, Pos)> = self
            .found(what, like)
            .into_iter()
            .flat_map(|(path, here)| here.into_iter().map(move |r| (Pos::new(StoryRef::Body, path.clone(), r.start), Pos::new(StoryRef::Body, path.clone(), r.end))))
            .collect();
        let (a, b) = self.pen.as_ref()?.both();
        let (a, b) = ordered(&a, &b);
        let after = |x: &Pos, y: &Pos| (&x.path.0, x.off) >= (&y.path.0, y.off);
        let at = if back {
            all.iter().rposition(|(_, end)| after(a, end)).or_else(|| all.len().checked_sub(1))?
        } else {
            let from = if all.iter().any(|(x, y)| x == a && y == b) { b } else { a };
            all.iter().position(|(start, _)| after(start, from)).or_else(|| (!all.is_empty()).then_some(0))?
        };
        let (from, to) = all[at].clone();
        self.select(from, to);
        Some((all.len(), at + 1))
    }

    /// Puts `with` in place of `what` everywhere, in one step. How many there were.
    pub fn replace_all(&mut self, what: &str, with: &str, like: Like) -> usize {
        let found = self.found(what, like);
        let count = found.iter().map(|(_, here)| here.len()).sum();
        if count == 0 {
            return 0;
        }
        let done = self.change(false, |paper, at, _| {
            let mut to = at.clone();
            for (path, here) in found.iter().rev() {
                for range in here.iter().rev() {
                    let place = |off| Pos::new(StoryRef::Body, path.clone(), off);
                    paper.write(&place(range.start), &place(range.end), with)?;
                    // The caret stays with its letter.
                    if to.path == *path && to.off >= range.end {
                        to.off = to.off - range.len() + with.len();
                    } else if to.path == *path && to.off > range.start {
                        to.off = range.start;
                    }
                }
            }
            to.off = paper.doc.para(StoryRef::Body, &to.path)?.clamp(to.off);
            Some((to.clone(), to))
        });
        if done { count } else { 0 }
    }

    /// Writes what is selected, or the word at the caret, with other letters.
    pub fn recase(&mut self, case: Case) -> bool {
        self.change(false, |paper, at, from| {
            let (a, b) = ordered(at, from);
            let (mut a, mut b) = (a.clone(), b.clone());
            if a == b {
                let para = paper.doc.para_at(&a)?;
                let end = para.word_end(a.off);
                let start = para.word_start(end);
                b.off = start + para.text.get(start..end)?.trim_end().len();
                a.off = start;
            }
            let mut end = b.off;
            for path in paper.doc.paths_between(&a, &b) {
                let para = paper.doc.para(StoryRef::Body, &path)?;
                let from = if path == a.path { a.off } else { 0 };
                let to = if path == b.path { b.off } else { para.text.len() };
                let mut first = true;
                let mut parts = Vec::new();
                for (range, _) in para.run_ranges() {
                    let (x, y) = (range.start.max(from), range.end.min(to));
                    let mut at = x;
                    for piece in para.text.get(x..y.max(x))?.split_inclusive(OBJECT) {
                        let said = piece.trim_end_matches(OBJECT);
                        let new = case.of(said, &mut first);
                        if new != said {
                            parts.push((at..at + said.len(), new));
                        }
                        at += piece.len();
                    }
                }
                for (range, new) in parts.into_iter().rev() {
                    let place = |off| Pos::new(StoryRef::Body, path.clone(), off);
                    paper.write(&place(range.start), &place(range.end), &new)?;
                    if path == b.path {
                        end = end - range.len() + new.len();
                    }
                }
            }
            Some((Pos { off: end, ..b }, a))
        })
    }
}
