//! Writing in a Word file: the caret, what is selected, the keys, how text looks, and taking a change back.

use crate::edit::{Paper, ordered};
use crate::source::{Back, Set, Source};
use crate::{Area, Error, Word, layout_of};
use wordcraft_doc::props::{Align, Highlight, TextColor, Underline, VertAlign};
use wordcraft_doc::{Document, Path, Pos, StoryRef};
use wordcraft_layout::hit::VisualStep;
use wordcraft_layout::LayoutCache;

/// How many changes can be taken back.
const MAX_STEPS: usize = 300;

/// What a press of the pointer selects.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Press {
    Caret,
    /// From where the caret was to here.
    Extend,
    Word,
    Paragraph,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Key {
    Left,
    Right,
    Up,
    Down,
    /// The start and the end of the line.
    Home,
    End,
    WordLeft,
    WordRight,
    ParagraphUp,
    ParagraphDown,
    PageUp,
    PageDown,
    Top,
    Bottom,
    All,
}

impl Key {
    pub const ALL: [Self; 15] = [
        Self::Left,
        Self::Right,
        Self::Up,
        Self::Down,
        Self::Home,
        Self::End,
        Self::WordLeft,
        Self::WordRight,
        Self::ParagraphUp,
        Self::ParagraphDown,
        Self::PageUp,
        Self::PageDown,
        Self::Top,
        Self::Bottom,
        Self::All,
    ];
}

/// What takes text out without a selection.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Rub {
    Back,
    Forward,
    WordBack,
    WordForward,
}

/// One thing about how text or a paragraph looks.
#[derive(Clone, Debug, PartialEq)]
pub enum Look {
    Bold(bool),
    Italic(bool),
    Underline(bool),
    Strike(bool),
    /// 0 on the line, 1 above it, 2 below it.
    Raised(u8),
    /// In points.
    Size(f32),
    Font(String),
    /// None: black or white, as the paper needs.
    Color(Option<[u8; 3]>),
    Highlight(Option<[u8; 3]>),
    /// 0 left, 1 in the middle, 2 right, 3 both.
    Align(u8),
    /// Lines of space, 1 for none between them.
    Lines(f32),
    /// Steps of half an inch, more or less.
    Indent(i8),
    /// The id of a style.
    Style(String),
    /// Everything that was given to the letters themselves goes.
    Plain,
}

/// How the text at the caret looks, or what is the same all over the selection.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Looks {
    pub bold: bool,
    pub italic: bool,
    pub underline: bool,
    pub strike: bool,
    pub raised: u8,
    pub align: u8,
    /// 0 where it differs.
    pub size: f32,
    /// Empty where it differs.
    pub font: String,
    pub style: String,
    pub color: Option<[u8; 3]>,
}

struct Step {
    doc: Document,
    back: Back,
    at: Pos,
    from: Pos,
    /// Typed letters, which one step back takes together.
    typed: bool,
}

/// What writing needs beside the document itself.
pub struct Pen {
    source: Source,
    cache: LayoutCache,
    at: Pos,
    /// The other end of the selection.
    from: Pos,
    /// How far across the page the caret wants to be while it goes up and down.
    goal: Option<f32>,
    page: usize,
    undo: Vec<Step>,
    redo: Vec<Step>,
    /// The step that is saved; None: one that is gone.
    saved: Option<usize>,
    /// Looks that were chosen with nothing selected, for what is typed next.
    next: Vec<Look>,
    /// The first page that the last change can have touched.
    touched: usize,
    /// The steps that are too far back to be taken back.
    gone: usize,
}

fn start() -> Pos {
    Pos::new(StoryRef::Body, Path::top(0), 0)
}

impl Pen {
    /// None for a file that can be read but not written in place.
    pub(crate) fn open(bytes: &[u8], doc: &Document, cache: LayoutCache) -> Option<Self> {
        let source = Source::open(bytes)?;
        let first = doc.para_paths(StoryRef::Body).into_iter().next()?;
        let at = Pos { path: first, ..start() };
        Some(Self {
            source,
            cache,
            from: at.clone(),
            at,
            goal: None,
            page: 0,
            undo: Vec::new(),
            redo: Vec::new(),
            saved: Some(0),
            next: Vec::new(),
            touched: 0,
            gone: 0,
        })
    }

    /// Nothing is selected.
    pub(crate) fn bare(&self) -> bool {
        self.at == self.from
    }

    pub(crate) fn both(&self) -> (Pos, Pos) {
        (self.from.clone(), self.at.clone())
    }
}

/// Word's nearest colour for its marker.
fn marker(color: [u8; 3]) -> Highlight {
    let far = |h: &Highlight| {
        h.rgb().map_or(i32::MAX, |c| [(c.0, color[0]), (c.1, color[1]), (c.2, color[2])].iter().map(|&(a, b)| (i32::from(a) - i32::from(b)).pow(2)).sum())
    };
    Highlight::ALL.into_iter().min_by_key(far).unwrap_or_default()
}

fn yes(name: &'static str, on: bool) -> Set {
    Set::Element(name, Some(if on { String::new() } else { "0".to_owned() }))
}

fn hex([r, g, b]: [u8; 3]) -> String {
    format!("{r:02X}{g:02X}{b:02X}")
}

impl Look {
    pub(crate) fn of_paragraph(&self) -> bool {
        matches!(self, Self::Align(_) | Self::Lines(_) | Self::Indent(_) | Self::Style(_))
    }

    /// What it changes in a run.
    fn sets(&self) -> Vec<Set> {
        let value = |name, value: &str| Set::Element(name, Some(value.to_owned()));
        match self {
            Self::Bold(on) => vec![yes("b", *on), yes("bCs", *on)],
            Self::Italic(on) => vec![yes("i", *on), yes("iCs", *on)],
            Self::Underline(on) => vec![value("u", if *on { "single" } else { "none" })],
            Self::Strike(on) => vec![yes("strike", *on)],
            Self::Raised(how) => vec![value("vertAlign", ["baseline", "superscript", "subscript"][usize::from(*how).min(2)])],
            Self::Size(points) => {
                #[allow(clippy::cast_possible_truncation)]
                let halves = ((points * 2.0).round() as i32).clamp(2, 3276).to_string();
                vec![value("sz", &halves), value("szCs", &halves)]
            }
            Self::Font(name) => {
                let name = || Some(name.clone());
                let (named, themed) = (["ascii", "hAnsi", "cs"], ["asciiTheme", "hAnsiTheme", "cstheme"]);
                vec![Set::Attributes("rFonts", named.into_iter().map(|n| (n, name())).chain(themed.into_iter().map(|n| (n, None))).collect())]
            }
            Self::Color(color) => vec![value("color", &color.map_or_else(|| "auto".to_owned(), hex))],
            Self::Highlight(color) => vec![value("highlight", color.map_or(Highlight::None, marker).ooxml())],
            Self::Plain => RUN_LOOKS.iter().map(|n| Set::Element(n, None)).collect(),
            Self::Align(_) | Self::Lines(_) | Self::Indent(_) | Self::Style(_) => Vec::new(),
        }
    }
}

/// What a person gives to letters; the language and the kind of script stay.
const RUN_LOOKS: [&str; 27] = [
    "rStyle", "rFonts", "b", "bCs", "i", "iCs", "caps", "smallCaps", "strike", "dstrike", "outline", "shadow", "emboss", "imprint", "color",
    "spacing", "w", "kern", "position", "sz", "szCs", "highlight", "u", "effect", "bdr", "shd", "vertAlign",
];

impl Word {
    /// Whether it can be written in.
    #[must_use]
    pub fn writable(&self) -> bool {
        self.pen.is_some()
    }

    /// Whether it says something else than the file that was opened or last saved.
    #[must_use]
    pub fn changed(&self) -> bool {
        self.pen.as_ref().is_some_and(|p| p.saved != Some(p.undo.len()))
    }

    /// How many changes it holds.
    #[must_use]
    pub fn changes(&self) -> usize {
        self.pen.as_ref().map_or(0, |p| p.gone + p.undo.len())
    }

    /// The first page that the last change can have touched; every one after it may have moved.
    #[must_use]
    pub fn touched(&self) -> usize {
        self.pen.as_ref().map_or(0, |p| p.touched)
    }

    /// The file as it is now.
    ///
    /// # Errors
    /// When it can't be put together.
    pub fn save(&self) -> Result<Vec<u8>, Error> {
        self.pen.as_ref().ok_or(Error::NotWord)?.source.save().map_err(|_| Error::Damaged)
    }

    /// The file is where the person keeps it: what it holds now counts as saved.
    pub fn mark_saved(&mut self) {
        if let Some(pen) = &mut self.pen {
            pen.saved = Some(pen.undo.len());
            // What is typed next is a step of its own.
            if let Some(last) = pen.undo.last_mut() {
                last.typed = false;
            }
        }
    }

    /// Where the caret stands: its page, and x, top and height in points.
    #[must_use]
    pub fn caret(&self) -> Option<(usize, [f64; 3])> {
        let pen = self.pen.as_ref()?;
        let c = self.pages.caret_on(&pen.at, pen.page)?;
        Some((c.page, [f64::from(c.x), f64::from(c.top), f64::from(c.height)]))
    }

    /// What is selected, a box for each line.
    #[must_use]
    pub fn selection(&self) -> Vec<(usize, Area)> {
        let Some(pen) = self.pen.as_ref().filter(|p| p.at != p.from) else { return Vec::new() };
        let (a, b) = ordered(&pen.at, &pen.from);
        let boxes = self.pages.selection_rects(&self.doc, a, b, pen.page);
        boxes.into_iter().map(|(page, r)| (page, [r.x, r.y, r.x + r.w, r.y + r.h].map(f64::from))).collect()
    }

    /// Where the caret and the other end of the selection are, to come back to with [`Self::go`].
    #[must_use]
    pub fn place(&self) -> String {
        self.pen.as_ref().map_or_else(String::new, |p| format!("{}:{} {}:{}", p.at.path, p.at.off, p.from.path, p.from.off))
    }

    /// Goes to such a place. False, with nothing moved, when there is none like it.
    pub fn go(&mut self, place: &str) -> bool {
        let read = |said: &str| -> Option<Pos> {
            let (path, off) = said.split_once(':')?;
            let path = Path(path.split('/').map(str::parse).collect::<Result<_, _>>().ok()?);
            let off = off.parse().ok()?;
            let para = self.doc.para(StoryRef::Body, &path)?;
            (para.clamp(off) == off).then(|| Pos { path, off, ..start() })
        };
        let Some((at, from)) = place.split_once(' ').and_then(|(a, b)| Some((read(a)?, read(b)?))) else { return false };
        let Some(pen) = &mut self.pen else { return false };
        (pen.at, pen.from, pen.goal) = (at, from, None);
        true
    }

    pub(crate) fn select(&mut self, from: Pos, to: Pos) {
        let Some(pen) = &mut self.pen else { return };
        pen.page = self.pages.caret_on(&to, pen.page).map_or(pen.page, |c| c.page);
        (pen.from, pen.at, pen.goal) = (from, to, None);
        pen.next.clear();
    }

    /// What is typed from now on is not one step with what was typed before.
    pub fn new_step(&mut self) {
        if let Some(last) = self.pen.as_mut().and_then(|p| p.undo.last_mut()) {
            last.typed = false;
        }
    }

    /// What is typed next looks this way too.
    pub fn next_look(&mut self, look: Look) {
        if let Some(pen) = &mut self.pen {
            pen.next.retain(|l| std::mem::discriminant(l) != std::mem::discriminant(&look));
            pen.next.push(look);
        }
    }

    #[doc(hidden)]
    pub fn where_(&self) -> String {
        self.pen.as_ref().map_or(String::new(), |p| format!("{} {} {} {} {:?}", p.at.path, p.at.off, p.from.path, p.from.off, self.doc.para_at(&p.at).map(|p| (p.text.chars().take(60).collect::<String>(), p.nth))))
    }

    /// The words that are selected.
    #[must_use]
    pub fn selected(&self) -> String {
        let Some(pen) = self.pen.as_ref().filter(|p| p.at != p.from) else { return String::new() };
        let (a, b) = ordered(&pen.at, &pen.from);
        let mut out = String::new();
        for (i, path) in self.doc.paths_between(a, b).iter().enumerate() {
            let Some(para) = self.doc.para(StoryRef::Body, path) else { continue };
            let from = if *path == a.path { a.off } else { 0 };
            let to = if *path == b.path { b.off } else { para.text.len() };
            if i > 0 {
                out.push('\n');
            }
            out.extend(para.text.get(from..to).unwrap_or_default().chars().filter(|c| *c != '\u{fffc}'));
        }
        out
    }

    /// A press of the pointer on a page, in points.
    pub fn press(&mut self, page: usize, x: f64, y: f64, press: Press) -> bool {
        #[allow(clippy::cast_possible_truncation)]
        let Some(at) = self.pages.hit(page, x as f32, y as f32, StoryRef::Body) else { return false };
        let Some(para) = self.doc.para_at(&at) else { return false };
        let Some(pen) = &mut self.pen else { return false };
        (pen.goal, pen.page) = (None, page);
        pen.next.clear();
        match press {
            Press::Caret => pen.from = at.clone(),
            Press::Extend => {}
            Press::Word => {
                let next = para.next_boundary(at.off);
                pen.from = Pos { off: para.word_start(next), ..at.clone() };
                let end = para.word_end(pen.from.off);
                let said = para.text.get(pen.from.off..end).unwrap_or_default();
                pen.at = Pos { off: pen.from.off + said.trim_end().len().max(1).min(said.len()), ..at };
                return true;
            }
            Press::Paragraph => {
                pen.from = Pos { off: 0, ..at.clone() };
                pen.at = Pos { off: para.text.len(), ..at };
                return true;
            }
        }
        pen.at = at;
        true
    }

    /// Moves the caret, or the end of the selection with it.
    pub fn key(&mut self, key: Key, extend: bool) -> bool {
        let Some(pen) = &self.pen else { return false };
        let (at, page) = (pen.at.clone(), pen.page);
        let selected = pen.at != pen.from && !extend;
        let (mut goal, mut on) = (None, page);
        let to = match key {
            // A selection closes to its side.
            Key::Left if selected => Some(ordered(&pen.at, &pen.from).0.clone()),
            Key::Right if selected => Some(ordered(&pen.at, &pen.from).1.clone()),
            Key::Left => self.step(&at, true),
            Key::Right => self.step(&at, false),
            Key::Up | Key::Down => {
                let dir = if key == Key::Up { -1 } else { 1 };
                match self.pages.vertical(&at, pen.goal, dir, page) {
                    Some((pos, x, p)) => {
                        (goal, on) = (Some(x), p);
                        Some(pos)
                    }
                    None => self.pages.line_bounds(&at, page).map(|(a, b)| if dir < 0 { a } else { b }),
                }
            }
            Key::Home => self.pages.line_bounds(&at, page).map(|b| b.0),
            Key::End => self.pages.line_bounds(&at, page).map(|b| b.1),
            Key::WordLeft | Key::WordRight => self.word_from(&at, key == Key::WordLeft),
            Key::ParagraphUp if at.off > 0 => Some(Pos { off: 0, ..at }),
            Key::ParagraphUp => self.beside(&at.path, true).map(|path| Pos { path, off: 0, ..at }),
            Key::ParagraphDown => self.beside(&at.path, false).map(|path| Pos { path, off: 0, ..at }),
            Key::PageUp | Key::PageDown => {
                let caret = self.pages.caret_on(&at, page);
                let next = if key == Key::PageUp { page.checked_sub(1) } else { Some(page + 1).filter(|p| *p < self.count()) };
                match (caret, next) {
                    (Some(c), Some(next)) => {
                        on = next;
                        self.pages.hit(next, c.x, c.top + c.height / 2.0, StoryRef::Body)
                    }
                    _ => self.edge(key == Key::PageDown),
                }
            }
            Key::Top => self.edge(false),
            Key::Bottom | Key::All => self.edge(true),
        };
        let first = self.edge(false);
        let Some(to) = to else { return false };
        let on = self.pages.caret_on(&to, on).map_or(on, |c| c.page);
        let Some(pen) = &mut self.pen else { return false };
        (pen.goal, pen.page) = (goal, on);
        pen.next.clear();
        if key == Key::All {
            pen.from = first.unwrap_or_else(start);
        } else if !extend {
            pen.from = to.clone();
        }
        pen.at = to;
        true
    }

    fn edge(&self, last: bool) -> Option<Pos> {
        let mut paths = self.doc.para_paths(StoryRef::Body).into_iter();
        let path = if last { paths.next_back() } else { paths.next() }?;
        let off = if last { self.doc.para(StoryRef::Body, &path)?.text.len() } else { 0 };
        Some(Pos { path, off, ..start() })
    }

    /// The paragraph before or after this one that is shown: the cells under one that covers them are not.
    fn beside(&self, path: &Path, before: bool) -> Option<Path> {
        let page = self.pen.as_ref()?.page;
        let paths = self.doc.para_paths(StoryRef::Body);
        let i = paths.iter().position(|p| p == path)?;
        let shown = |p: &&Path| self.pages.caret_on(&Pos { path: (*p).clone(), ..start() }, page).is_some();
        if before { paths[..i].iter().rev().find(shown) } else { paths[i + 1..].iter().find(shown) }.cloned()
    }

    /// One letter to the left or the right as the eye sees it.
    fn step(&self, at: &Pos, left: bool) -> Option<Pos> {
        let page = self.pen.as_ref()?.page;
        let back = match self.pages.visual_step(at, left, page)? {
            VisualStep::Moved(pos) => return Some(pos),
            VisualStep::Edge { start, stop, last_line, rtl } => {
                let back = left != rtl;
                if back && start > 0 {
                    return Some(Pos { off: self.doc.para_at(at)?.prev_boundary(start), ..at.clone() });
                }
                if !back && !last_line {
                    let para = self.doc.para_at(at)?;
                    return Some(Pos { off: if at.off < stop { stop } else { para.next_boundary(stop) }, ..at.clone() });
                }
                back
            }
        };
        let path = self.beside(&at.path, back)?;
        let off = if back { self.doc.para(StoryRef::Body, &path)?.text.len() } else { 0 };
        Some(Pos { path, off, ..at.clone() })
    }

    fn word_from(&self, at: &Pos, back: bool) -> Option<Pos> {
        let para = self.doc.para_at(at)?;
        let off = if back { para.word_start(at.off) } else { para.word_end(at.off) };
        if off != at.off {
            return Some(Pos { off, ..at.clone() });
        }
        let path = self.beside(&at.path, back)?;
        let off = if back { self.doc.para(StoryRef::Body, &path)?.text.len() } else { 0 };
        Some(Pos { path, off, ..at.clone() })
    }

    /// Makes a change: it is laid out, and can be taken back. False, with all as it was, when it can't be made.
    pub(crate) fn change(&mut self, typed: bool, make: impl FnOnce(&mut Paper, &Pos, &Pos) -> Option<(Pos, Pos)>) -> bool {
        let Some(mut pen) = self.pen.take() else { return false };
        let (at, from) = (pen.at.clone(), pen.from.clone());
        let before = self.pages.caret_on(ordered(&at, &from).0, pen.page).map_or(0, |c| c.page);
        let mut back = pen.source.mark();
        let old = self.doc.clone();
        let mut paper = Paper { doc: std::mem::take(&mut self.doc), source: pen.source };
        let made = make(&mut paper, &at, &from);
        pen.source = paper.source;
        pen.source.since(&mut back);
        let Some((to, start)) = made else {
            pen.source.back(back);
            self.doc = old;
            self.pen = Some(pen);
            return false;
        };
        self.doc = paper.doc;
        (pen.at, pen.from, pen.goal) = (to, start, None);
        // Letters typed one after the other are one step, a word at a time.
        let goes_on = typed && pen.saved != Some(pen.undo.len()) && pen.undo.last().is_some_and(|s| s.typed);
        if goes_on && let Some(last) = pen.undo.last_mut() {
            last.back.join(back);
        } else {
            if pen.saved.is_some_and(|s| s > pen.undo.len()) {
                pen.saved = None;
            }
            pen.undo.push(Step { doc: old, back, at, from, typed });
            if pen.undo.len() > MAX_STEPS {
                pen.undo.remove(0);
                pen.gone += 1;
                pen.saved = pen.saved.and_then(|s| s.checked_sub(1));
            }
        }
        pen.redo.clear();
        self.pen = Some(pen);
        self.lay_out(before);
        true
    }

    fn lay_out(&mut self, before: usize) {
        let Some(pen) = &mut self.pen else { return };
        let count = self.pages.pages.len();
        self.pages = layout_of(&self.doc, &mut pen.cache);
        self.marks = None;
        let now = self.pages.caret_on(&pen.at, before).map_or(before, |c| c.page);
        pen.page = now;
        // Lines can go back a page with the one that changed; and a count of the pages can stand on any.
        pen.touched = if count == self.pages.pages.len() { before.min(now).saturating_sub(1) } else { 0 };
    }

    /// Types text in place of what is selected.
    pub fn write(&mut self, text: &str) -> bool {
        let text = text.replace("\r\n", "\n").replace('\r', "\n");
        let Some(pen) = &mut self.pen else { return false };
        let looks = std::mem::take(&mut pen.next);
        let single = text.chars().count() == 1;
        let blank = text.starts_with(char::is_whitespace);
        let typed = single && pen.at == pen.from && looks.is_empty() && !(blank && !self.doc.para_at(&pen.at).is_some_and(|p| p.text[..pen.at.off].ends_with(' ')));
        let done = self.change(typed, |paper, at, from| {
            let mut to = at.clone();
            let mut first = true;
            for line in text.split('\n') {
                // A line in the same paragraph.
                let line = &line.replace('\u{2028}', "\n");
                if first {
                    to = paper.write(from, at, line)?;
                } else {
                    to = paper.split(&to)?;
                    to = paper.write(&to.clone(), &to, line)?;
                }
                first = false;
            }
            if !looks.is_empty() && !text.contains('\n') {
                let a = Pos { off: to.off.checked_sub(text.len())?, ..to.clone() };
                for look in &looks {
                    paper.look(&a, &to, look)?;
                }
            }
            Some((to.clone(), to))
        });
        // A space begins a new step.
        if done && single && let Some(last) = self.pen.as_mut().and_then(|p| p.undo.last_mut()) {
            last.typed = true;
        }
        done
    }

    /// Enter: a new paragraph, or the end of a list on an empty one.
    pub fn enter(&mut self) -> bool {
        self.change(false, |paper, at, from| {
            let at = if at == from { at.clone() } else { paper.delete(at, from)? };
            let para = paper.doc.para_at(&at)?;
            let listed = para.props.numbering.is_some_and(|n| n.num != 0);
            if listed && !para.has_ink() {
                let to = paper.unlist(&at)?;
                return Some((to.clone(), to));
            }
            let end = at.off == para.text.len() && at.off > 0;
            let style = para.props.style.as_deref().and_then(|s| paper.doc.styles.get(s));
            let next = style.and_then(|s| s.next.clone().filter(|n| *n != s.id)).filter(|_| end);
            let mut to = paper.split(&at)?;
            if let Some(next) = next {
                to = paper.only_style(&to, &next)?;
            }
            Some((to.clone(), to))
        })
    }

    /// Backspace and Delete.
    pub fn rub(&mut self, rub: Rub) -> bool {
        self.change(false, |paper, at, from| {
            let to = if at != from {
                paper.delete(at, from)?
            } else {
                let para = paper.doc.para_at(at)?;
                let other = match rub {
                    Rub::Back => para.skip_marks(at.off, true).map(|off| para.backspace_from(off)),
                    Rub::WordBack => para.skip_marks(at.off, true).map(|off| para.word_start(off)),
                    Rub::Forward => para.skip_marks(at.off, false).map(|off| para.next_boundary(off)),
                    Rub::WordForward => para.skip_marks(at.off, false).map(|off| para.word_end(off)),
                };
                let back = matches!(rub, Rub::Back | Rub::WordBack);
                match other {
                    Some(off) => paper.delete(&Pos { off, ..at.clone() }, at)?,
                    None if back && para.props.numbering.is_some_and(|n| n.num != 0) => paper.unlist(at)?,
                    None => {
                        // Only within one cell, or the page itself.
                        let i = at.path.last();
                        let path = at.path.with_last(if back { i.checked_sub(1)? } else { i + 1 });
                        let other = paper.doc.para(StoryRef::Body, &path)?;
                        let off = if back { other.text.len() } else { 0 };
                        paper.delete(at, &Pos { path, off, ..at.clone() })?
                    }
                }
            };
            Some((to.clone(), to))
        })
    }

    /// Gives what is selected another look; with nothing selected, what is typed next, or the paragraph.
    pub fn look(&mut self, look: &Look) -> bool {
        let Some(pen) = &mut self.pen else { return false };
        if pen.at == pen.from && !look.of_paragraph() {
            self.next_look(look.clone());
            return true;
        }
        self.change(false, |paper, at, from| {
            let (a, b) = ordered(at, from);
            paper.look(a, b, look)?;
            Some((at.clone(), from.clone()))
        })
    }

    /// Takes the last change back, or makes it again.
    pub fn turn_back(&mut self, again: bool) -> bool {
        let Some(pen) = &mut self.pen else { return false };
        let Some(step) = (if again { pen.redo.pop() } else { pen.undo.pop() }) else { return false };
        let back = pen.source.back(step.back);
        let other = Step {
            doc: std::mem::replace(&mut self.doc, step.doc),
            back,
            at: std::mem::replace(&mut pen.at, step.at),
            from: std::mem::replace(&mut pen.from, step.from),
            typed: false,
        };
        if again { &mut pen.undo } else { &mut pen.redo }.push(other);
        (pen.goal, pen.next) = (None, Vec::new());
        self.lay_out(0);
        if let Some(pen) = &mut self.pen {
            pen.touched = 0;
        }
        true
    }

    #[must_use]
    pub fn can_turn_back(&self, again: bool) -> bool {
        self.pen.as_ref().is_some_and(|p| !if again { &p.redo } else { &p.undo }.is_empty())
    }

    /// How the text at the caret looks.
    #[must_use]
    pub fn looks(&self) -> Looks {
        let Some(pen) = &self.pen else { return Looks::default() };
        let (a, b) = ordered(&pen.at, &pen.from);
        let mut out: Option<Looks> = None;
        let mut add = |new: Looks| match &mut out {
            None => out = Some(new),
            Some(o) => {
                o.bold &= new.bold;
                o.italic &= new.italic;
                o.underline &= new.underline;
                o.strike &= new.strike;
                if o.size.total_cmp(&new.size).is_ne() {
                    o.size = 0.0;
                }
                if o.font != new.font {
                    o.font.clear();
                }
                if o.style != new.style {
                    o.style.clear();
                }
                if o.raised != new.raised {
                    o.raised = 0;
                }
                if o.color != new.color {
                    o.color = None;
                }
            }
        };
        for path in self.doc.paths_between(a, b) {
            let Some(para) = self.doc.para(StoryRef::Body, &path) else { continue };
            let style = para.props.style.as_deref();
            let align = match self.doc.styles.resolve_para(&para.props).align {
                Align::Left => 0,
                Align::Center => 1,
                Align::Right => 2,
                Align::Justify | Align::Distribute => 3,
            };
            let mut one = |props| {
                let c = self.doc.styles.resolve_char(style, props);
                add(Looks {
                    bold: c.bold,
                    italic: c.italic,
                    underline: c.underline != Underline::None,
                    strike: c.strike,
                    raised: match c.vert_align {
                        VertAlign::Baseline => 0,
                        VertAlign::Superscript => 1,
                        VertAlign::Subscript => 2,
                    },
                    align,
                    size: c.size,
                    font: c.font,
                    style: style.unwrap_or("Normal").to_owned(),
                    color: if let TextColor::Rgb(c) = c.color { Some([c.0, c.1, c.2]) } else { None },
                });
            };
            if a == b {
                one(if para.text.is_empty() { &para.mark } else { para.props_at(a.off) });
                continue;
            }
            let from = if path == a.path { a.off } else { 0 };
            let to = if path == b.path { b.off } else { para.text.len() };
            if from == to {
                one(&para.mark);
            }
            for (range, props) in para.run_ranges().filter(|(r, _)| r.start < to && r.end > from) {
                if para.text.get(range).is_some_and(|t| t.chars().any(|c| c != '\u{fffc}')) {
                    one(props);
                }
            }
        }
        let mut out = out.unwrap_or_default();
        for look in &pen.next {
            match look {
                Look::Bold(on) => out.bold = *on,
                Look::Italic(on) => out.italic = *on,
                Look::Underline(on) => out.underline = *on,
                Look::Strike(on) => out.strike = *on,
                Look::Raised(how) => out.raised = *how,
                Look::Size(points) => out.size = *points,
                Look::Font(name) => out.font.clone_from(name),
                Look::Color(color) => out.color = *color,
                _ => {}
            }
        }
        out
    }
}

/// What a paragraph can say about its own objects.
trait Ink {
    fn has_ink(&self) -> bool;
    fn skip_marks(&self, off: usize, back: bool) -> Option<usize>;
}

impl Ink for wordcraft_doc::Paragraph {
    /// Whether it shows anything.
    fn has_ink(&self) -> bool {
        self.skip_marks(self.text.len(), true).is_some()
    }

    /// The nearest place before or after `off` that has something to take out on that side.
    fn skip_marks(&self, off: usize, back: bool) -> Option<usize> {
        let marks: Vec<usize> = self.objects_with_offsets().filter(|(_, o)| o.is_marker()).map(|(off, _)| off).collect();
        let long = '\u{fffc}'.len_utf8();
        let mut at = off;
        loop {
            if if back { at == 0 } else { at >= self.text.len() } {
                return None;
            }
            let mark = if back { at.checked_sub(long)? } else { at };
            if !marks.contains(&mark) {
                return Some(at);
            }
            at = if back { mark } else { at + long };
        }
    }
}

impl Paper {
    /// Gives what is between two places another look.
    pub(crate) fn look(&mut self, a: &Pos, b: &Pos, look: &Look) -> Option<()> {
        self.dress(a, b, look)?;
        self.again()
    }

    /// The same in the file alone: [`Self::again`] has to follow.
    pub(crate) fn dress(&mut self, a: &Pos, b: &Pos, look: &Look) -> Option<()> {
        let paths = self.doc.paths_between(a, b);
        for path in &paths {
            let para = self.doc.para(StoryRef::Body, path)?;
            let text = para.text.clone();
            let chars = |off: usize| text.get(..off).map(|t| t.chars().count());
            if look.of_paragraph() {
                let sets = match look {
                    Look::Align(how) => vec![Set::Element("jc", Some(["left", "center", "right", "both"][usize::from(*how).min(3)].to_owned()))],
                    Look::Lines(lines) => {
                        #[allow(clippy::cast_possible_truncation)]
                        let line = ((lines * 240.0).round() as i32).clamp(60, 31_680).to_string();
                        vec![Set::Attributes("spacing", vec![("line", Some(line)), ("lineRule", Some("auto".to_owned()))])]
                    }
                    Look::Indent(steps) => {
                        let now = self.doc.styles.resolve_para(&para.props).indent_left * 20.0;
                        #[allow(clippy::cast_possible_truncation)]
                        let left = (now.round() as i32 + i32::from(*steps) * 720).max(0).to_string();
                        vec![Set::Attributes("ind", vec![("left", Some(left)), ("start", None), ("leftChars", None), ("startChars", None)])]
                    }
                    Look::Style(id) => {
                        let id = self.doc.styles.get(id)?.id.clone();
                        vec![Set::Element("pStyle", (id != "Normal").then_some(id))]
                    }
                    _ => return None,
                };
                if !self.source.paragraph_look(para.nth, &sets) {
                    return None;
                }
                continue;
            }
            let from = if *path == a.path { chars(a.off)? } else { 0 };
            let to = if *path == b.path { chars(b.off)? } else { chars(text.len())? };
            if from == to && *path == b.path && paths.len() > 1 {
                continue;
            }
            if !self.source.look(para.nth, &text, from, to, &look.sets()) {
                return None;
            }
        }
        Some(())
    }

    /// Takes a paragraph out of its list.
    fn unlist(&mut self, at: &Pos) -> Option<Pos> {
        let para = self.doc.para_at(at)?;
        let styled = para.props.style.as_deref().and_then(|s| self.doc.styles.get(s)).is_some_and(|s| s.para.numbering.is_some());
        // A style's list goes only when the paragraph says no to it.
        let set = if styled { Set::NoList } else { Set::Element("numPr", None) };
        self.source.paragraph_look(para.nth, &[set, Set::Element("ind", None)]).then_some(())?;
        self.again_at(at.clone())
    }

    /// Gives a new paragraph nothing but a style.
    fn only_style(&mut self, at: &Pos, style: &str) -> Option<Pos> {
        let para = self.doc.para_at(at)?;
        let (nth, ends) = (para.nth, para.section.is_some());
        let names = crate::source::PARAGRAPH_ORDER.into_iter().filter(|n| !(ends && *n == "sectPr"));
        let mut sets: Vec<Set> = names.map(|n| Set::Element(n, None)).collect();
        if style != "Normal" {
            sets.push(Set::Element("pStyle", Some(style.to_owned())));
        }
        self.source.paragraph_look(nth, &sets).then_some(())?;
        self.again_at(at.clone())
    }
}
